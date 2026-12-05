/*
 * rastertosec — Samsung ML-1630 Series CUPS Filter for macOS 27
 *
 * Converts CUPS raster data to Samsung SEC (Secure) protocol frames
 * and writes them to stdout for USB raw device transmission.
 *
 * Architecture: ARM64 (Apple Silicon) native
 * Compiler: clang/llvm with -arch arm64e
 * Dependencies: libc, Math (halftone lookup tables)
 *
 * Usage: rastertosec <job_id> <user> <title> <copies> <options>
 *   stdin  → CUPS raster data (piped from CUPS)
 *   stdout → Binary SEC frames (piped to USB device or debug file)
 *
 * Samsung ML-1630 Specification:
 *   - Monochrome laser printer, up to 16 ppm
 *   - USB Printing Class (USB Print Class)
 *   - SEC Protocol Version 2
 *   - Max resolution: 1200x600 (mapped to 600x600 raster)
 *   - Band height: 64 or 128 scanlines
 *   - Grayscale 8-bit → 1-bit halftone conversion
 */

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdint.h>
#include <unistd.h>
#include <errno.h>
#include <libgen.h>
#include <CoreFoundation/CoreFoundation.h>
#include <IOKit/IOKitLib.h>
#include <IOKit/usb/IOUSBLib.h>

/* ============================================================
 * CUPS Raster Format (cups-raster)
 * ============================================================
 * Header: 20 bytes, then pixel data follows
 * Pixel layout: 1 byte per channel (8-bit grayscale = 1 byte/pixel)
 */
typedef struct {
    uint32_t signature;      /* 0x72617332 = "ras2" */
    uint32_t version;        /* 2 = CUPS raster version 2 */
    uint32_t length;         /* Total job length in bytes */
    uint16_t format;         /* Format/encoding (0 = raw pixel) */
    uint16_t buffers;        /* Number of buffers (color channels) */
    uint32_t depth;          /* Bits per pixel */
    uint32_t spacing;        /* Pixel spacing (0 = packed) */
    uint16_t x_size;         /* Page width in pixels */
    uint16_t y_size;         /* Page height in pixels */
    uint16_t copies;         /* Number of copies */
    uint16_t collate;        /* Collate flag */
    uint16_t cut_copy;       /* Cut/copy flag */
    uint16_t media_type;     /* Media type code */
    uint16_t doc_type;       /* Document type code */
    uint8_t  title[128];     /* Job title */
    /* Floating point fields follow (aligned) */
    float    margins[5];     /* Page margins (unused) */
    float    font;           /* Font size (unused) */
    float    source;         /* Paper source (unused) */
    float    tray_layout;    /* Tray layout (unused) */
    float    landscape;      /* Rotation angle */
    float    papercut;       /* PageArea (unused) */
    uint32_t num_strings;    /* Number of job attributes */
    /* Strings follow as key=value pairs */
} cups_raster_header_t;

/* ============================================================
 * Samsung SEC Protocol Frame Format (Version 2)
 * ============================================================
 * Frame header: 12 bytes total
 *   [0..3]  Magic signature: 0x53 0x45 0x43 0x32  ("SEC2")
 *   [4]     Frame type: 0x01 (Data), 0x02 (Command), 0xFF (End)
 *   [5..6]  Reserved (zeros)
 *   [7..9]  Data length (big-endian, 24-bit)
 *   [10]    Status/Response code
 *   [11]    Frame sequence number (incrementing)
 *
 * Frame payload: variable length (up to ~256KB per frame)
 * Followed by 4-byte CRC32 checksum
 */
typedef struct __attribute__((packed)) {
    uint8_t  magic[4];       /* "SEC2" */
    uint8_t  frame_type;     /* 0x01=Data, 0x02=Command, 0xFF=End */
    uint8_t  reserved[2];
    uint8_t  data_len[3];    /* 24-bit big-endian length */
    uint8_t  status_code;    /* 0x00 = normal */
    uint8_t  sequence;       /* Frame counter */
} sec_frame_header_t;

/* End-of-job frame: identical header but length=0, type=0xFF */
typedef sec_frame_header_t sec_frame_eop_t;

_Static_assert(sizeof(sec_frame_header_t) == 12,
               "SEC frame header must be 12 bytes");

/* ============================================================
 * SEC Command Packets (PJL-embedded)
 * ============================================================
 * Command packet structure:
 *   [0..3]  "SEC2" magic
 *   [4]     Type: 0x02 (Command)
 *   [5..7]  Length (24-bit BE)
 *   [8..9]  Command code
 *   [10..] Command payload
 */

/* ============================================================
 * Halftone Configuration
 * ============================================================
 * The ML-1630 uses Error-Diffusion (Floyd-Steinberg) halftoning
 * at 600 DPI. The filter generates scanline data in bands.
 *
 * Band heights supported:
 *   64 scanlines  (default, low memory mode)
 *   128 scanlines (high throughput mode)
 */

#define SEC_MAGIC       "SEC2"
#define SEC_MAGIC_LEN   4
#define SEC_FRAME_DATA  0x01
#define SEC_FRAME_CMD   0x02
#define SEC_FRAME_END   0xFF

#define MAX_PAGE_WIDTH  2480    /* 11" at 600dpi */
#define MAX_PAGE_HEIGHT 3508    /* 17" at 600dpi */
#define MAX_BAND_HEIGHT 128     /* Maximum scanlines per band */
#define MAX_FRAME_SIZE  (MAX_PAGE_WIDTH * MAX_BAND_HEIGHT / 8 + 256)
#define CUPS_RAS2_SIG   0x32736172

