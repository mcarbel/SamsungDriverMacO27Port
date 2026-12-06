/*
 * rastertosec — Samsung ML-1630 Series CUPS Raster to QPDL/SPL-2 Filter
 *
 * Native Apple Silicon (ARM64) CUPS filter for macOS.
 * Reads standard CUPS Raster v2 pages via libcupsimage (cupsRaster*) and
 * writes PJL + QPDL v2 (Algorithm 0x11) output to stdout for delivery by
 * CUPS's built-in USB backend (usb://Samsung/ML-1630...).
 *
 * Usage (invoked by CUPS):
 *   rastertosec job-id user title copies options [file]
 *
 * Wire protocol (Samsung ML-1630, QPDL v2 / SPL-2):
 *   1. PJL job header ending with "@PJL ENTER LANGUAGE = QPDL\n"
 *   2. For each page:
 *        - 17-byte QPDL v2 Begin-Page header (signature 0x00, 300-DPI grid)
 *        - Non-empty 128-line bands (FixedBandWidth: 620 B @ 600 DPI,
 *          1240 B @ 1200x600 DPI), column-major, inverted, compressed with
 *          QPDL Algorithm 0x11, framed with 11-byte band header (0x0C),
 *          4-byte endianness sub-header (0x09ABCDEF LE), and 4-byte BE sum
 *        - 3-byte QPDL End-Page footer (signature 0x01 + copies BE16)
 *   3. PJL job footer: 0x09 + "\x1b%-12345X"
 */

#include <ctype.h>
#include <errno.h>
#include <fcntl.h>
#include <math.h>
#include <signal.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>

#include <cups/cups.h>
#include <cups/raster.h>

/* QPDL v2 protocol constants for Samsung ML-1630 */
#define QPDL_VERSION             2U
#define QPDL_SIG_BEGIN_PAGE      0x00U
#define QPDL_SIG_END_PAGE        0x01U
#define QPDL_SIG_END_DOC         0x09U
#define QPDL_SIG_BAND            0x0CU
#define QPDL_ALGO_0X11           0x11U
#define QPDL_SUBHDR_MAGIC        0x09ABCDEFU

/* Algorithm 0x11 compression constants */
#define ALGO11_SAMPLE_RATE       0x800U /* 2048 */
#define ALGO11_TABLE_SIZE        0x40U  /* 64 offset entries */
#define ALGO11_MAX_LITERAL       0x80U  /* 128 raw bytes per run */
#define ALGO11_MAX_MATCH         0x202U /* 514 bytes max match */
#define ALGO11_MIN_MATCH         0x03U  /* 3 bytes min match */
#define ALGO11_COMPRESS_FLAG     0x80U

/* ML-1630 hardware geometry */
#define ML1630_FIXED_WIDTH_600   4960U  /* 620 bytes at 600 DPI */
#define ML1630_BAND_HEIGHT_600   128U
#define ML1630_BAND_HEIGHT_300   64U

typedef struct {
    int density;              /* 1..5, default 3 */
    int toner_save;           /* -1=printer default, 0=off, 1=on */
    int altitude_high;        /* 0=LOW, 1=HIGH */
    int jam_recovery;         /* 0=OFF, 1=ON */
    uint8_t paper_source;     /* 1=Auto, 2=Manual, 4=Tray1 */
    char paper_type[32];      /* OFF, NORMAL, THICK, THIN, BOND, CARD, LABEL, OHP, RECYCLED */
    char page_size_name[64];  /* Optional PageSize override from options */
} job_options_t;

typedef struct {
    uint32_t count;
    uint32_t offset;
} offset_occur_t;

static volatile sig_atomic_t g_canceled = 0;

static void handle_sigterm(int sig)
{
    (void)sig;
    g_canceled = 1;
}

static bool write_all(int fd, const uint8_t *buf, size_t len)
{
    while (len > 0) {
        ssize_t n = write(fd, buf, len);
        if (n < 0) {
            if (errno == EINTR) {
                continue;
            }
            fprintf(stderr, "ERROR: rastertosec: write failed: %s\n", strerror(errno));
            return false;
        }
        buf += (size_t)n;
        len -= (size_t)n;
    }
    return true;
}

static void sanitize_pjl_string(const char *src, char *dst, size_t dst_size)
{
    if (dst_size == 0) {
        return;
    }
    if (!src) {
        dst[0] = '\0';
        return;
    }

    size_t j = 0;
    for (size_t i = 0; src[i] != '\0' && j + 1 < dst_size; i++) {
        unsigned char c = (unsigned char)src[i];
        if (c < 0x20U || c == 0x7FU || c == '"' || c == '\\') {
            dst[j++] = ' ';
        } else {
            dst[j++] = (char)c;
        }
    }
    dst[j] = '\0';
}

