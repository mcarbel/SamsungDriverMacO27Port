/*
 * check_usb — Samsung ML-1630 USB Connection Diagnostic Utility (macOS ARM64)
 *
 * Inspects connected Samsung ML-1630 USB printers via IOKit (IOUSBHostDevice)
 * and prints device metadata and CUPS setup guidance.
 *
 * Usage: check_usb [--serial SERIAL]
 */

#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <CoreFoundation/CoreFoundation.h>
#include <IOKit/IOKitLib.h>

#define SAMSUNG_VENDOR_ID  0x04E8U
#define ML1630_PRODUCT_ID  0x328BU

static bool read_cf_string_prop(io_service_t service, CFStringRef key,
                                char *buf, size_t buf_size)
{
    CFTypeRef ref = IORegistryEntryCreateCFProperty(service, key, kCFAllocatorDefault, 0);
    if (!ref) {
        return false;
    }
    bool ok = false;
    if (CFGetTypeID(ref) == CFStringGetTypeID()) {
        ok = CFStringGetCString((CFStringRef)ref, buf, (CFIndex)buf_size,
                                kCFStringEncodingUTF8);
    }
    CFRelease(ref);
    return ok;
}

static bool read_cf_int_prop(io_service_t service, CFStringRef key, int32_t *out)
{
    CFTypeRef ref = IORegistryEntryCreateCFProperty(service, key, kCFAllocatorDefault, 0);
    if (!ref) {
        return false;
    }
    bool ok = false;
    if (CFGetTypeID(ref) == CFNumberGetTypeID()) {
        ok = CFNumberGetValue((CFNumberRef)ref, kCFNumberSInt32Type, out);
    }
    CFRelease(ref);
    return ok;
}