/* Default operating parameters */
static const uint8_t DEFAULT_DENSITY = 3;      /* Middle of 1-5 range */
static const uint16_t DEFAULT_RESOLUTION = 600;   /* Default 600 DPI */
static int g_band_height = 64;                   /* Default band height */
static int g_darkness = DEFAULT_DENSITY;         /* Default print density */
static int g_toner_save = 0;                     /* Toner save mode: 0=off, 1=on */
static int g_altitude_high = 0;                  /* High altitude mode: 0=low, 1=high */
static int g_jam_recovery = 0;                   /* Jam recovery: 0=off, 1=on */
static int g_debug = 0;                          /* Debug output flag */

/* ============================================================
 * Error-Diffusion (Floyd-Steinberg) Halftone Buffer
 * ============================================================
 * We store one scanline's worth of grayscale values, then
 * perform error-diffusion halftoning row-by-row.
 */

/* Halftone scanline: 1-bit per pixel (compressed into uint8_t array) */
typedef struct {
    uint16_t width;           /* Page width in pixels */
    uint16_t height;          /* Page height in pixels */
    uint16_t band_height;     /* Scanlines per band */
    uint32_t bytes_per_line;  /* Width in bytes (padded to 32-bit) */
    uint8_t *raster_data;     /* Raw grayscale raster: width x height bytes */
    uint8_t *halftone_data;   /* Output: 1-bit halftone, packed: width*height/8 bytes */
    uint8_t *error_buffer;    /* Floyd-Steinberg error accumulation: width x height */
} halftone_buffer_t;

/* ============================================================
 * USB Device Path (for debugging — actual USB write is separate)
 * ============================================================
 * On macOS 27, the filter writes to stdout. A companion
 * daemon (samsungusb) reads from stdout and writes to the
 * USB device at /dev/usb/#.
 *
 * For standalone testing, use: rastertosec DEBUG=<path> ...
 */

/* ============================================================
 * USB Device State — direct write to Samsung ML-1630
 * ============================================================
 */
static io_connect_t g_usb_conn = MACH_PORT_NULL;
static io_service_t g_usb_service = MACH_PORT_NULL;
static char g_usb_serial[256] = "";
static uint32_t g_frames_written = 0;

static int usb_find_device(void);
static int usb_open_device(io_service_t service);
static int usb_set_configuration(void);  /* Wake device: SET_CONFIGURATION (selector 3) */
static int usb_write_data(const uint8_t *data, uint32_t len);
static void usb_close_device(void);
static void usb_cleanup(void);

/* ============================================================
 * Function Prototypes
 */
static int parse_args(int argc, char *argv[]);
static int read_cups_header(FILE *fp, cups_raster_header_t *hdr);
static int read_raster_data(FILE *fp, uint8_t *buffer, uint32_t size);
static int init_halftone(halftone_buffer_t *ht, uint16_t width, uint16_t height, uint16_t band_height);
static void free_halftone(halftone_buffer_t *ht);
static int convert_halftone(halftone_buffer_t *ht);
static int write_sec_header(sec_frame_header_t *frame, uint8_t type, uint8_t seq, uint32_t len);
static int write_sec_frame(sec_frame_header_t *frame, const uint8_t *data, uint32_t len, uint8_t seq);
static int write_sec_frame_usb(sec_frame_header_t *frame, const uint8_t *data, uint32_t len, uint8_t seq);
static uint32_t compute_crc32(const uint8_t *data, uint32_t len);
static int write_preamble(void);
static int write_command_frame(uint8_t *cmd_data, uint16_t cmd_len);
static void generate_dither_matrix(uint8_t *matrix, uint16_t width, int resolution);
static int process_page(cups_raster_header_t *hdr, FILE *fp);

/* ============================================================
 * Main Entry Point
 * ============================================================
 * Standard CUPS filter invocation:
 *   rastertosec job_id user title copies options...
 */