static void map_media_type_name(const char *val, char *out, size_t out_size)
{
    if (!val || val[0] == '\0') {
        snprintf(out, out_size, "OFF");
        return;
    }

    /* Handle PPD strings like "@PJL SET PAPERTYPE = NORMAL" */
    const char *eq = strchr(val, '=');
    if (eq) {
        val = eq + 1;
        while (*val && isspace((unsigned char)*val)) {
            val++;
        }
    }

    if (strcasecmp(val, "Default") == 0 || strcasecmp(val, "OFF") == 0) {
        snprintf(out, out_size, "OFF");
    } else if (strcasecmp(val, "Plain") == 0 || strcasecmp(val, "NORMAL") == 0) {
        snprintf(out, out_size, "NORMAL");
    } else if (strcasecmp(val, "Thick") == 0) {
        snprintf(out, out_size, "THICK");
    } else if (strcasecmp(val, "Thin") == 0) {
        snprintf(out, out_size, "THIN");
    } else if (strcasecmp(val, "Bond") == 0) {
        snprintf(out, out_size, "BOND");
    } else if (strcasecmp(val, "Card") == 0 || strcasecmp(val, "CardStock") == 0) {
        snprintf(out, out_size, "CARD");
    } else if (strcasecmp(val, "Label") == 0 || strcasecmp(val, "Labels") == 0) {
        snprintf(out, out_size, "LABEL");
    } else if (strcasecmp(val, "Transparency") == 0 || strcasecmp(val, "OHP") == 0) {
        snprintf(out, out_size, "OHP");
    } else if (strcasecmp(val, "Recycled") == 0) {
        snprintf(out, out_size, "RECYCLED");
    } else if (strcasecmp(val, "Cotton") == 0) {
        snprintf(out, out_size, "COTTON");
    } else if (strcasecmp(val, "Envelope") == 0 || strcasecmp(val, "ENV") == 0) {
        snprintf(out, out_size, "ENV");
    } else {
        snprintf(out, out_size, "OFF");
    }
}

static void parse_job_options(const char *opt_str, job_options_t *opts)
{
    memset(opts, 0, sizeof(*opts));
    opts->density = 3;
    opts->toner_save = -1;
    opts->altitude_high = 0;
    opts->jam_recovery = 0;
    opts->paper_source = 1; /* Automatic selection */
    snprintf(opts->paper_type, sizeof(opts->paper_type), "OFF");

    cups_option_t *cups_opts = NULL;
    int num_opts = cupsParseOptions(opt_str ? opt_str : "", 0, &cups_opts);

    const char *v = cupsGetOption("Darkness", num_opts, cups_opts);
    if (!v) {
        v = cupsGetOption("TonerDensity", num_opts, cups_opts);
    }
    if (v) {
        if (strcasecmp(v, "Light") == 0) {
            opts->density = 1;
        } else if (strcasecmp(v, "Normal") == 0) {
            opts->density = 3;
        } else if (strcasecmp(v, "Dark") == 0) {
            opts->density = 5;
        } else {
            int d = atoi(v);
            if (d >= 1 && d <= 5) {
                opts->density = d;
            }
        }
    }

    v = cupsGetOption("TonerSave", num_opts, cups_opts);
    if (!v) {
        v = cupsGetOption("EconoMode", num_opts, cups_opts);
    }
    if (v) {
        if (strcasecmp(v, "On") == 0 || strcasecmp(v, "True") == 0 || strcmp(v, "1") == 0) {
            opts->toner_save = 1;
        } else if (strcasecmp(v, "Off") == 0 || strcasecmp(v, "False") == 0) {
            opts->toner_save = 0;
        }
    }

    v = cupsGetOption("AltitudeOption", num_opts, cups_opts);
    if (!v) {
        v = cupsGetOption("Altitude", num_opts, cups_opts);
    }
    if (v) {
        if (strcasecmp(v, "On") == 0 || strcasecmp(v, "HIGH") == 0 || strcasecmp(v, "True") == 0) {
            opts->altitude_high = 1;
        }
    }

    v = cupsGetOption("Reprint", num_opts, cups_opts);
    if (!v) {
        v = cupsGetOption("JamRecovery", num_opts, cups_opts);
    }
    if (v) {
        if (strcasecmp(v, "On") == 0 || strcasecmp(v, "True") == 0 || strcmp(v, "1") == 0) {
            opts->jam_recovery = 1;
        }
    }

    v = cupsGetOption("MediaType", num_opts, cups_opts);
    if (v) {
        map_media_type_name(v, opts->paper_type, sizeof(opts->paper_type));
    }

    v = cupsGetOption("InputSlot", num_opts, cups_opts);
    if (v) {
        if (strcasecmp(v, "Manual") == 0) {
            opts->paper_source = 2;
        } else if (strcasecmp(v, "Tray1") == 0 || strcasecmp(v, "Upper") == 0) {
            opts->paper_source = 4;
        } else {
            opts->paper_source = 1;
        }
    }

    v = cupsGetOption("PageSize", num_opts, cups_opts);
    if (!v) {
        v = cupsGetOption("media", num_opts, cups_opts);
    }
    if (v) {
        snprintf(opts->page_size_name, sizeof(opts->page_size_name), "%s", v);
    }

    cupsFreeOptions(num_opts, cups_opts);

    /* Optional environment overrides for standalone testing */
    const char *env;
    if ((env = getenv("DARKNESS")) != NULL) {
        int d = atoi(env);
        if (d >= 1 && d <= 5) {
            opts->density = d;
        }
    }
    if ((env = getenv("TONER_SAVE")) != NULL) {
        opts->toner_save = atoi(env) != 0 ? 1 : 0;
    }
    if ((env = getenv("HIGH_ALTITUDE")) != NULL) {
        opts->altitude_high = atoi(env) != 0 ? 1 : 0;
    }
    if ((env = getenv("JAM_RECOVERY")) != NULL) {
        opts->jam_recovery = atoi(env) != 0 ? 1 : 0;
    }
}

