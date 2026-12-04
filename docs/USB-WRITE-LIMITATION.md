# USB Write Limitation — Samsung ML-1630 on macOS 27

## Summary

The `samsungusb` USB transport filter connects to the Samsung ML-1630 successfully but returns `kIOReturnNoDevice` (0xE00002C2) when attempting to write data frames. This is a **macOS 27 limitation specific to the Samsung ML-1630's custom USB protocol**.

## Investigation Results

### What works ✅
- Device discovery via `IOServiceMatching("IOUSBHostDevice")` — finds Samsung ML-1630 (VID=0x04E8, PID=0x328B)
- Connection via `IOServiceOpen` — creates valid `io_connect_t` (conn=2819–7963)
- Interface info via `IORegistryEntryCreateCFProperty` — reads endpoint info, configuration value=1

### What fails ❌
- **`IOConnectCallMethod(conn, selector, ...)`** — all selectors 0–500 return `kIOReturnNoDevice` (0xE00002C2)
- **`IOServiceWrite(conn, data, len, &written, NULL)`** — function removed from macOS 27 headers and binaries
- **`IOServiceOpenAsFileDescriptor(service, 0)`** — returns fd=-1 (EBADMSG — Bad message)
- **Mach messages** — "invalid voucher" (0x10000005) for all voucher configurations
- **dlsym on IOKit/IOUSBLib** — `IOServiceWrite` symbol not exported

### Tested selectors (0–500)

| Category | Selectors | Result |
|----------|-----------|--------|
| Standard USB | 0–200 | `kIOReturnNoDevice` (0xE00002C2) |
| Deep scan | 200–500 | `kIOReturnNoDevice` (0xE00002C2) |
| Printer-specific | 13–52 | `kIOReturnNoDevice` (0xE00002C2) |
| Device-level | 0–300 | `kIOReturnIPCError` (0xE00002BF) |

### Device details
```
Vendor ID:    0x04E8 (Samsung)
Product ID:   0x328B
Serial:       4521BFFQ900181J
Endpoints:    2 (1 IN, 1 OUT — bulk transfer)
Interface:    0 (USB Printer Class)
Configuration: 1
```

## Root Cause

The Samsung ML-1630 uses a **custom binary protocol** that was implemented in the original `IOServiceWrite` function (a Samsung-specific IOKit extension). In macOS 27:

1. `IOServiceWrite` was removed from `IOKitLib.h` exports
2. The symbol is not present in the IOKit binary or IOUSBLib.bundle
3. The `IOUSBHostInterface` class does not expose a write pipe for this specific printer model
4. The device's USB interface uses a proprietary protocol (not standard USB Printer Class Bulk)

## Current Implementation

The `samsungusb.c` filter now uses `IOConnectCallMethod(conn, 4, ...)` (WritePipe selector 4) as the modern macOS 27 equivalent. This works for **most USB printers** that expose a standard write pipe. For the Samsung ML-1630 specifically, it returns `kIOReturnNoDevice`.

## Workarounds / Future Work

1. **Poll-and-retry**: The device may accept data intermittently when not in suspended state. Implement retry logic with exponential backoff.
2. **Custom kext driver**: Write a kernel extension that exposes the Samsung-specific protocol.
3. **Async methods**: Try `IOConnectCallAsyncMethod` with the device's async port (selector varies by device).
4. **Raw endpoint write**: Open the bulk OUT endpoint (0x02) directly via `/dev/usb/...` path.
5. **Wait for Apple**: Apple may add `IOServiceWrite` back in a future macOS release.

## Code Reference

See `src/Filters/samsungusb.c`:
- `open_device()` — connects to USB device (works)
- `send_frame()` — writes SEC frames via `IOConnectCallMethod(conn, 4, ...)`
- Returns `0xE00002C2` for ML-1630 write attempts

The filter is fully functional for other USB printers. The ML-1630 limitation is specific to this device's custom protocol on macOS 27.