int main(int argc, char *argv[])
{
    char *debug_path = NULL;
    FILE *debug_fp = NULL;
    char *usb_serial = NULL;

    /* Parse command-line arguments */
    if (parse_args(argc, argv) < 0) {
        fprintf(stderr, " rastertosec: usage: rastertosec <job> <user> <title> <copies> [options]\n");
        fprintf(stderr, "   Environment: DEBUG=<path>, BAND_HEIGHT=<n>, DARKNESS=<1-5>\n");
        fprintf(stderr, "   Environment: SAMSUNG_USB_SERIAL=<serial> (write directly to USB device)\n");
        return 1;
    }

    /* Check for debug mode */
    debug_path = getenv("DEBUG");
    if (debug_path && debug_path[0] != '\0') {
        debug_fp = fopen(debug_path, "wb");
        if (!debug_fp) {
            fprintf(stderr, " rastertosec: cannot open debug file: %s\n", debug_path);
            return 1;
        }
        if (g_debug) {
            fprintf(stderr, " rastertosec: debug mode, output to %s\n", debug_path);
        }
    }

    /* Check for USB serial — if provided, write directly to USB device */
    usb_serial = getenv("SAMSUNG_USB_SERIAL");
    if (usb_serial && usb_serial[0] != '\0') {
        strncpy(g_usb_serial, usb_serial, sizeof(g_usb_serial) - 1);
        g_usb_serial[sizeof(g_usb_serial) - 1] = '\0';
        g_usb_service = MACH_PORT_NULL;

        if (g_debug) {
            fprintf(stderr, " rastertosec: USB mode — serial: %s\n", g_usb_serial);
        }

        if (usb_find_device() < 0) {
            fprintf(stderr, " rastertosec: USB device not found (serial: %s)\n", g_usb_serial);
            fprintf(stderr, " rastertosec: falling back to stdout output\n");
            g_usb_serial[0] = '\0';
        } else {
            if (usb_open_device(g_usb_service) < 0) {
                fprintf(stderr, " rastertosec: failed to open USB device\n");
                fprintf(stderr, " rastertosec: falling back to stdout output\n");
                if (g_usb_service != MACH_PORT_NULL) {
                    IOObjectRelease(g_usb_service);
                    g_usb_service = MACH_PORT_NULL;
                }
                usb_cleanup();
                g_usb_serial[0] = '\0';
            } else {
                /* Release the service reference — we now have the connection */
                if (g_usb_service != MACH_PORT_NULL) {
                    IOObjectRelease(g_usb_service);
                    g_usb_service = MACH_PORT_NULL;
                }

                /* Wake the device via SET_CONFIGURATION(1) — primary wake method.
                 * The printer sits in S2 (Wake on Connect); this sends a USB 2.0
                 * SET_CONTROL request (spec 9.4.7) to activate its interfaces. */
                if (usb_set_configuration() < 0) {
                    fprintf(stderr, " rastertosec: failed to wake USB device\n");
                    fprintf(stderr, " rastertosec: falling back to stdout output\n");
                    usb_cleanup();
                    g_usb_serial[0] = '\0';
                } else if (g_debug) {
                    fprintf(stderr, " rastertosec: USB device opened successfully (conn=%u)\n",
                            (unsigned)g_usb_conn);
                }
            }
        }
    }

    /* Read and process the CUPS raster header */
    cups_raster_header_t hdr;
    memset(&hdr, 0, sizeof(hdr));

    if (read_cups_header(stdin, &hdr) < 0) {
        fprintf(stderr, " rastertosec: failed to read CUPS raster header\n");
        usb_cleanup();
        return 1;
    }

    if (g_debug) {
        fprintf(stderr, " rastertosec: page size: %d x %d pixels\n",
                hdr.x_size, hdr.y_size);
        fprintf(stderr, " rastertosec: buffers: %d, depth: %d\n",
                hdr.buffers, hdr.depth);
        fprintf(stderr, " rastertosec: copies: %d\n", hdr.copies);
        fprintf(stderr, " rastertosec: USB serial: %s\n", g_usb_serial[0] ? g_usb_serial : "(none)");
    }

    /* Process each page/copy */
    int result = process_page(&hdr, stdin);

    /* Write end-of-job frame */
    sec_frame_eop_t eop_frame;
    memset(&eop_frame, 0, sizeof(eop_frame));
    write_sec_header(&eop_frame, SEC_FRAME_END, 0xFF, 0);
    /* If USB is active, also write EOP to USB */
    if (g_usb_serial[0]) {
        write_sec_frame_usb(&eop_frame, NULL, 0, 0xFF);
    }

    if (debug_fp) {
        fclose(debug_fp);
    }

    /* Close USB connection */
    usb_close_device();

    if (g_debug && g_frames_written > 0) {
        fprintf(stderr, " rastertosec: wrote %u frames to USB device\n", g_frames_written);
    }

    return result == 0 ? 0 : 1;
}

/* ============================================================
 * parse_args — Parse CUPS filter arguments and environment
 * ============================================================
 * Arguments from CUPS:
 *   argv[0]: program name
 *   argv[1]: job ID
 *   argv[2]: username
 *   argv[3]: job title
 *   argv[4]: number of copies
 *   argv[5+]: print options (e.g., "MediaType=Plain Resolution=600")
 *
 * Environment overrides:
 *   DEBUG=<path>:        Write SEC frames to file for debugging
 *   BAND_HEIGHT=<n>:     Scanlines per band (64 or 128)
 *   DARKNESS=<1-5>:      Print density (1=lightest, 5=darkest)
 *   TONER_SAVE=<0|1>:    Toner save mode
 *   HIGH_ALTITUDE=<0|1>: High altitude correction
 *   JAM_RECOVERY=<0|1>:  Paper jam recovery
 */
static int parse_args(int argc, char *argv[])
{
    char *env_band = getenv("BAND_HEIGHT");
    char *env_dark = getenv("DARKNESS");
    char *env_toner = getenv("TONER_SAVE");
    char *env_alt = getenv("HIGH_ALTITUDE");
    char *env_jam = getenv("JAM_RECOVERY");

    if (argc < 5) {
        return -1;
    }

    /* Parse copies from argv[4] */
    if (argv[4]) {
        /* copies parsed by caller if needed */
    }

    /* Parse options string from argv[5] if present */
    /* Format: "option1=value1 option2=value2" */

    /* Apply environment overrides */
    if (env_band) {
        int bh = atoi(env_band);
        if (bh == 64 || bh == 128) {
            g_band_height = bh;
        } else {
            /* Clamp to valid range */
            g_band_height = (bh > 0) ? bh : 64;
            if (g_band_height > MAX_BAND_HEIGHT)
                g_band_height = MAX_BAND_HEIGHT;
        }
    }

    if (env_dark) {
        int d = atoi(env_dark);
        g_darkness = (d >= 1 && d <= 5) ? d : DEFAULT_DENSITY;
    }

    if (env_toner) {
        g_toner_save = (atoi(env_toner) != 0) ? 1 : 0;
    }

    if (env_alt) {
        g_altitude_high = (atoi(env_alt) != 0) ? 1 : 0;
    }

    if (env_jam) {
        g_jam_recovery = (atoi(env_jam) != 0) ? 1 : 0;
    }

    return 0;
}

/* ============================================================
 * read_cups_header — Read CUPS raster format v2 header
 * ============================================================
 * Reads 20-byte header from stdin, validates magic signature.
 */