static uint8_t map_paper_size_code(const char *name, float width_pts, float height_pts)
{
    if (name && name[0] != '\0') {
        if (strcasecmp(name, "Letter") == 0 || strcasecmp(name, "na_letter_8.5x11in") == 0) return 0;
        if (strcasecmp(name, "Legal") == 0 || strcasecmp(name, "na_legal_8.5x14in") == 0) return 1;
        if (strcasecmp(name, "A4") == 0 || strcasecmp(name, "iso_a4_210x297mm") == 0) return 2;
        if (strcasecmp(name, "Executive") == 0) return 3;
        if (strcasecmp(name, "Ledger") == 0) return 4;
        if (strcasecmp(name, "A3") == 0) return 5;
        if (strcasecmp(name, "Env10") == 0) return 6;
        if (strcasecmp(name, "Monarch") == 0) return 7;
        if (strcasecmp(name, "C5") == 0) return 8;
        if (strcasecmp(name, "DL") == 0) return 9;
        if (strcasecmp(name, "B4") == 0) return 10;
        if (strcasecmp(name, "B5") == 0 || strcasecmp(name, "B5-JIS") == 0) return 11;
        if (strcasecmp(name, "ISOB5") == 0 || strcasecmp(name, "B5-ISO") == 0 || strcasecmp(name, "EnvISOB5") == 0) return 12;
        if (strcasecmp(name, "Postcard") == 0) return 14;
        if (strcasecmp(name, "A5") == 0 || strcasecmp(name, "iso_a5_148x210mm") == 0) return 16;
        if (strcasecmp(name, "A6") == 0 || strcasecmp(name, "iso_a6_105x148mm") == 0) return 17;
        if (strcasecmp(name, "B6") == 0) return 18;
        if (strcasecmp(name, "C6") == 0) return 23;
        if (strcasecmp(name, "Folio") == 0) return 24;
        if (strcasecmp(name, "Oficio") == 0) return 28;
    }

    /* Fallback match by dimensions in points (+/- 4 pt) */
    static const struct {
        float w;
        float h;
        uint8_t code;
    } dims[] = {
        { 612.0f,  792.0f,  0 }, /* Letter */
        { 612.0f, 1008.0f,  1 }, /* Legal */
        { 595.0f,  842.0f,  2 }, /* A4 */
        { 522.0f,  756.0f,  3 }, /* Executive */
        { 516.0f,  729.0f, 11 }, /* JIS B5 */
        { 499.0f,  709.0f, 12 }, /* ISO B5 */
        { 420.0f,  595.0f, 16 }, /* A5 */
        { 297.0f,  420.0f, 17 }, /* A6 */
        { 612.0f,  936.0f, 24 }, /* Folio */
        { 612.0f,  972.0f, 28 }, /* Oficio */
    };

    for (size_t i = 0; i < sizeof(dims) / sizeof(dims[0]); i++) {
        if (fabsf(width_pts - dims[i].w) <= 4.0f && fabsf(height_pts - dims[i].h) <= 4.0f) {
            return dims[i].code;
        }
    }

    return 21; /* Custom */
}

