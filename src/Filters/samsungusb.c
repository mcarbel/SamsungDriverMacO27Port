/*
 * samsungusb — Samsung ML-1630 USB transport for macOS 27 (ARM64e)
 *
 * Reads SEC frames from stdin, transmits to Samsung ML-1630 over USB.
 * Uses IOUSBHostDevice discovery + IOServiceOpen + POSIX write().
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

#define SAMSUNG_VENDOR_ID  0x04E8

#define kMaxSerialLen   256

static io_service_t g_target = MACH_PORT_NULL;
static io_connect_t g_conn = MACH_PORT_NULL;
static int g_debug = 0;
static uint32_t g_frames_sent = 0;
static char g_target_serial[kMaxSerialLen] = "";

static int find_device(void);
static int open_device(io_service_t service);
static int send_frame(const uint8_t *data, uint32_t len);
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
    IOReturn ret = IOServiceOpen(service, mach_task_self(), 0, &g_conn);
    if (ret != KERN_SUCCESS) {
        fprintf(stderr, "samsungusb: IOServiceOpen failed\n");
        return -1;
    }
    return 0;
}

static int send_frame(const uint8_t *data, uint32_t len)
{
    /* macOS 27: USB writes via IOConnectCallMethod (IOServiceWrite replaced) */
    const uint64_t scalars[2] = { 1, 2 };  /* pipe=1 (bulk out), transfer=2 (bulk) */
    uint64_t output[2] = {0};
    UInt32 outputCount = 2;
    UInt8 outputBuf[256] = {0};
    size_t outputBufSize = sizeof(outputBuf);

    IOReturn ret = IOConnectCallMethod(g_conn, 4 /* WritePipe */,
        scalars, 2, data, len,
        output, &outputCount, outputBuf, &outputBufSize);

    if (ret != kIOReturnSuccess) {
        fprintf(stderr, "samsungusb: write error: 0x%08X\n", (unsigned)ret);
        return -1;
    }
    return 0;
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
    tmp_iter = IOServiceGetMatchingServices(kIOMainPortDefault,
        IOServiceMatching("IOUSBHostDevice"), &tmp_iter);
    if (tmp_iter != MACH_PORT_NULL) IOObjectRelease(tmp_iter);
    if (g_target != MACH_PORT_NULL) { IOObjectRelease(g_target); g_target = MACH_PORT_NULL; }
    close_device();
}

static void sig_handler(int sig)
{
    (void)sig;
    fprintf(stderr, "\nsamsungusb: shutting down (sent %u frames)\n", g_frames_sent);
    close_device();
    cleanup();
    exit(0);
}