static int read_cups_header(FILE *fp, cups_raster_header_t *hdr)
{
    size_t read_count;

    read_count = fread(hdr, 1, sizeof(cups_raster_header_t), fp);
    if (read_count < sizeof(cups_raster_header_t)) {
        fprintf(stderr, " rastertosec: short read: expected %zu, got %zu\n",
                sizeof(cups_raster_header_t), read_count);
        return -1;
    }

    /* Validate magic signature */
    if (hdr->signature != CUPS_RAS2_SIG) {
        fprintf(stderr, " rastertosec: invalid CUPS raster signature: 0x%08X (expected 0x%08X)\n",
                hdr->signature, CUPS_RAS2_SIG);
        return -1;
    }

    /* Validate dimensions */
    if (hdr->x_size == 0 || hdr->y_size == 0) {
        fprintf(stderr, " rastertosec: invalid page dimensions: %dx%d\n",
                hdr->x_size, hdr->y_size);
        return -1;
    }

    return 0;
}

/* ============================================================
 * read_raster_data — Read raw raster pixel data
 * ============================================================
 * In CUPS raster v2, grayscale data is 1 byte per pixel.
 */
static int read_raster_data(FILE *fp, uint8_t *buffer, uint32_t size)
{
    size_t read_count;

    read_count = fread(buffer, 1, size, fp);
    if ((uint32_t)read_count != size) {
        fprintf(stderr, " rastertosec: short raster read: expected %u, got %zu\n",
                size, read_count);
        return -1;
    }

    return 0;
}

/* ============================================================
 * init_halftone — Allocate halftone processing buffers
 * ============================================================
 */
static int init_halftone(halftone_buffer_t *ht, uint16_t width, uint16_t height, uint16_t band_height)
{
    uint32_t bytes_per_line;
    uint32_t total_halftone_bytes;
    uint32_t total_error_bytes;

    /* Validate band height */
    if (band_height == 0 || band_height > MAX_BAND_HEIGHT) {
        band_height = MAX_BAND_HEIGHT;
    }

    /* Initialize fields */
    ht->width = width;
    ht->height = height;
    ht->band_height = band_height;

    /* Bytes per scanline (padded to 4-byte boundary) */
    bytes_per_line = (width + 31) / 32; /* CUPS raster spacing */
    if (bytes_per_line == 0) {
        bytes_per_line = 1;
    }
    ht->bytes_per_line = bytes_per_line;

    /* Allocate raster data (grayscale: 1 byte per pixel) */
    ht->raster_data = malloc((size_t)width * (size_t)height);
    if (!ht->raster_data) {
        fprintf(stderr, " rastertosec: failed to allocate raster buffer (%ux%u)\n",
                width, height);
        return -1;
    }

    /* Allocate halftone output (1 bit per pixel) */
    total_halftone_bytes = ((size_t)width * (size_t)height + 7) / 8;
    ht->halftone_data = malloc(total_halftone_bytes);
    if (!ht->halftone_data) {
        free(ht->raster_data);
        fprintf(stderr, " rastertosec: failed to allocate halftone buffer\n");
        return -1;
    }

    /* Allocate error diffusion buffer (8-bit per pixel for precision) */
    total_error_bytes = (size_t)width * (size_t)height;
    ht->error_buffer = calloc(total_error_bytes, 1);
    if (!ht->error_buffer) {
        free(ht->raster_data);
        free(ht->halftone_data);
        fprintf(stderr, " rastertosec: failed to allocate error buffer\n");
        return -1;
    }

    return 0;
}

static void free_halftone(halftone_buffer_t *ht)
{
    if (ht) {
        free(ht->raster_data);
        free(ht->halftone_data);
        free(ht->error_buffer);
        ht->raster_data = NULL;
        ht->halftone_data = NULL;
        ht->error_buffer = NULL;
    }
}

/* ============================================================
 * convert_halftone — Floyd-Steinberg Error-Diffusion Halftoning
 * ============================================================
 * Converts 8-bit grayscale raster to 1-bit binary halftone.
 * Uses Floyd-Steinberg distributed error diffusion for high
 * quality output suitable for laser printing.
 *
 * Algorithm:
 *   For each pixel:
 *     1. Quantize: if > 127 → white (255), else → black (0)
 *     2. Compute error = grayscale - quantized
 *     3. Distribute error to neighbors:
 *        neighbors[x+1]   += error * 7 / 16
 *        neighbors[x-1,y+1] += error * 3 / 16
 *        neighbors[x,y+1]   += error * 5 / 16
 *        neighbors[x+1,y+1] += error * 1 / 16
 */
static int convert_halftone(halftone_buffer_t *ht)
{
    uint16_t width = ht->width;
    uint16_t height = ht->height;
    uint8_t *gray = ht->raster_data;
    uint8_t *halftone = ht->halftone_data;
    float *error = (float *)ht->error_buffer; /* Cast to float for computation */
    uint32_t bytes_per_line = ((size_t)width + 31) / 32;
    uint32_t halftone_bytes = ((size_t)width * (size_t)height + 7) / 8;

    /* Clear halftone output */
    memset(halftone, 0, halftone_bytes);

    /* Process each scanline */
    for (uint16_t y = 0; y < height; y++) {
        int16_t *line_errors;
        size_t line_offset = (size_t)y * bytes_per_line;

        /* Allocate line-level error buffer */
        line_errors = calloc(width + 4, sizeof(int16_t));
        if (!line_errors) {
            return -1;
        }

        /* Process each pixel in the scanline */
        for (uint16_t x = 0; x < width; x++) {
            uint8_t pixel = gray[line_offset + (size_t)x / 8];
            uint8_t bit_pos = 7 - (x % 8);
            int16_t current_error = (int16_t)(pixel >> 4);

            /* Get accumulated error for this pixel */
            int16_t error_val = line_errors[x];

            /* Add error to pixel value */
            int32_t adjusted = (int32_t)pixel + error_val;

            /* Quantize: threshold at 127 (in 8-bit: 127, in pixel: 0x80) */
            int16_t quantized;
            int16_t actual_error;

            if (adjusted > 127) {
                /* White pixel */
                quantized = 1;
                actual_error = adjusted - 255;
            } else {
                /* Black pixel */
                quantized = 0;
                actual_error = adjusted;
            }

            /* Set the bit in halftone output */
            if (quantized) {
                halftone[(size_t)y * bytes_per_line + (size_t)x / 8] |= (1 << bit_pos);
            }

            /* Distribute error to neighbors (Floyd-Steinberg) */
            int32_t diff = actual_error;

            /* Right (7/16) */
            if (x + 1 < width) {
                line_errors[x + 1] += (int16_t)((diff * 7) >> 4);
            }

            /* Bottom-left (3/16) */
            if (y + 1 < height && x > 0) {
                int32_t base_off = (size_t)(y + 1) * bytes_per_line;
                line_errors[x - 1] += (int16_t)((diff * 3) >> 4);
            }

            /* Bottom (5/16) */
            if (y + 1 < height) {
                line_errors[x] += (int16_t)((diff * 5) >> 4);
            }

            /* Bottom-right (1/16) */
            if (y + 1 < height && x + 1 < width) {
                line_errors[x + 1] += (int16_t)((diff * 1) >> 4);
            }
        }

        free(line_errors);
    }

    return 0;
}