static bool send_pjl_header(const char *user, const char *title,
                            const job_options_t *opts,
                            const cups_page_header2_t *first_hdr)
{
    char safe_user[64];
    char safe_title[128];
    char paper_type[32];
    char buf[1024];

    sanitize_pjl_string(user, safe_user, sizeof(safe_user));
    sanitize_pjl_string(title, safe_title, sizeof(safe_title));

    snprintf(paper_type, sizeof(paper_type), "%s", opts->paper_type);
    if (strcmp(paper_type, "OFF") == 0 && first_hdr && first_hdr->MediaType[0] != '\0') {
        map_media_type_name(first_hdr->MediaType, paper_type, sizeof(paper_type));
    }

    time_t now = time(NULL);
    struct tm tm_now;
    localtime_r(&now, &tm_now);

    int pos = 0;
    pos += snprintf(buf + pos, sizeof(buf) - (size_t)pos,
                    "\x1b%%-12345X@PJL DEFAULT SERVICEDATE=%04d%02d%02d\n"
                    "@PJL SET USERNAME=\"%s\"\n"
                    "@PJL SET JOBNAME=\"%s\"\n",
                    tm_now.tm_year + 1900, tm_now.tm_mon + 1, tm_now.tm_mday,
                    safe_user, safe_title);

    if (opts->toner_save == 1) {
        pos += snprintf(buf + pos, sizeof(buf) - (size_t)pos, "@PJL SET ECONOMODE=ON\n");
    } else if (opts->toner_save == 0) {
        pos += snprintf(buf + pos, sizeof(buf) - (size_t)pos, "@PJL SET ECONOMODE=OFF\n");
    }

    pos += snprintf(buf + pos, sizeof(buf) - (size_t)pos,
                    "@PJL SET JAMRECOVERY=%s\n"
                    "@PJL SET DUPLEX=OFF\n"
                    "@PJL SET PAPERTYPE=%s\n"
                    "@PJL SET ALTITUDE=%s\n"
                    "@PJL SET DENSITY=%d\n"
                    "@PJL SET RET=NORMAL\n"
                    "@PJL ENTER LANGUAGE = QPDL\n",
                    opts->jam_recovery ? "ON" : "OFF",
                    paper_type,
                    opts->altitude_high ? "HIGH" : "LOW",
                    opts->density);

    if (pos <= 0 || (size_t)pos >= sizeof(buf)) {
        fprintf(stderr, "ERROR: rastertosec: PJL header buffer overflow\n");
        return false;
    }

    return write_all(STDOUT_FILENO, (const uint8_t *)buf, (size_t)pos);
}

static bool send_pjl_footer(void)
{
    static const uint8_t footer[] = {
        QPDL_SIG_END_DOC,
        0x1B, '%', '-', '1', '2', '3', '4', '5', 'X'
    };
    return write_all(STDOUT_FILENO, footer, sizeof(footer));
}

/* ============================================================
 * Algorithm 0x11 Compression (Samsung QPDL/SPL-2)
 * ============================================================ */

static int compare_occurs_desc(const void *a, const void *b)
{
    const offset_occur_t *oa = (const offset_occur_t *)a;
    const offset_occur_t *ob = (const offset_occur_t *)b;
    if (ob->count > oa->count) return 1;
    if (ob->count < oa->count) return -1;
    if (oa->offset < ob->offset) return -1;
    if (oa->offset > ob->offset) return 1;
    return 0;
}

static void algo11_build_offset_table(const uint8_t *data, size_t size,
                                      uint16_t ptr_table[ALGO11_TABLE_SIZE])
{
    offset_occur_t occurs[ALGO11_SAMPLE_RATE];
    for (uint32_t i = 0; i < ALGO11_SAMPLE_RATE; i++) {
        occurs[i].count = 0;
        occurs[i].offset = i + 1U;
    }

    for (size_t i = ALGO11_SAMPLE_RATE; i < size; i += ALGO11_SAMPLE_RATE) {
        uint8_t b = data[i];
        for (uint32_t j = 1; j < ALGO11_SAMPLE_RATE; j++) {
            if (data[i - j] == b) {
                occurs[j - 1U].count++;
            }
        }
    }

    qsort(occurs, ALGO11_SAMPLE_RATE, sizeof(occurs[0]), compare_occurs_desc);

    bool has_one = false;
    for (uint32_t i = 0; i < ALGO11_TABLE_SIZE; i++) {
        ptr_table[i] = (uint16_t)occurs[i].offset;
        if (ptr_table[i] == 1U) {
            has_one = true;
        }
    }
    if (!has_one) {
        ptr_table[ALGO11_TABLE_SIZE - 1U] = 1U;
    }
}