int main(int argc, char *argv[])
{
    const char *filter_serial = NULL;

    for (int i = 1; i < argc; i++) {
        if (strcmp(argv[i], "--serial") == 0 && i + 1 < argc) {
            filter_serial = argv[++i];
        } else if (strcmp(argv[i], "--help") == 0 || strcmp(argv[i], "-h") == 0) {
            printf("Usage: %s [--serial SERIAL]\n", argv[0]);
            return 0;
        } else {
            fprintf(stderr, "Unknown option: %s\n", argv[i]);
            return 1;
        }
    }

    printf("========================================\n");
    printf("  Samsung ML-1630 USB Connection Report\n");
    printf("========================================\n\n");

    CFMutableDictionaryRef matching = IOServiceMatching("IOUSBHostDevice");
    if (!matching) {
        fprintf(stderr, "ERROR: IOServiceMatching(\"IOUSBHostDevice\") failed\n");
        return 1;
    }

    io_iterator_t iter = MACH_PORT_NULL;
    kern_return_t kr = IOServiceGetMatchingServices(kIOMainPortDefault, matching, &iter);
    if (kr != KERN_SUCCESS) {
        fprintf(stderr, "ERROR: IOServiceGetMatchingServices failed (0x%08X)\n", (unsigned)kr);
        return 1;
    }

    int found = 0;
    io_service_t service;

    while ((service = IOIteratorNext(iter)) != MACH_PORT_NULL) {
        int32_t vid = 0, pid = 0;
        if (!read_cf_int_prop(service, CFSTR("idVendor"), &vid) ||
            (uint16_t)vid != SAMSUNG_VENDOR_ID) {
            IOObjectRelease(service);
            continue;
        }

        read_cf_int_prop(service, CFSTR("idProduct"), &pid);
        if ((uint16_t)pid != ML1630_PRODUCT_ID) {
            IOObjectRelease(service);
            continue;
        }

        char serial[256] = "(unknown)";
        read_cf_string_prop(service, CFSTR("USB Serial Number"), serial, sizeof(serial));

        /* Strip trailing '.' when comparing against --serial */
        char serial_clean[256];
        snprintf(serial_clean, sizeof(serial_clean), "%s", serial);
        size_t slen = strlen(serial_clean);
        if (slen > 0 && serial_clean[slen - 1] == '.') {
            serial_clean[slen - 1] = '\0';
        }

        if (filter_serial && strcmp(serial_clean, filter_serial) != 0 &&
            strcmp(serial, filter_serial) != 0) {
            IOObjectRelease(service);
            continue;
        }

        found++;
        printf("=== Device #%d ===\n", found);

        char prod[256] = "(unknown)";
        char vendor[256] = "(unknown)";
        read_cf_string_prop(service, CFSTR("USB Product Name"), prod, sizeof(prod));
        read_cf_string_prop(service, CFSTR("USB Vendor Name"), vendor, sizeof(vendor));

        printf("  Product Name:  %s\n", prod);
        printf("  Vendor:        %s (0x%04X)\n", vendor, (unsigned)(uint16_t)vid);
        printf("  Product ID:    0x%04X\n", (unsigned)(uint16_t)pid);
        printf("  Serial Number: %s\n", serial);

        int32_t val = 0;
        if (read_cf_int_prop(service, CFSTR("kUSBAddress"), &val) ||
            read_cf_int_prop(service, CFSTR("USB Address"), &val)) {
            printf("  USB Address:   %d\n", val);
        }
        if (read_cf_int_prop(service, CFSTR("USBSpeed"), &val)) {
            const char *spd = "unknown";
            switch (val) {
                case 1: spd = "Low Speed (1.5 Mbps)"; break;
                case 2: spd = "Full Speed (12 Mbps)"; break;
                case 3: spd = "High Speed (480 Mbps)"; break;
                case 4: spd = "SuperSpeed (5 Gbps)"; break;
                case 5: spd = "SuperSpeed+ (10 Gbps)"; break;
                default: break;
            }
            printf("  Device Speed:  %d (%s)\n", val, spd);
        } else if (read_cf_int_prop(service, CFSTR("Device Speed"), &val)) {
            const char *spd = "unknown";
            switch (val) {
                case 0: spd = "Low Speed (1.5 Mbps)"; break;
                case 1: spd = "Full Speed (12 Mbps)"; break;
                case 2: spd = "High Speed (480 Mbps)"; break;
                case 3: spd = "SuperSpeed (5 Gbps)"; break;
                default: break;
            }
            printf("  Device Speed:  %d (%s)\n", val, spd);
        }
        if (read_cf_int_prop(service, CFSTR("kUSBCurrentConfiguration"), &val)) {
            printf("  Configuration: %d\n", val);
        }

        CFTypeRef pm = IORegistryEntryCreateCFProperty(service, CFSTR("IOPowerManagement"),
                                                       kCFAllocatorDefault, 0);
        if (pm && CFGetTypeID(pm) == CFDictionaryGetTypeID()) {
            const void *curr_val = NULL;
            if (CFDictionaryGetValueIfPresent((CFDictionaryRef)pm,
                                              CFSTR("CurrentPowerState"), &curr_val) &&
                CFGetTypeID(curr_val) == CFNumberGetTypeID()) {
                int32_t ps = 0;
                CFNumberGetValue((CFNumberRef)curr_val, kCFNumberSInt32Type, &ps);
                printf("  Power State:   %d\n", ps);
            }
        }
        if (pm) {
            CFRelease(pm);
        }

        printf("\n  CUPS USB Backend:\n");
        printf("    Run `lpinfo -v | grep -i samsung` to get the exact usb:// URI.\n");
        printf("    CUPS communicates directly over standard USB Printer Class (Class 7).\n\n");

        IOObjectRelease(service);
    }

    IOObjectRelease(iter);

    if (found == 0) {
        printf("No Samsung ML-1630 (VID=0x%04X, PID=0x%04X) detected.\n",
               SAMSUNG_VENDOR_ID, ML1630_PRODUCT_ID);
        if (filter_serial) {
            printf("  (filtered by serial: %s)\n", filter_serial);
        }
        return 1;
    }

    return 0;
}