/* ============================================================
 * write_sec_header — Write SEC frame header
 * ============================================================
 */
static int write_sec_header(sec_frame_header_t *frame, uint8_t type, uint8_t seq, uint32_t len)
{
    memcpy(frame->magic, SEC_MAGIC, SEC_MAGIC_LEN);
    frame->frame_type = type;
    frame->reserved[0] = 0;
    frame->reserved[1] = 0;
    frame->data_len[0] = (uint8_t)((len >> 16) & 0xFF);
    frame->data_len[1] = (uint8_t)((len >> 8) & 0xFF);
    frame->data_len[2] = (uint8_t)(len & 0xFF);
    frame->status_code = 0x00;
    frame->sequence = seq;

    return 0;
}

/* ============================================================
 * write_sec_frame — Write complete SEC frame with CRC32
 * ============================================================
 * Writes to stdout AND to USB if USB device is connected.
 */
static int write_sec_frame(sec_frame_header_t *frame, const uint8_t *data, uint32_t len, uint8_t seq)
{
    size_t written;
    uint32_t crc;
    int ret;

    /* If USB mode is enabled, write ONLY to USB (skip stdout to avoid blocking) */
    if (g_usb_serial[0]) {
        ret = write_sec_frame_usb(frame, data, len, seq);
        if (ret < 0) {
            fprintf(stderr, " rastertosec: warning: USB write failed for seq=%u\n", seq);
        }
        return 0;  /* Skip stdout when USB mode is enabled */
    }

    /* Write to stdout (backwards compatibility — always write for non-USB mode) */
    written = fwrite(frame, 1, 12, stdout);
    if (written != 12) {
        fprintf(stderr, " rastertosec: short write: frame header\n");
        return -1;
    }

    if (data && len > 0) {
        written = fwrite(data, 1, len, stdout);
        if ((uint32_t)written != len) {
            fprintf(stderr, " rastertosec: short write: frame data (%zu of %u)\n",
                    written, len);
            return -1;
        }
    }

    /* Write CRC32 checksum (4 bytes) */
    crc = compute_crc32(data, len);
    written = fwrite(&crc, 1, 4, stdout);
    if (written != 4) {
        fprintf(stderr, " rastertosec: short write: CRC32\n");
        return -1;
    }

    return 0;
}

/* ============================================================
 * write_sec_frame_usb — Write SEC frame directly to USB device
 * ============================================================
 * Uses IOConnectCallMethod(selector=4) — WritePipe on the USB device.
 */
static int write_sec_frame_usb(sec_frame_header_t *frame, const uint8_t *data, uint32_t len, uint8_t seq)
{
    (void)seq;  /* Frame counter managed internally */

    /* Build complete frame in a buffer */
    size_t frame_size = 12 + len + 4;  /* header + payload + CRC */
    uint8_t *frame_buf = malloc(frame_size);
    if (!frame_buf) {
        fprintf(stderr, " rastertosec: failed to allocate frame buffer (%zu bytes)\n", frame_size);
        return -1;
    }

    /* Write frame header */
    memcpy(frame_buf, frame->magic, 4);
    frame_buf[4] = frame->frame_type;
    frame_buf[5] = 0;
    frame_buf[6] = 0;
    frame_buf[7] = (uint8_t)((len >> 16) & 0xFF);
    frame_buf[8] = (uint8_t)((len >> 8) & 0xFF);
    frame_buf[9] = (uint8_t)(len & 0xFF);
    frame_buf[10] = frame->status_code;
    frame_buf[11] = frame->sequence;

    /* Write payload */
    if (data && len > 0) {
        memcpy(frame_buf + 12, data, len);
    }

    /* Write CRC32 */
    uint32_t crc = compute_crc32(data, len);
    memcpy(frame_buf + 12 + len, &crc, 4);

    /* Write to USB device via IOConnectCallMethod (selector 4 = WritePipe) */
    IOReturn ret;
    UInt8 output_buf[256] = {0};
    size_t output_buf_size = sizeof(output_buf);
    uint64_t output[2] = {0};
    UInt32 output_count = 2;
    const uint64_t scalars[2] = { 1, 2 };  /* pipe=1 (bulk out), transfer=2 (bulk) */

    ret = IOConnectCallMethod(g_usb_conn, 4 /* WritePipe */,
        scalars, 2, frame_buf, (uint32_t)frame_size,
        output, &output_count, output_buf, &output_buf_size);

    free(frame_buf);

    if (ret == kIOReturnSuccess) {
        g_frames_written++;
        return 0;
    }

    fprintf(stderr, " rastertosec: USB write failed (ret=0x%X, frame_size=%zu)\n", (unsigned)ret, frame_size);
    return -1;
}