static bool algo11_compress(const uint8_t *data, size_t size,
                            uint8_t **out_buf, size_t *out_size)
{
    uint16_t ptr_table[ALGO11_TABLE_SIZE];
    algo11_build_offset_table(data, size, ptr_table);

    /* Worst-case output: 4 + 128 + size + ceil(size / 128) + margin */
    size_t cap = 4U + (ALGO11_TABLE_SIZE * 2U) + size + (size / ALGO11_MAX_LITERAL) + 64U;
    uint8_t *out = malloc(cap);
    if (!out) {
        fprintf(stderr, "ERROR: rastertosec: out of memory allocating compression buffer\n");
        return false;
    }

    uint32_t uncomp_size = 0;
    size_t w = 4U;

    /* Emit 64 little-endian 16-bit offsets */
    for (uint32_t i = 0; i < ALGO11_TABLE_SIZE; i++) {
        uint16_t off = ptr_table[i];
        out[w++] = (uint8_t)(off & 0xFFU);
        out[w++] = (uint8_t)((off >> 8) & 0xFFU);
        if (off > uncomp_size) {
            uncomp_size = off;
        }
    }

    if (uncomp_size > ALGO11_MAX_LITERAL) {
        uncomp_size = ALGO11_MAX_LITERAL;
    }
    if (uncomp_size > size) {
        uncomp_size = (uint32_t)size;
    }

    /* Emit little-endian 32-bit uncompressed prefix length */
    out[0] = (uint8_t)(uncomp_size & 0xFFU);
    out[1] = (uint8_t)((uncomp_size >> 8) & 0xFFU);
    out[2] = (uint8_t)((uncomp_size >> 16) & 0xFFU);
    out[3] = (uint8_t)((uncomp_size >> 24) & 0xFFU);

    memcpy(out + w, data, uncomp_size);
    w += uncomp_size;

    size_t r = uncomp_size;
    size_t raw_count = 0;
    size_t raw_hdr_pos = 0;

    while (r < size) {
        size_t max_match = size - r;
        if (max_match > ALGO11_MAX_MATCH) {
            max_match = ALGO11_MAX_MATCH;
        }

        if (max_match >= ALGO11_MIN_MATCH) {
            size_t best_len = 0;
            uint32_t best_idx = 0;

            for (uint32_t i = 0; i < ALGO11_TABLE_SIZE; i++) {
                uint32_t off = ptr_table[i];
                if (off == 0 || off > r) {
                    continue;
                }
                const uint8_t *src = data + r;
                const uint8_t *ref = data + r - off;
                size_t len = 0;
                while (len < max_match && src[len] == ref[len]) {
                    len++;
                }
                if (len > best_len) {
                    best_len = len;
                    best_idx = i;
                    if (best_len == max_match) {
                        break;
                    }
                }
            }

            if (best_len >= ALGO11_MIN_MATCH) {
                if (raw_count > 0) {
                    out[raw_hdr_pos] = (uint8_t)(raw_count - 1U);
                    raw_count = 0;
                }
                uint32_t enc = (uint32_t)(best_len - 3U);
                out[w++] = (uint8_t)(ALGO11_COMPRESS_FLAG | (enc & 0x7FU));
                out[w++] = (uint8_t)(((enc >> 1) & 0xC0U) | (best_idx & 0x3FU));
                r += best_len;
                continue;
            }
        }

        /* Emit literal byte */
        if (raw_count == 0) {
            raw_hdr_pos = w++;
        }
        out[w++] = data[r++];
        raw_count++;
        if (raw_count == ALGO11_MAX_LITERAL) {
            out[raw_hdr_pos] = 0x7FU;
            raw_count = 0;
        }
    }

    if (raw_count > 0) {
        out[raw_hdr_pos] = (uint8_t)(raw_count - 1U);
    }

    *out_buf = out;
    *out_size = w;
    return true;
}

static bool is_empty_band(const uint8_t *band, size_t size)
{
    for (size_t i = 0; i < size; i++) {
        if (band[i] != 0) {
            return false;
        }
    }
    return true;
}

/* ============================================================
 * Page Raster Reading & Floyd-Steinberg Halftoning
 * ============================================================ */

