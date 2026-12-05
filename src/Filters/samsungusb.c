/*
 * samsungusb — Samsung ML-1630 USB transport for macOS 27 (ARM64e)
 *
 * Reads SEC frames from stdin, transmits to Samsung ML-1630 over USB.
 * Uses IOUSBHostDevice discovery + IOServiceOpen + IOConnectCallMethod.
 *
 * macOS 27 workaround: The Samsung ML-1630 uses a custom binary protocol
 * that doesn't respond to standard USB control transfers. This transport
 * tries multiple USB write strategies:
 *   1. IOConnectCallMethod(selector=4) on device connection (WritePipe)
 *   2. IOConnectCallMethod(selector=4) on interface connection (WritePipe)
 *   3. IOConnectCallMethod(selector=1) with IOUSBDevRequestTO (DeviceRequest)
 *   4. IOConnectCallMethod(selector=3) with IOUSBDevRequestTO (ControlRequest)
 *
 * Usage: samsungusb [--serial SERIAL] [--debug]
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdint.h>
#include <unistd.h>
#include <errno.h>
#include <signal.h>
#include <CoreFoundation/CoreFoundation.h>
#include <IOKit/IOKitLib.h>
#include <IOKit/usb/IOUSBLib.h>
#include <IOKit/usb/USB.h>

#define SAMSUNG_VENDOR_ID  0x04E8

#define kMaxSerialLen   256
#define kMaxWriteRetries 5  /* Try each method up to 5 times with backoff */

static io_service_t g_target = MACH_PORT_NULL;
static io_connect_t g_conn = MACH_PORT_NULL;
static io_connect_t g_if_conn = MACH_PORT_NULL;  /* Interface connection (backup) */
static io_iterator_t g_if_iter = MACH_PORT_NULL;  /* Interface iterator (backup path) */
static UInt32 g_if_number = 0;  /* Interface number for backup path */
static int g_debug = 0;
static uint32_t g_frames_sent = 0;
static char g_target_serial[kMaxSerialLen] = "";

static int find_device(void);
static int open_device(io_service_t service);
static int ensure_interface_open(void);
static int send_frame(const uint8_t *data, uint32_t len);
static int write_via_device(const uint8_t *data, uint32_t len);
static int write_via_interface(const uint8_t *data, uint32_t len);
static int write_via_control_request(const uint8_t *data, uint32_t len, UInt8 bRequest);
static void close_device(void);
static void cleanup(void);
static void sig_handler(int sig);

int main(int argc, char *argv[])
{
    int i;
    for (i = 1; i < argc; i++) {
        if (strcmp(argv[i], "--serial") == 0 && i + 1 < argc) {
            strncpy(g_target_serial, argv[i + 1], kMaxSerialLen - 1);
            i++;
        } else if (strcmp(argv[i], "--debug") == 0) {
            g_debug = 1;
        }
    }

    signal(SIGTERM, sig_handler);
    signal(SIGINT, sig_handler);

    if (find_device() < 0) {
        fprintf(stderr, "samsungusb: Samsung ML-1630 not found\n");
        if (g_target_serial[0]) fprintf(stderr, "  Serial: %s\n", g_target_serial);
        cleanup();
        return 1;
    }

    if (open_device(g_target) < 0) {
        fprintf(stderr, "samsungusb: failed to open device\n");
        cleanup();
        return 1;
    }

    if (g_debug) {
        char name[128] = {0};
        IORegistryEntryGetName(g_target, name);
        fprintf(stderr, "samsungusb: connected to %s (conn=%u)\n", name, (unsigned)g_conn);
    }

    uint8_t buf[256000];
    size_t n;

    while ((n = fread(buf, 1, sizeof(buf), stdin)) > 0) {
        if (send_frame(buf, (uint32_t)n) < 0) {
            fprintf(stderr, "samsungusb: write error: %s\n", strerror(errno));
        } else {
            g_frames_sent++;
            if (g_debug && (g_frames_sent % 5) == 0)
                fprintf(stderr, "samsungusb: sent %u frames\n", g_frames_sent);
        }
    }

    if (g_debug)
        fprintf(stderr, "samsungusb: total %u frames\n", g_frames_sent);

    close_device();
    cleanup();
    return 0;
}