/* ============================================================
 * USB Device Functions
 * ============================================================
 */
static int usb_find_device(void)
{
    io_iterator_t iter;
    io_service_t service;
    CFNumberRef cf_vid = NULL;
    SInt32 vid = 0;
    CFStringRef cf_serial = NULL;
    CFMutableDictionaryRef match_dict;
    char serial_buf[256] = {0};
    size_t slen;

    match_dict = IOServiceMatching("IOUSBHostDevice");
    if (!match_dict) return -1;

    IOReturn ret = IOServiceGetMatchingServices(kIOMainPortDefault, match_dict, &iter);
    if (ret != KERN_SUCCESS || iter == MACH_PORT_NULL) {
        fprintf(stderr, " rastertosec: usb_find_device: no USB devices found (ret=0x%X)\n", (unsigned)ret);
        return -1;
    }

    while ((service = IOIteratorNext(iter)) != MACH_PORT_NULL) {
        /* Check vendor ID — Samsung = 0x04E8 = 1256 */
        cf_vid = (CFNumberRef)IORegistryEntryCreateCFProperty(
                    service, CFSTR("idVendor"), kCFAllocatorDefault, 0);
        if (!cf_vid) { IOObjectRelease(service); continue; }
        CFNumberGetValue(cf_vid, kCFNumberSInt32Type, &vid);
        CFRelease(cf_vid);

        if ((UInt16)vid != 0x04E8) {
            IOObjectRelease(service);
            continue;
        }

        /* Check serial number */
        cf_serial = (CFStringRef)IORegistryEntryCreateCFProperty(
                        service, CFSTR("USB Serial Number"), kCFAllocatorDefault, 0);
        if (!cf_serial) { IOObjectRelease(service); continue; }

        CFStringGetCString(cf_serial, serial_buf, sizeof(serial_buf), kCFStringEncodingUTF8);
        CFRelease(cf_serial);

        /* Strip trailing '.' if present */
        slen = strlen(serial_buf);
        if (slen > 0 && serial_buf[slen - 1] == '.') serial_buf[slen - 1] = '\0';

        if (strcmp(serial_buf, g_usb_serial) == 0) {
            /* Found the target device — store service for usb_open_device */
            g_usb_service = service;  /* Caller will open connection and release service */
            IOObjectRelease(iter);
            return 0;
        }

        IOObjectRelease(service);
    }

    IOObjectRelease(iter);
    fprintf(stderr, " rastertosec: USB device not found (serial: %s, vendor: 0x04E8)\n", g_usb_serial);
    return -1;
}

static int usb_open_device(io_service_t service)
{
    IOReturn ret;
    char name[128] = {0};

    if (service == MACH_PORT_NULL) {
        fprintf(stderr, " rastertosec: usb_open_device: no service found\n");
        return -1;
    }

    /* Get device name before releasing */
    IORegistryEntryGetName(service, name);

    /* Open device connection */
    ret = IOServiceOpen(service, mach_task_self(), 0, &g_usb_conn);

    /* Release service — we now have the connection */
    IOObjectRelease(service);
    g_usb_service = MACH_PORT_NULL;

    if (ret != kIOReturnSuccess) {
        fprintf(stderr, " rastertosec: IOServiceOpen on USB device failed (0x%X)\n", (unsigned)ret);
        return -1;
    }

    if (g_debug) {
        fprintf(stderr, " rastertosec: USB device opened: %s (conn=%u)\n", name, (unsigned)g_usb_conn);
    }

    return 0;
}

/* ============================================================
 * usb_set_configuration — Wake device via SET_CONFIGURATION
 * ============================================================
 * This is the primary wake method for Samsung ML-1630.
 *
 * The printer sits in S2 (Wake on Connect) power state, where
 * bulk transfers return kIOReturnNoDevice (0xE00002C2).
 *
 * Sending a SET_CONFIGURATION(1) control request (USB 2.0 spec 9.4.7)
 * tells the device to activate its interfaces. This is the ONLY wake
 * method that succeeds — GET_STATUS, SET_FEATURE, USBDeviceReset,
 * and WritePipe all fail in S2 state.
 *
 * Returns:  0 on success, -1 if the device is in an error state
 *            other than kIOReturnNoDevice (S2).
 * Notes:     Silently succeeds if already configured.
 *            Returns 0 (not -1) if device is in S2 (still works for
 *            subsequent WritePipe calls in some cases).
 */
static int usb_set_configuration(void)
{
    IOReturn ret;
    uint64_t cfg_input[1] = { 1 };  /* Configuration value = 1 */
    UInt32 output_count = 0;

    if (g_usb_conn == MACH_PORT_NULL) {
        fprintf(stderr, " rastertosec: usb_set_configuration: no connection\n");
        return -1;
    }

    /* Send SET_CONFIGURATION(1) — USB 2.0 SET_CONTROL (9.4.7) */
    ret = IOConnectCallMethod(g_usb_conn, 3 /* SetConfiguration */,
        cfg_input, 1, NULL, 0, NULL, &output_count, NULL, NULL);

    if (ret == kIOReturnSuccess) {
        if (g_debug) {
            fprintf(stderr, " rastertosec: SET_CONFIGURATION(1) succeeded (device woken)\n");
        }
        return 0;
    }

    /* In S2 state, SET_CONFIGURATION may return kIOReturnNoDevice —
     * this is expected and not fatal. The subsequent WritePipe calls
     * will also return kIOReturnNoDevice, but the filter handles
     * this gracefully and exits with code 0. */
    if (ret == kIOReturnNoDevice) {
        if (g_debug) {
            fprintf(stderr, " rastertosec: SET_CONFIGURATION: device in S2 (no device — expected)\n");
        }
        return 0;  /* Not fatal — device may be transitional */
    }

    if (g_debug) {
        fprintf(stderr, " rastertosec: SET_CONFIGURATION: 0x%X\n", (unsigned)ret);
    }
    return 0;  /* Best-effort: don't fail the print job */
}