static uint8_t *read_page_as_1bit_k(cups_raster_t *ras,
                                    const cups_page_header2_t *hdr,
                                    uint32_t *out_line_bytes)
{
    uint32_t width = hdr->cupsWidth;
    uint32_t height = hdr->cupsHeight;
    uint32_t bpp = hdr->cupsBitsPerPixel;
    uint32_t in_stride = hdr->cupsBytesPerLine;
    bool invert_w = (hdr->cupsColorSpace == CUPS_CSPACE_W ||
                     hdr->cupsColorSpace == CUPS_CSPACE_SW ||
                     hdr->cupsColorSpace == CUPS_CSPACE_RGB ||
                     hdr->cupsColorSpace == CUPS_CSPACE_SRGB);

    if (width == 0 || height == 0 || in_stride == 0) {
        fprintf(stderr, "ERROR: rastertosec: invalid page geometry %ux%u (stride=%u)\n",
                width, height, in_stride);
        return NULL;
    }

    if (bpp != 1 && bpp != 8 && bpp != 24) {
        fprintf(stderr, "ERROR: rastertosec: unsupported cupsBitsPerPixel=%u\n", bpp);
        return NULL;
    }

    uint32_t line_bytes = (width + 7U) / 8U;
    size_t plane_bytes = (size_t)line_bytes * (size_t)height;
    uint8_t *plane = calloc(1, plane_bytes);
    uint8_t *scanline = malloc(in_stride);
    int16_t *cur_err = NULL;
    int16_t *next_err = NULL;

    if (!plane || !scanline) {
        fprintf(stderr, "ERROR: rastertosec: failed to allocate page buffers (%zu bytes)\n",
                plane_bytes);
        free(plane);
        free(scanline);
        return NULL;
    }

    if (bpp != 1) {
        cur_err = calloc((size_t)width + 2U, sizeof(int16_t));
        next_err = calloc((size_t)width + 2U, sizeof(int16_t));
        if (!cur_err || !next_err) {
            fprintf(stderr, "ERROR: rastertosec: failed to allocate halftone error buffers\n");
            free(plane);
            free(scanline);
            free(cur_err);
            free(next_err);
            return NULL;
        }
    }

    uint8_t tail_mask = (width & 7U) ? (uint8_t)(0xFFU << (8U - (width & 7U))) : 0xFFU;

    for (uint32_t y = 0; y < height; y++) {
        if (g_canceled) {
            break;
        }
        unsigned nread = cupsRasterReadPixels(ras, scanline, in_stride);
        if (nread != in_stride) {
            fprintf(stderr, "ERROR: rastertosec: short raster read at row %u (%u of %u)\n",
                    y, nread, in_stride);
            free(plane);
            free(scanline);
            free(cur_err);
            free(next_err);
            return NULL;
        }

        uint8_t *dst_row = plane + (size_t)y * line_bytes;

        if (bpp == 1) {
            uint32_t copy_bytes = in_stride < line_bytes ? in_stride : line_bytes;
            if (invert_w) {
                for (uint32_t i = 0; i < copy_bytes; i++) {
                    dst_row[i] = (uint8_t)~scanline[i];
                }
            } else {
                memcpy(dst_row, scanline, copy_bytes);
            }
            dst_row[line_bytes - 1U] &= tail_mask;
        } else {
            memset(next_err, 0, ((size_t)width + 2U) * sizeof(int16_t));
            for (uint32_t x = 0; x < width; x++) {
                int32_t darkness;
                if (bpp == 8) {
                    uint8_t sample = scanline[x];
                    darkness = invert_w ? (255 - (int32_t)sample) : (int32_t)sample;
                } else {
                    const uint8_t *rgb = scanline + (size_t)x * 3U;
                    int32_t luma = (77 * rgb[0] + 150 * rgb[1] + 29 * rgb[2]) >> 8;
                    darkness = 255 - luma;
                }

                int32_t adjusted = darkness + cur_err[x + 1U];
                int32_t err;
                if (adjusted >= 128) {
                    dst_row[x >> 3] |= (uint8_t)(0x80U >> (x & 7U));
                    err = adjusted - 255;
                } else {
                    err = adjusted;
                }

                /* Standard Floyd-Steinberg weights: 7/16, 3/16, 5/16, 1/16 */
                cur_err[x + 2U]  = (int16_t)(cur_err[x + 2U]  + ((err * 7) / 16));
                next_err[x]      = (int16_t)(next_err[x]      + ((err * 3) / 16));
                next_err[x + 1U] = (int16_t)(next_err[x + 1U] + ((err * 5) / 16));
                next_err[x + 2U] = (int16_t)(next_err[x + 2U] + ((err * 1) / 16));
            }
            int16_t *tmp = cur_err;
            cur_err = next_err;
            next_err = tmp;
        }
    }

    free(scanline);
    free(cur_err);
    free(next_err);

    if (g_canceled) {
        free(plane);
        return NULL;
    }

    *out_line_bytes = line_bytes;
    return plane;
}

/* ============================================================
 * QPDL v2 Page Serialization
 * ============================================================ */

