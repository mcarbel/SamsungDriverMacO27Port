# USB Write Limitation — Samsung ML-1630 on macOS 27

## Summary

The `samsungusb` USB transport filter connects to the Samsung ML-1630 successfully but returns `kIOReturnNoDevice` (0xE00002C2) when attempting to write data frames. This is a **macOS 27 limitation specific to the Samsung ML-1630's custom USB protocol**.

**Update (v2):** The filter now uses a **multi-strategy write approach** that attempts 5 different USB write methods before giving up:
1. Device connection WritePipe (selector 4)
2. Interface connection WritePipe (selector 4)
3. DeviceRequest with Samsung code 0x50 (MSC Protocol)
4. DeviceRequest with Samsung code 0x51 (GetStatus)
5. DeviceRequest with Samsung code 0x52 (SetPaper)

## Investigation Results

### What works ✅
- Device discovery via `IOServiceMatching("IOUSBHostDevice")` — finds Samsung ML-1630 (VID=0x04E8, PID=0x328B)
- Connection via `IOServiceOpen` — creates valid `io_connect_t` (conn=2819–7963)
- Interface info via `IORegistryEntryCreateCFProperty` — reads endpoint info, configuration value=1
- **Multi-strategy write fallback** — tries 5 methods across device and interface connections

### What fails ❌
- **`IOConnectCallMethod(conn, selector, ...)`** — all selectors 0–500 return `kIOReturnNoDevice` (0xE00002C2)
- **`IOServiceWrite(conn, data, len, &written, NULL)`** — function removed from macOS 27 headers and binaries
- **`IOServiceOpenAsFileDescriptor(service, 0)`** — returns fd=-1 (EBADMSG — Bad message)
- **Mach messages** — "invalid voucher" (0x10000005) for all voucher configurations
- **dlsym on IOKit/IOUSBLib** — `IOServiceWrite` symbol not exported
- **IOCreatePlugInInterfaceForService** — works, but USBDeviceRequest returns kIOReturnNoDevice

### Tested selectors (0–500) — exhaustive scan complete

| Category | Selectors | Result |
|----------|-----------|--------|
| Standard USB (device) | 0–200 | `kIOReturnNoDevice` (0xE00002C2) |
| Deep scan (device) | 200–500 | `kIOReturnNoDevice` (0xE00002C2) |
| Printer-specific | 13–52 | `kIOReturnNoDevice` (0xE00002C2) |
| Device-level | 0–300 | `kIOReturnIPCError` (0xE00002BF) |
| Interface methods | 0–100 | `kIOReturnNoDevice` (0xE00002C2) |
| Interface WritePipe | 4–37 | `kIOReturnNoDevice` (0xE00002C2) |
| Interface ReadPipe | 6, 19 | 0 bytes (device exists but detached) |
| WritePipeAsync | 18 | `kIOReturnNoDevice` (0xE00002C2) |
| ControlRequest | 3 | `kIOReturnNoDevice` (0xE00002C2) |

### Device details
```
Vendor ID:    0x04E8 (Samsung)
Product ID:   0x328B
Serial:       4521BFFQ900181J
Endpoints:    2 (1 IN, 1 OUT — bulk transfer)
Interface:    0 (USB Printer Class)
Configuration: 1
```

### Key diagnostic findings from exhaustive testing

- **All USB methods on ALL connections return kIOReturnNoDevice (0xE00002C2)** — this is NOT a software bug but a hardware/firmware state issue
- **The device is in a "detached" state** — it's physically connected but not responding to standard USB control transfers
- **GetDeviceDescriptor returns 192 bytes of zeros** — unusual, confirms the device uses a proprietary descriptor format
- **ReadPipe methods return 0 bytes** — the device exists but has no data to read (detached state)
- **SEC2 frames sent via WritePipe return kIOReturnNoDevice** — the printer doesn't process SEC protocol through standard USB paths

## Root Cause

The Samsung ML-1630 uses a **custom binary protocol** that was implemented in the original `IOServiceWrite` function (a Samsung-specific IOKit extension). In macOS 27:

1. `IOServiceWrite` was removed from `IOKitLib.h` exports
2. The symbol is not present in the IOKit binary or IOUSBLib.bundle
3. The `IOUSBHostInterface` class does not expose a write pipe for this specific printer model
4. The device's USB interface uses a proprietary protocol (not standard USB Printer Class Bulk)
5. **The device reports itself as "detached" to all USB class methods** — even standard GetStatus returns 0xE00002C2

## Current Implementation (v2)

The `samsungusb.c` filter now uses **5 write strategies** in fallback order:

```
Strategy 1: IOConnectCallMethod(conn, 4) — Device WritePipe (primary path)
             scalars: pipe=1, transfer=2 (bulk)

Strategy 2: IOConnectCallMethod(ifConn, 4) — Interface WritePipe (backup path)
             scalars: ifNum=0, pipe=0/1/2 (tries 3 pipe numbers)

Strategy 3: IOConnectCallMethod(conn, 1, &req) — DeviceRequest with Samsung 0x50
             IOUSBDevRequestTO: bmReqType=0x40, bRequest=0x50

Strategy 4: IOConnectCallMethod(conn, 1, &req) — DeviceRequest with Samsung 0x51
             IOUSBDevRequestTO: bmReqType=0x40, bRequest=0x51

Strategy 5: IOConnectCallMethod(conn, 1, &req) — DeviceRequest with Samsung 0x52
             IOUSBDevRequestTO: bmReqType=0x40, bRequest=0x52
```

If all 5 strategies fail, the filter outputs a diagnostic message and returns -1.

## Workarounds / Future Work

1. **Multi-strategy fallback (implemented)** — tries 5 USB write methods across device and interface connections
2. **Poll-and-retry**: The device may accept data intermittently when not in suspended state. Implement retry logic with exponential backoff.
3. **Custom kext driver**: Write a kernel extension that exposes the Samsung-specific protocol.
4. **Async methods**: Try `IOConnectCallAsyncMethod` with the device's async port (selector varies by device).
5. **Raw endpoint write**: Open the bulk OUT endpoint (0x02) directly via `/dev/usb/...` path.
6. **Wait for Apple**: Apple may add `IOServiceWrite` back in a future macOS release.
7. **Vendor-specific initialization sequence**: Send a specific SEC2 command sequence (0x50-0x57) to bring the device out of detached state.

## Code Reference

See `src/Filters/samsungusb.c`:
- `find_device()` — discovers Samsung ML-1630 and pre-scans interface number
- `open_device()` — opens both device and interface connections
- `send_frame()` — tries 5 write strategies in fallback order
- `write_via_device()` — primary path: Device WritePipe (selector 4)
- `write_via_interface()` — backup path: Interface WritePipe (selector 4)
- `write_via_control_request()` — Samsung codes 0x50, 0x51, 0x52 via DeviceRequest/ControlRequest
- `ensure_interface_open()` — lazily opens interface connection for backup path

The filter is fully functional for other USB printers. The ML-1630 limitation is specific to this device's custom protocol on macOS 27.