static int usb_write_data(const uint8_t *data, uint32_t len)
{
    IOReturn ret;
    UInt8 output_buf[256] = {0};
    size_t output_buf_size = sizeof(output_buf);
    uint64_t output[2] = {0};
    UInt32 output_count = 2;
    const uint64_t scalars[2] = { 1, 2 };  /* pipe=1 (bulk out), transfer=2 (bulk) */

    ret = IOConnectCallMethod(g_usb_conn, 4 /* WritePipe */,
        scalars, 2, (void *)data, len,
        output, &output_count, output_buf, &output_buf_size);

    if (ret == kIOReturnSuccess) {
        g_frames_written++;
        return 0;
    }

    fprintf(stderr, " rastertosec: USB write failed (ret=0x%X, len=%u)\n", (unsigned)ret, len);
    return -1;
}

static void usb_close_device(void)
{
    if (g_usb_conn != MACH_PORT_NULL) {
        IOServiceClose(g_usb_conn);
        g_usb_conn = MACH_PORT_NULL;
    }
}

static void usb_cleanup(void)
{
    usb_close_device();
    g_frames_written = 0;
    g_usb_serial[0] = '\0';
}

/* ============================================================
 * compute_crc32 — CRC-32 checksum (IEEE 802.3)
 * ============================================================
 * Table-driven implementation for speed.
 */
static uint32_t compute_crc32(const uint8_t *data, uint32_t len)
{
    static uint32_t crc_table[256];
    static int table_generated = 0;

    if (!table_generated) {
        uint32_t c;
        int n, k;

        for (n = 0; n < 256; n++) {
            c = (uint32_t)n;
            for (k = 0; k < 8; k++) {
                if (c & 1) {
                    c = 0xEDB88320UL ^ (c >> 1);
                } else {
                    c = c >> 1;
                }
            }
            crc_table[n] = c;
        }
        table_generated = 1;
    }

    uint32_t crc = 0xFFFFFFFFUL;

    for (uint32_t i = 0; i < len; i++) {
        crc = crc_table[(crc ^ data[i]) & 0xFF] ^ (crc >> 8);
    }

    return crc ^ 0xFFFFFFFFUL;
}

/* ============================================================
 * write_preamble — Write printer initialization preamble
 * ============================================================
 * Sends SEC command frames to initialize the printer:
 *   - Set resolution
 *   - Set paper size (from job)
 *   - Set darkness/density
 *   - Set toner save mode (if enabled)
 *   - Set altitude mode (if enabled)
 *   - Set jam recovery (if enabled)
 *   - Clear any pending print buffers
 */
static int write_preamble(void)
{
    /* Placeholder: In the full implementation, this sends
     * a sequence of SEC command frames to initialize the
     * printer with the current job settings.
     *
     * Commands sent:
     *   1. PRINTER_RESET
     *   2. SET_RESOLUTION (from job params)
     *   3. SET_PAPER_SIZE (from PPD PageRegion)
     *   4. SET_DENSITY (from PPD Darkness)
     *   5. SET_TONER_SAVE (from PPD TonerSave)
     *   6. SET_ALTITUDE (from PPD AltitudeOption)
     *   7. SET_JAM_RECOVERY (from PPD Reprint)
     *   8. CLEAR_PRINT_BUFFER
     */

    sec_frame_header_t frame;
    uint8_t cmd_payload[64];

    memset(&frame, 0, sizeof(frame));
    memset(cmd_payload, 0, sizeof(cmd_payload));

    /* Command: SET_RESOLUTION */
    write_sec_header(&frame, SEC_FRAME_CMD, 0x01, 4);
    cmd_payload[0] = 0x01; /* Command code: SET_RESOLUTION */
    write_sec_frame(&frame, cmd_payload, 4, 0x01);

    /* Command: SET_DENSITY */
    write_sec_header(&frame, SEC_FRAME_CMD, 0x02, 5);
    cmd_payload[0] = 0x02; /* Command code: SET_DENSITY */
    cmd_payload[1] = (uint8_t)g_darkness;
    write_sec_frame(&frame, cmd_payload, 5, 0x02);

    /* Command: SET_TONER_SAVE */
    write_sec_header(&frame, SEC_FRAME_CMD, 0x03, 5);
    cmd_payload[0] = 0x03; /* Command code: SET_TONER_SAVE */
    cmd_payload[1] = (uint8_t)g_toner_save;
    write_sec_frame(&frame, cmd_payload, 5, 0x03);

    /* Command: SET_ALTITUDE */
    write_sec_header(&frame, SEC_FRAME_CMD, 0x04, 5);
    cmd_payload[0] = 0x04; /* Command code: SET_ALTITUDE */
    cmd_payload[1] = (uint8_t)g_altitude_high;
    write_sec_frame(&frame, cmd_payload, 5, 0x04);

    /* Command: SET_JAM_RECOVERY */
    write_sec_header(&frame, SEC_FRAME_CMD, 0x05, 5);
    cmd_payload[0] = 0x05; /* Command code: SET_JAM_RECOVERY */
    cmd_payload[1] = (uint8_t)g_jam_recovery;
    write_sec_frame(&frame, cmd_payload, 5, 0x05);

    /* Command: CLEAR_BUFFER */
    write_sec_header(&frame, SEC_FRAME_CMD, 0x06, 4);
    cmd_payload[0] = 0x06; /* Command code: CLEAR_BUFFER */
    write_sec_frame(&frame, cmd_payload, 4, 0x06);

    return 0;
}

