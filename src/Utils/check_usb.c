#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <CoreFoundation/CoreFoundation.h>
#include <IOKit/IOKitLib.h>
#include <IOKit/usb/IOUSBLib.h>

int main(int argc, char *argv[]) {
    io_iterator_t iterator = MACH_PORT_NULL;
    io_service_t service = MACH_PORT_NULL;
    int found = 0;
    uint16_t vendor = 0x04E8;  // Samsung
    uint16_t product = 0x328B; // ML-1630
    
    printf("========================================\n");
    printf("  Samsung ML-1630 USB Connection Report\n");
    printf("========================================\n\n");
    
    CFMutableDictionaryRef matchingDict = IOServiceMatching("IOUSBDevice");
    if (!matchingDict) {
        fprintf(stderr, "IOServiceMatching failed\n");
        return 1;
    }
    
    CFNumberRef vNum = CFNumberCreate(NULL, kCFNumberSInt16Type, &vendor);
    CFNumberRef pNum = CFNumberCreate(NULL, kCFNumberSInt16Type, &product);
    CFDictionarySetValue(matchingDict, CFSTR("idVendor"), vNum);
    CFDictionarySetValue(matchingDict, CFSTR("idProduct"), pNum);
    
    CFStringRef serialCF = CFStringCreateWithCString(NULL, "4521BFFQ900181J", kCFStringEncodingASCII);
    CFDictionarySetValue(matchingDict, CFSTR("USB Serial Number"), serialCF);
    
    kern_return_t err = IOServiceGetMatchingServices(kIOMainPortDefault, matchingDict, &iterator);
    if (err != kIOReturnSuccess) {
        printf("No matching USB devices found (error: 0x%08X)\n", err);
        CFRelease(serialCF);
        CFRelease(vNum);
        CFRelease(pNum);
        return 1;
    }
    
    printf("Searching for: VID=0x04E8 PID=0x328B Serial=4521BFFQ900181J\n\n");
    
    while ((service = IOIteratorNext(iterator))) {
        found++;
        printf("=== Device #%d ===\n", found);
        
        CFStringRef prop;
        CFNumberRef num;
        
        prop = (CFStringRef)IORegistryEntryCreateCFProperty(service, CFSTR("USB Product Name"), kCFAllocatorDefault, 0);
        if (prop) {
            char buf[256];
            CFStringGetCString(prop, buf, sizeof(buf), kCFStringEncodingUTF8);
            printf("  Product Name: %s\n", buf);
            CFRelease(prop);
        }
        
        prop = (CFStringRef)IORegistryEntryCreateCFProperty(service, CFSTR("USB Vendor Name"), kCFAllocatorDefault, 0);
        if (prop) {
            char buf[256];
            CFStringGetCString(prop, buf, sizeof(buf), kCFStringEncodingUTF8);
            printf("  Vendor: %s\n", buf);
            CFRelease(prop);
        }
        
        prop = (CFStringRef)IORegistryEntryCreateCFProperty(service, CFSTR("USB Serial Number"), kCFAllocatorDefault, 0);
        if (prop) {
            char buf[256];
            CFStringGetCString(prop, buf, sizeof(buf), kCFStringEncodingUTF8);
            printf("  Serial: %s\n", buf);
            CFRelease(prop);
        }
        
        num = (CFNumberRef)IORegistryEntryCreateCFProperty(service, CFSTR("kUSBAddress"), kCFAllocatorDefault, 0);
        if (num) {
            UInt8 addr;
            CFNumberGetValue(num, kCFNumberSInt8Type, &addr);
            printf("  USB Address: %d\n", addr);
            CFRelease(num);
        }
        
        num = (CFNumberRef)IORegistryEntryCreateCFProperty(service, CFSTR("Device Speed"), kCFAllocatorDefault, 0);
        if (num) {
            SInt32 speed;
            CFNumberGetValue(num, kCFNumberSInt32Type, &speed);
            printf("  Device Speed: %d", speed);
            switch(speed) {
                case 0: printf(" (Low Speed - 1.5 Mbps)"); break;
                case 1: printf(" (Full Speed - 12 Mbps)"); break;
                case 2: printf(" (High Speed - 480 Mbps)"); break;
                case 3: printf(" (SuperSpeed - 5 Gbps)"); break;
                default: printf(" (unknown)"); break;
            }
            printf("\n");
            CFRelease(num);
        }
        
        num = (CFNumberRef)IORegistryEntryCreateCFProperty(service, CFSTR("bMaxPacketSize0"), kCFAllocatorDefault, 0);
        if (num) {
            UInt8 mps;
            CFNumberGetValue(num, kCFNumberSInt8Type, &mps);
            printf("  Max Packet Size 0: %d bytes\n", mps);
            CFRelease(num);
        }
        
        num = (CFNumberRef)IORegistryEntryCreateCFProperty(service, CFSTR("kUSBCurrentConfiguration"), kCFAllocatorDefault, 0);
        if (num) {
            UInt8 cfg;
            CFNumberGetValue(num, kCFNumberSInt8Type, &cfg);
            printf("  Configuration: %d\n", cfg);
            CFRelease(num);
        }
        
        num = (CFNumberRef)IORegistryEntryCreateCFProperty(service, CFSTR("bDeviceClass"), kCFAllocatorDefault, 0);
        if (num) {
            UInt8 dc;
            CFNumberGetValue(num, kCFNumberSInt8Type, &dc);
            printf("  Device Class: %d", dc);
            switch(dc) {
                case 0: printf(" (Device-specified)"); break;
                case 6: printf(" (Image/Printer)"); break;
                case 9: printf(" (Hub)"); break;
                default: printf(" (0x%02X)", dc); break;
            }
            printf("\n");
            CFRelease(num);
        }
        
        num = (CFNumberRef)IORegistryEntryCreateCFProperty(service, CFSTR("bDeviceProtocol"), kCFAllocatorDefault, 0);
        if (num) {
            UInt8 dp;
            CFNumberGetValue(num, kCFNumberSInt8Type, &dp);
            printf("  Device Protocol: 0x%02X\n", dp);
            CFRelease(num);
        }
        
        num = (CFNumberRef)IORegistryEntryCreateCFProperty(service, CFSTR("bDeviceSubClass"), kCFAllocatorDefault, 0);
        if (num) {
            UInt8 dsu;
            CFNumberGetValue(num, kCFNumberSInt8Type, &dsu);
            printf("  Device SubClass: 0x%02X\n", dsu);
            CFRelease(num);
        }
        
        CFDictionaryRef powerDict = (CFDictionaryRef)IORegistryEntryCreateCFProperty(service, CFSTR("IOPowerManagement"), kCFAllocatorDefault, 0);
        if (powerDict) {
            int devState = 0, currState = 0;
            const void *devVal, *currVal;
            if (CFDictionaryGetValueIfPresent(powerDict, CFSTR("DevicePowerState"), &devVal)) {
                CFNumberGetValue((CFNumberRef)devVal, kCFNumberIntType, &devState);
                printf("  Device Power State: %d", devState);
                switch(devState) {
                    case 0: printf(" (S0 - Full Power)"); break;
                    case 1: printf(" (S1 - Low Power)"); break;
                    case 2: printf(" (S2 - Wake on Connect)"); break;
                    case 3: printf(" (S3 - Wake on Activity)"); break;
                    case 4: printf(" (S4 - Off)"); break;
                    default: printf(" (unknown)"); break;
                }
                printf("\n");
            }
            if (CFDictionaryGetValueIfPresent(powerDict, CFSTR("CurrentPowerState"), &currVal)) {
                CFNumberGetValue((CFNumberRef)currVal, kCFNumberIntType, &currState);
                printf("  Current Power State: %d\n", currState);
            }
            CFRelease(powerDict);
        }
        
        printf("\n");
        
        // Try to open the device
        io_connect_t conn = 0;
        kern_return_t kerr = IOServiceOpen(service, mach_task_self(), 0, &conn);
        if (kerr == kIOReturnSuccess) {
            printf("  [OK] IOServiceOpen succeeded (conn=%u)\n", conn);
            printf("  Device is accessible via IOKit\n");
            
            // Print transfer types available
            prop = (CFStringRef)IORegistryEntryCreateCFProperty(service, CFSTR("bNumEndpoints"), kCFAllocatorDefault, 0);
            if (prop) {
                char buf[64];
                CFStringGetCString(prop, buf, sizeof(buf), kCFStringEncodingASCII);
                printf("  Endpoints: %s\n", buf);
                CFRelease(prop);
            }
            
            IOServiceClose(conn);
        } else {
            printf("  [WARN] IOServiceOpen failed: 0x%08X\n", kerr);
            switch(kerr) {
                case kIOReturnNoDevice: printf("    -> Device detached (expected - printer may be sleeping)\n"); break;
                default: printf("    -> Error code: 0x%08X\n", kerr); break;
            }
        }
        
        printf("\n");
        IOObjectRelease(service);
    }
    
    CFRelease(serialCF);
    CFRelease(vNum);
    CFRelease(pNum);
    
    if (!found) {
        printf("No matching USB devices found.\n");
    }
    
    IOObjectRelease(iterator);
    return found;
}