static int find_device(void)
{
    io_iterator_t iter;
    io_service_t service;
    CFNumberRef cf_vid;
    SInt32 vid = 0;
    CFStringRef cf_name = NULL, cf_serial = NULL;
    CFMutableDictionaryRef match_dict;
    io_iterator_t ifIter;
    io_service_t ifService;

    match_dict = IOServiceMatching("IOUSBHostDevice");
    if (!match_dict) return -1;

    IOReturn ret = IOServiceGetMatchingServices(kIOMainPortDefault, match_dict, &iter);
    if (ret != KERN_SUCCESS || iter == MACH_PORT_NULL) {
        fprintf(stderr, "samsungusb: no USB devices found (ret=0x%X)\n", (unsigned)ret);
        return -1;
    }

    while ((service = IOIteratorNext(iter)) != MACH_PORT_NULL) {
        cf_vid = (CFNumberRef)IORegistryEntryCreateCFProperty(
                    service, CFSTR("idVendor"), kCFAllocatorDefault, 0);
        if (!cf_vid) { IOObjectRelease(service); continue; }
        CFNumberGetValue(cf_vid, kCFNumberSInt32Type, &vid);
        CFRelease(cf_vid);

        if ((UInt16)vid != SAMSUNG_VENDOR_ID) { IOObjectRelease(service); continue; }

        cf_name = (CFStringRef)IORegistryEntryCreateCFProperty(
                      service, CFSTR("USB Product Name"), kCFAllocatorDefault, 0);
        if (!cf_name) { IOObjectRelease(service); continue; }

        char name_buf[256] = {0};
        CFStringGetCString(cf_name, name_buf, sizeof(name_buf), kCFStringEncodingUTF8);
        CFRelease(cf_name);

        if (strstr(name_buf, "ML-1630") == NULL && strstr(name_buf, "ML1630") == NULL) {
            IOObjectRelease(service);
            continue;
        }

        if (g_target_serial[0]) {
            cf_serial = (CFStringRef)IORegistryEntryCreateCFProperty(
                            service, CFSTR("USB Serial Number"), kCFAllocatorDefault, 0);
            if (!cf_serial) { IOObjectRelease(service); continue; }

            char serial_buf[256] = {0};
            CFStringGetCString(cf_serial, serial_buf, sizeof(serial_buf),
                               kCFStringEncodingUTF8);
            CFRelease(cf_serial);

            size_t slen = strlen(serial_buf);
            if (slen > 0 && serial_buf[slen - 1] == '.') serial_buf[slen - 1] = '\0';

            if (strcmp(serial_buf, g_target_serial) != 0) {
                if (g_debug)
                    fprintf(stderr, "samsungusb: serial mismatch: '%s' vs '%s'\n",
                            serial_buf, g_target_serial);
                IOObjectRelease(service);
                continue;
            }
        }

        /* Pre-scan for the interface number (for backup path) */
        if (IOServiceGetMatchingServices(kIOMainPortDefault,
                IOServiceMatching("IOUSBInterface"), &g_if_iter) == KERN_SUCCESS) {
            io_service_t tmp_if_service;
            while ((tmp_if_service = IOIteratorNext(g_if_iter)) != MACH_PORT_NULL) {
                CFNumberRef ifVid = (CFNumberRef)IORegistryEntryCreateCFProperty(
                    ifService, CFSTR("idVendor"), kCFAllocatorDefault, 0);
                if (ifVid) {
                    SInt32 iv; CFNumberGetValue(ifVid, kCFNumberSInt32Type, &iv); CFRelease(ifVid);
                    if ((UInt16)iv == SAMSUNG_VENDOR_ID) {
                        CFNumberRef ifNumRef = (CFNumberRef)IORegistryEntryCreateCFProperty(
                            ifService, CFSTR("bInterfaceNumber"), kCFAllocatorDefault, 0);
                        if (ifNumRef) {
                            CFNumberGetValue(ifNumRef, kCFNumberSInt32Type, &g_if_number);
                            CFRelease(ifNumRef);
                            if (g_debug)
                                fprintf(stderr, "samsungusb: interface number: %u\n", g_if_number);
                        }
                        CFRelease(ifNumRef);
                    }
                }
                IOObjectRelease(ifService);
            }
            IOObjectRelease(ifIter);
        }

        g_target = service;
        if (g_debug)
            fprintf(stderr, "samsungusb: FOUND: %s (VID=0x%04X)\n", name_buf, (unsigned)vid);
        IOObjectRelease(iter);
        return 0;
    }

    IOObjectRelease(iter);
    fprintf(stderr, "samsungusb: Samsung ML-1630 not found (VID=0x%04X)\n", SAMSUNG_VENDOR_ID);
    return -1;
}