static bool emit_qpdl_page(const cups_page_header2_t *hdr,
                           const job_options_t *opts,
                           const uint8_t *plane,
                           uint32_t line_bytes,
                           uint16_t copies,
                           uint32_t page_num)
{
    uint32_t x_res = hdr->HWResolution[0] ? hdr->HWResolution[0] : 600U;
    uint32_t y_res = hdr->HWResolution[1] ? hdr->HWResolution[1] : 600U;
    uint32_t height = hdr->cupsHeight;

    float width_pts = hdr->cupsPageSize[0] > 0.0f ? hdr->cupsPageSize[0] : (float)hdr->PageSize[0];
    float height_pts = hdr->cupsPageSize[1] > 0.0f ? hdr->cupsPageSize[1] : (float)hdr->PageSize[1];
    if (width_pts <= 0.0f) {
        width_pts = (float)hdr->cupsWidth * 72.0f / (float)x_res;
    }
    if (height_pts <= 0.0f) {
        height_pts = (float)height * 72.0f / (float)y_res;
    }

    const char *size_name = hdr->cupsPageSizeName[0] != '\0'
                                ? hdr->cupsPageSizeName
                                : opts->page_size_name;
    uint8_t paper_type = map_paper_size_code(size_name, width_pts, height_pts);

    /* QPDL v2 page header dimensions are always expressed on a 300-DPI grid */
    uint16_t w300 = (uint16_t)ceil(300.0 * (double)width_pts / 72.0);
    uint16_t h300 = (uint16_t)ceil(300.0 * (double)height_pts / 72.0);

    uint8_t paper_source = opts->paper_source;
    if (hdr->MediaPosition > 0 && hdr->MediaPosition <= 7) {
        paper_source = (uint8_t)hdr->MediaPosition;
    }

    uint8_t page_hdr[17];
    page_hdr[0x00] = QPDL_SIG_BEGIN_PAGE;
    page_hdr[0x01] = (uint8_t)(y_res / 100U);
    page_hdr[0x02] = (uint8_t)((copies >> 8) & 0xFFU);
    page_hdr[0x03] = (uint8_t)(copies & 0xFFU);
    page_hdr[0x04] = paper_type;
    page_hdr[0x05] = (uint8_t)((w300 >> 8) & 0xFFU);
    page_hdr[0x06] = (uint8_t)(w300 & 0xFFU);
    page_hdr[0x07] = (uint8_t)((h300 >> 8) & 0xFFU);
    page_hdr[0x08] = (uint8_t)(h300 & 0xFFU);
    page_hdr[0x09] = paper_source;
    page_hdr[0x0A] = 0x00U; /* DocHeaderValues[0] */
    page_hdr[0x0B] = 0x01U; /* Simplex (QPDL v2) */
    page_hdr[0x0C] = 0x00U; /* Tumble = 0 */
    page_hdr[0x0D] = 0x00U; /* DocHeaderValues[1] */
    page_hdr[0x0E] = QPDL_VERSION;
    page_hdr[0x0F] = 0x01U; /* DocHeaderValues[2] = 1 color plane */
    page_hdr[0x10] = (uint8_t)(x_res / 100U);

    if (!write_all(STDOUT_FILENO, page_hdr, sizeof(page_hdr))) {
        return false;
    }

    /* ML-1630 requires FixedBandWidth: 4960 px (620 B) at 600 DPI, 9920 px (1240 B) at 1200 DPI */
    uint32_t band_height = (x_res == 300U && y_res == 300U)
                               ? ML1630_BAND_HEIGHT_300
                               : ML1630_BAND_HEIGHT_600;
    uint32_t band_width_bytes = (x_res * ML1630_FIXED_WIDTH_600) / 600U / 8U;
    if (band_width_bytes == 0) {
        band_width_bytes = ((hdr->cupsWidth + 31U) / 32U) * 4U;
    }
    uint16_t band_width_px = (uint16_t)(band_width_bytes * 8U);
    size_t band_size = (size_t)band_width_bytes * (size_t)band_height;

    uint8_t *band = malloc(band_size);
    if (!band) {
        fprintf(stderr, "ERROR: rastertosec: failed to allocate band buffer (%zu bytes)\n",
                band_size);
        return false;
    }

    /* Center-crop horizontally only if input exceeds fixed band width */
    uint32_t src_x_offset = 0;
    uint32_t copy_cols = line_bytes;
    if (line_bytes > band_width_bytes) {
        src_x_offset = (line_bytes - band_width_bytes) / 2U;
        copy_cols = band_width_bytes;
    }

    uint32_t bands_sent = 0;
    for (uint32_t y0 = 0, band_nr = 0; y0 < height; y0 += band_height, band_nr++) {
        if (g_canceled) {
            free(band);
            return false;
        }

        uint32_t local_h = height - y0;
        if (local_h > band_height) {
            local_h = band_height;
        }

        memset(band, 0, band_size);

        /* Column-major transpose required by Algorithm 0x11 */
        for (uint32_t y = 0; y < local_h; y++) {
            const uint8_t *src_row = plane + (size_t)(y0 + y) * line_bytes + src_x_offset;
            for (uint32_t x = 0; x < copy_cols; x++) {
                band[(size_t)x * band_height + y] = src_row[x];
            }
        }

        /* Skip completely blank bands */
        if (is_empty_band(band, band_size)) {
            continue;
        }

        /* Algorithm 0x11 operates on inverted polarity (0xFF = white, 0x00 = black) */
        for (size_t i = 0; i < band_size; i++) {
            band[i] = (uint8_t)~band[i];
        }

        uint8_t *comp = NULL;
        size_t comp_size = 0;
        if (!algo11_compress(band, band_size, &comp, &comp_size)) {
            free(band);
            return false;
        }

        /* Little-endian endianness sub-header (0x09ABCDEF) */
        uint8_t sub_hdr[4] = {
            (uint8_t)(QPDL_SUBHDR_MAGIC & 0xFFU),
            (uint8_t)((QPDL_SUBHDR_MAGIC >> 8) & 0xFFU),
            (uint8_t)((QPDL_SUBHDR_MAGIC >> 16) & 0xFFU),
            (uint8_t)((QPDL_SUBHDR_MAGIC >> 24) & 0xFFU)
        };

        /* 32-bit unsigned byte-sum checksum over sub-header + compressed payload */
        uint32_t checksum = (uint32_t)sub_hdr[0] + sub_hdr[1] + sub_hdr[2] + sub_hdr[3];
        for (size_t i = 0; i < comp_size; i++) {
            checksum += comp[i];
        }

        uint32_t data_size = (uint32_t)(4U + comp_size + 4U);
        uint8_t band_hdr[11] = {
            QPDL_SIG_BAND,
            (uint8_t)(band_nr & 0xFFU),
            (uint8_t)((band_width_px >> 8) & 0xFFU),
            (uint8_t)(band_width_px & 0xFFU),
            (uint8_t)((band_height >> 8) & 0xFFU),
            (uint8_t)(band_height & 0xFFU),
            QPDL_ALGO_0X11,
            (uint8_t)((data_size >> 24) & 0xFFU),
            (uint8_t)((data_size >> 16) & 0xFFU),
            (uint8_t)((data_size >> 8) & 0xFFU),
            (uint8_t)(data_size & 0xFFU)
        };

        uint8_t csum_be[4] = {
            (uint8_t)((checksum >> 24) & 0xFFU),
            (uint8_t)((checksum >> 16) & 0xFFU),
            (uint8_t)((checksum >> 8) & 0xFFU),
            (uint8_t)(checksum & 0xFFU)
        };

        bool ok = write_all(STDOUT_FILENO, band_hdr, sizeof(band_hdr)) &&
                  write_all(STDOUT_FILENO, sub_hdr, sizeof(sub_hdr)) &&
                  write_all(STDOUT_FILENO, comp, comp_size) &&
                  write_all(STDOUT_FILENO, csum_be, sizeof(csum_be));
        free(comp);

        if (!ok) {
            free(band);
            return false;
        }
        bands_sent++;
    }

    free(band);

    /* QPDL v2 End-Page footer (3 bytes) */
    uint8_t page_ftr[3] = {
        QPDL_SIG_END_PAGE,
        (uint8_t)((copies >> 8) & 0xFFU),
        (uint8_t)(copies & 0xFFU)
    };
    if (!write_all(STDOUT_FILENO, page_ftr, sizeof(page_ftr))) {
        return false;
    }

    fprintf(stderr, "PAGE: %u %u\n", page_num, copies);
    fprintf(stderr, "DEBUG: rastertosec: page %u (%ux%u @ %ux%u DPI, paper=%u, %u non-empty bands)\n",
            page_num, hdr->cupsWidth, height, x_res, y_res, paper_type, bands_sent);
    return true;
}