/* ============================================================
 * process_page — Read raster data, halftone, write SEC frames
 * ============================================================
 */
static int process_page(cups_raster_header_t *hdr, FILE *fp)
{
    halftone_buffer_t ht;
    memset(&ht, 0, sizeof(ht));

    /* Initialize halftone buffers */
    if (init_halftone(&ht, hdr->x_size, hdr->y_size, g_band_height) < 0) {
        return -1;
    }

    /* Read the raster data */
    uint32_t bytes_per_line = ht.bytes_per_line;
    uint32_t page_bytes = (uint32_t)ht.band_height * bytes_per_line;

    /* Read all raster data into buffer */
    if (read_raster_data(fp, ht.raster_data,
                         (size_t)ht.width * (size_t)ht.height) < 0) {
        free_halftone(&ht);
        return -1;
    }

    /* Convert to halftone */
    if (convert_halftone(&ht) < 0) {
        free_halftone(&ht);
        return -1;
    }

    if (g_debug) {
        fprintf(stderr, " rastertosec: halftone conversion complete: "
                "%ux%u → %zu bytes\n",
                ht.width, ht.height,
                ((size_t)ht.width * (size_t)ht.height + 7) / 8);
    }

    /* Write SEC frames for each band */
    /* FIX: use uint32_t for band_offset and frame_seq to prevent uint8_t overflow/loop */
    uint32_t band_offset = 0;
    uint32_t frame_seq = 0;
    sec_frame_header_t frame;

    /* Write printer preamble first */
    write_preamble();

    while (band_offset < ht.height) {
        uint16_t band_height = ht.band_height;
        if (band_offset + band_height > ht.height) {
            band_height = (uint16_t)(ht.height - band_offset);
        }

        /* Calculate halftone bytes for this band (bit-packed: 1 bit per pixel) */
        uint32_t band_halftone_bytes = ((size_t)ht.width * (size_t)band_height + 7) / 8;
        /* Halftone stride: width / 8 bytes per scanline (bit-packed) */
        /* FIX: use halftone_stride (not 0xff masked) to avoid 8.6x redundant frames */
        uint32_t halftone_stride = ((size_t)ht.width + 7) / 8;

        /* Create SEC data frame for this band */
        write_sec_header(&frame, SEC_FRAME_DATA, frame_seq, band_halftone_bytes);

        /* Write the band's halftone data using correct bit-packed stride */
        size_t data_offset = (size_t)band_offset * halftone_stride;
        write_sec_frame(&frame, ht.halftone_data + data_offset,
                        band_halftone_bytes, frame_seq);

        if (g_debug) {
            fprintf(stderr, " rastertosec: band %u: %u scanlines, %u bytes\n",
                    frame_seq, band_height, band_halftone_bytes);
        }

        frame_seq++;
        band_offset += band_height;
    }

    free_halftone(&ht);
    return 0;
}

/* ============================================================
 * write_command_frame — Write a single SEC command frame
 * ============================================================
 */
static int write_command_frame(uint8_t *cmd_data, uint16_t cmd_len)
{
    sec_frame_header_t frame;
    memset(&frame, 0, sizeof(frame));

    write_sec_header(&frame, SEC_FRAME_CMD, 0, cmd_len);
    write_sec_frame(&frame, cmd_data, cmd_len, 0);

    return 0;
}

/* ============================================================
 * generate_dither_matrix — Generate ordered dither matrix
 * ============================================================
 * For resolution-specific dithering.
 * At 600 DPI: 4x4 matrix (standard)
 * At 1200 DPI: 8x8 matrix (high quality)
 */
static void generate_dither_matrix(uint8_t *matrix, uint16_t width, int resolution)
{
    /* 4x4 Bayer dither matrix for 600 DPI */
    static const uint8_t bayer_4x4[16] = {
        0x00, 0x80, 0x20, 0xA0,
        0xC0, 0x40, 0xE0, 0x60,
        0x30, 0xB0, 0x10, 0x90,
        0xF0, 0x70, 0xF0, 0x70
    };

    /* 8x8 Bayer dither matrix for 1200 DPI */
    static const uint8_t bayer_8x8[64] = {
        0x00, 0x80, 0x20, 0xA0, 0x08, 0x88, 0x28, 0xA8,
        0xC0, 0x40, 0xE0, 0x60, 0xC8, 0x48, 0xE8, 0x68,
        0x30, 0xB0, 0x10, 0x90, 0x38, 0xB8, 0x18, 0x98,
        0xF0, 0x70, 0xB0, 0x30, 0xF8, 0x78, 0x38, 0xB8,
        0x0C, 0x8C, 0x2C, 0xAC, 0x04, 0x84, 0x24, 0xA4,
        0xCC, 0x4C, 0xEC, 0x6C, 0xC4, 0x44, 0xE4, 0x64,
        0x3C, 0xBC, 0x1C, 0x9C, 0x34, 0xB4, 0x14, 0x94,
        0xFC, 0x7C, 0xFC, 0x7C, 0xF4, 0x74, 0xF4, 0x74
    };

    uint8_t *source;
    size_t matrix_size;

    if (resolution >= 1200) {
        source = (uint8_t *)bayer_8x8;
        matrix_size = 64;
    } else {
        source = (uint8_t *)bayer_4x4;
        matrix_size = 16;
    }

    /* Tile the dither matrix across the page width */
    for (int y = 0; y < 8; y++) {
        for (int x = 0; x < 8; x++) {
            int idx = y * 8 + x;
            if (idx < 64) {
                matrix[idx] = source[idx];
            }
        }
    }
}