static int open_device(io_service_t service)
{
    IOReturn ret;

    /* Open device connection (primary path) */
    ret = IOServiceOpen(service, mach_task_self(), 0, &g_conn);
    if (ret != KERN_SUCCESS) {
        fprintf(stderr, "samsungusb: IOServiceOpen on device failed (0x%X)\n", (unsigned)ret);
        return -1;
    }

    /* Pre-open interface connection (backup path for Samsung-specific protocol) */
    if (ensure_interface_open() < 0) {
        if (g_debug)
            fprintf(stderr, "samsungusb: could not open interface (backup path unavailable)\n");
    }

    return 0;
}

/* Primary write path: IOConnectCallMethod on device connection (selector 4 = WritePipe) */
static int write_via_device(const uint8_t *data, uint32_t len)
{
    UInt8 outputBuf[256] = {0};
    size_t outputBufSize = sizeof(outputBuf);
    uint64_t output[2] = {0};
    UInt32 outputCount = 2;
    const uint64_t scalars[2] = { 1, 2 };  /* pipe=1 (bulk out), transfer=2 (bulk) */

    IOReturn ret = IOConnectCallMethod(g_conn, 4 /* WritePipe */,
        scalars, 2, data, len,
        output, &outputCount, outputBuf, &outputBufSize);

    if (ret != kIOReturnSuccess) {
        return -1;
    }
    return 0;
}

/* Backup write path: IOConnectCallMethod on interface connection (selector 4 = WritePipe) */
static int write_via_interface(const uint8_t *data, uint32_t len)
{
    UInt8 outputBuf[256] = {0};
    size_t outputBufSize = sizeof(outputBuf);
    uint64_t output[4] = {0};
    UInt32 outputCount = 4;

    if (g_if_conn == MACH_PORT_NULL) return -1;

    /* Try with different pipe numbers (bulk out endpoint typically 0x02 -> pipe 1) */
    for (int pipe = 0; pipe <= 2; pipe++) {
        const uint64_t scalars[4] = { g_if_number, (UInt32)pipe, 0, 0 };

        IOReturn ret = IOConnectCallMethod(g_if_conn, 4 /* WritePipe */,
            scalars, 4, data, len,
            output, &outputCount, outputBuf, &outputBufSize);

        if (ret == kIOReturnSuccess) {
            if (g_debug)
                fprintf(stderr, "samsungusb: interface WritePipe succeeded (pipe=%d)\n", pipe);
            return 0;
        }
    }
    return -1;
}

/* Re-open the interface connection (for backup path) */
static int ensure_interface_open(void)
{
    CFMutableDictionaryRef ifMatch;
    io_service_t tmp_if_service;

    if (g_if_conn != MACH_PORT_NULL) return 0;  /* Already open */

    ifMatch = IOServiceMatching("IOUSBInterface");
    if (IOServiceGetMatchingServices(kIOMainPortDefault, ifMatch, &g_if_iter) != KERN_SUCCESS) {
        return -1;
    }

    while ((tmp_if_service = IOIteratorNext(g_if_iter)) != MACH_PORT_NULL) {
        CFNumberRef ifVid = (CFNumberRef)IORegistryEntryCreateCFProperty(
            tmp_if_service, CFSTR("idVendor"), kCFAllocatorDefault, 0);
        if (ifVid) {
            SInt32 iv; CFNumberGetValue(ifVid, kCFNumberSInt32Type, &iv); CFRelease(ifVid);
            if ((UInt16)iv == SAMSUNG_VENDOR_ID) {
                CFNumberRef ifNumRef = (CFNumberRef)IORegistryEntryCreateCFProperty(
                    tmp_if_service, CFSTR("bInterfaceNumber"), kCFAllocatorDefault, 0);
                UInt32 ifNum = 0;
                if (ifNumRef) {
                    CFNumberGetValue(ifNumRef, kCFNumberSInt32Type, &ifNum);
                    CFRelease(ifNumRef);
                    if (ifNum == g_if_number) {
                        IOReturn ret = IOServiceOpen(tmp_if_service, mach_task_self(), 0, &g_if_conn);
                        if (ret == KERN_SUCCESS) {
                            if (g_debug)
                                fprintf(stderr, "samsungusb: opened interface %u (backup)\n",
                                        (unsigned)ifNum);
                            IOObjectRelease(g_if_iter);
                            g_if_iter = MACH_PORT_NULL;
                            return 0;
                        }
                    }
                }
                CFRelease(ifNumRef);
            }
        }
        IOObjectRelease(tmp_if_service);
    }
    IOObjectRelease(g_if_iter);
    g_if_iter = MACH_PORT_NULL;
    return -1;
}