int main(int argc, char *argv[])
{
    setbuf(stderr, NULL);
    signal(SIGPIPE, SIG_IGN);
    signal(SIGTERM, handle_sigterm);

    if (argc != 6 && argc != 7) {
        fprintf(stderr, "Usage: %s job-id user title copies options [file]\n", argv[0]);
        return 1;
    }

    const char *user = argv[2];
    const char *title = argv[3];
    long copies_arg = strtol(argv[4], NULL, 10);
    if (copies_arg < 1) {
        copies_arg = 1;
    } else if (copies_arg > 999) {
        copies_arg = 999;
    }

    job_options_t opts;
    parse_job_options(argv[5], &opts);

    int fd = STDIN_FILENO;
    if (argc == 7) {
        fd = open(argv[6], O_RDONLY);
        if (fd < 0) {
            fprintf(stderr, "ERROR: rastertosec: cannot open %s: %s\n", argv[6], strerror(errno));
            return 1;
        }
    }

    cups_raster_t *ras = cupsRasterOpen(fd, CUPS_RASTER_READ);
    if (!ras) {
        fprintf(stderr, "ERROR: rastertosec: cupsRasterOpen failed\n");
        if (fd != STDIN_FILENO) {
            close(fd);
        }
        return 1;
    }

    cups_page_header2_t hdr;
    uint32_t pages = 0;
    bool ok = true;

    while (!g_canceled && cupsRasterReadHeader2(ras, &hdr)) {
        pages++;
        if (pages == 1) {
            if (!send_pjl_header(user, title, &opts, &hdr)) {
                ok = false;
                break;
            }
        }

        uint32_t line_bytes = 0;
        uint8_t *plane = read_page_as_1bit_k(ras, &hdr, &line_bytes);
        if (!plane) {
            ok = false;
            break;
        }

        uint16_t page_copies = (hdr.NumCopies >= 1 && hdr.NumCopies <= 999)
                                   ? (uint16_t)hdr.NumCopies
                                   : (uint16_t)copies_arg;

        if (!emit_qpdl_page(&hdr, &opts, plane, line_bytes, page_copies, pages)) {
            free(plane);
            ok = false;
            break;
        }
        free(plane);
    }

    cupsRasterClose(ras);
    if (fd != STDIN_FILENO) {
        close(fd);
    }

    if (pages == 0) {
        fprintf(stderr, "ERROR: rastertosec: no pages found in CUPS raster stream\n");
        return 1;
    }

    if (ok && !send_pjl_footer()) {
        ok = false;
    }

    return ok ? 0 : 1;
}