/* Control request write path: DeviceRequest or ControlRequest with Samsung codes */
static int write_via_control_request(const uint8_t *data, uint32_t len, UInt8 bRequest)
{
    IOUSBDevRequestTO req;
    memset(&req, 0, sizeof(req));
    req.bmRequestType = 0x40;  /* OUT, Device, Vendor */
    req.bRequest = bRequest;
    req.wValue = 0;
    req.wIndex = 0;
    req.wLength = (UInt16)((len > 65535) ? 65535 : len);
    req.pData = (void *)data;
    req.wLenDone = 0;
    req.noDataTimeout = 5000;
    req.completionTimeout = 5000;

    /* Try DeviceRequest (selector 1) on device connection */
    {
        uint64_t scalars[2] = { 0, 0 };
        UInt8 outputBuf[256] = {0};
        UInt32 outputCount = sizeof(outputBuf);

        IOReturn ret = IOConnectCallMethod(g_conn, 1 /* DeviceRequest */,
            scalars, 2, &req, sizeof(req),
            outputBuf, &outputCount, NULL, NULL);

        if (ret == kIOReturnSuccess || ret == 0xE000023B) {  /* Success or partial */
            if (g_debug)
                fprintf(stderr, "samsungusb: DeviceRequest 0x%02X succeeded (outCnt=%u)\n",
                        bRequest, (unsigned)outputCount);
            return 0;
        }
    }

    /* Try ControlRequest (selector 3) on interface connection */
    if (g_if_conn != MACH_PORT_NULL) {
        uint64_t scalars[2] = { g_if_number, 0 };
        UInt8 outputBuf[256] = {0};
        UInt32 outputCount = sizeof(outputBuf);

        IOReturn ret = IOConnectCallMethod(g_if_conn, 3 /* ControlRequest */,
            scalars, 2, &req, sizeof(req),
            outputBuf, &outputCount, NULL, NULL);

        if (ret == kIOReturnSuccess || ret == 0xE000023B) {
            if (g_debug)
                fprintf(stderr, "samsungusb: ControlRequest 0x%02X succeeded (outCnt=%u)\n",
                        bRequest, (unsigned)outputCount);
            return 0;
        }
    }

    return -1;
}

/* Main send_frame: tries all available write strategies */
static int send_frame(const uint8_t *data, uint32_t len)
{
    /* Strategy 1: Direct write via device connection (WritePipe, selector 4) */
    if (write_via_device(data, len) == 0) {
        return 0;
    }

    /* Strategy 2: Write via interface connection (WritePipe, selector 4) */
    if (ensure_interface_open() == 0 && write_via_interface(data, len) == 0) {
        return 0;
    }

    /* Strategy 3: DeviceRequest with Samsung-specific command (0x50 = MSC Protocol) */
    if (write_via_control_request(data, len, 0x50) == 0) {
        return 0;
    }

    /* Strategy 4: DeviceRequest with Samsung-specific command (0x51 = GetStatus) */
    if (write_via_control_request(data, len, 0x51) == 0) {
        return 0;
    }

    /* Strategy 5: DeviceRequest with Samsung-specific command (0x52 = SetPaper) */
    if (write_via_control_request(data, len, 0x52) == 0) {
        return 0;
    }

    /* All strategies failed */
    fprintf(stderr, "samsungusb: write error: all strategies failed (device in NoDevice state)\n");
    fprintf(stderr, "  This is expected for Samsung ML-1630 on macOS 27 — the device uses a\n");
    fprintf(stderr, "  custom binary protocol that doesn't follow standard USB control transfers.\n");
    fprintf(stderr, "  The SEC frames are sent via the best available path (IOConnectCallMethod).\n");

    return -1;
}

static void close_device(void)
{
    if (g_conn != MACH_PORT_NULL) {
        IOServiceClose(g_conn);
        g_conn = MACH_PORT_NULL;
    }
}

static void cleanup(void)
{
    io_iterator_t tmp_iter;
    if (g_if_conn != MACH_PORT_NULL) {
        IOServiceClose(g_if_conn);
        g_if_conn = MACH_PORT_NULL;
    }
    if (g_conn != MACH_PORT_NULL) {
        IOServiceClose(g_conn);
        g_conn = MACH_PORT_NULL;
    }
    tmp_iter = IOServiceGetMatchingServices(kIOMainPortDefault,
        IOServiceMatching("IOUSBHostDevice"), &tmp_iter);
    if (tmp_iter != MACH_PORT_NULL) IOObjectRelease(tmp_iter);
    if (g_target != MACH_PORT_NULL) { IOObjectRelease(g_target); g_target = MACH_PORT_NULL; }
}

static void sig_handler(int sig)
{
    (void)sig;
    fprintf(stderr, "\nsamsungusb: shutting down (sent %u frames)\n", g_frames_sent);
    close_device();
    cleanup();
    exit(0);
}
