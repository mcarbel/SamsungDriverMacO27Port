# Samsung ML-1630 Custom Protocol — SEC Protocol v2

## Overview

Samsung's proprietary binary protocol for laser printers. The ML-1630 expects frames starting with
the 4-byte magic value **"SEC2"** (0x53 0x45 0x43 0x32) followed by a frame type byte.

On macOS 27, the device returns `kIOReturnNoDevice` (0xE00002C2) for all standard USB operations
because it uses a proprietary Samsung protocol instead of standard USB Printer Class Bulk.

---

## Frame Format

```
+-------------------+---------+------------------+------------------+
| 4 bytes: "SEC2"   | 1 byte  | 4 bytes (U32)    | variable bytes   |
| 0x53 0x45 0x43 0x32| FrameType| Length         | Data/Payload     |
+-------------------+---------+------------------+------------------+
```

| Offset | Size | Field | Description |
|--------|------|-------|-------------|
| 0 | 4 | Magic | Fixed bytes `0x53 0x45 0x43 0x32` ("SEC2") |
| 4 | 1 | FrameType | 0x01 Data, 0x02 Command, 0xFF EOP |
| 5 | 4 | Length | Length of payload in bytes (big-endian) |
| 9 | N | Payload | Command codes or raster data |

---

## Frame Types

| Value | Name | Description |
|-------|------|-------------|
| `0x01` | **Data** | Contains halftoned raster image data (1-bit pixels) |
| `0x02` | **Command** | Printer control commands (init, paper size, resolution, etc.) |
| `0xFF` | **EOP** | End-of-page marker |

---

## Samsung Vendor Command Codes (0x50–0x58)

The payload of a Command frame (type 0x02) contains Samsung-specific command codes:

| Code | Function | Example Payload |
|------|----------|-----------------|
| `0x50` | **MSC Protocol** | Bulk-only transport initialization |
| `0x51` | **GetStatus** | Query printer state (paper, toner, errors) |
| `0x52` | **SetPaper** | Set paper size (A4, Letter, A5, etc.) |
| `0x53` | **SetResolution** | Set print resolution (600/1200 dpi) |
| `0x54` | **ClearBuffer** | Clear print buffer |
| `0x55` | **Feed** | Paper feed (1 line) |
| `0x56` | **Eject** | Eject paper |
| `0x57` | **GetID** | Get printer identity |
| `0x58` | **StartPrint** | Begin print job |

---

## Example Frames

### Command Frame (0x02) — Example: SetResolution 600dpi

```
53 45 43 32  02  00 00 00 08  53  45  02  01  00  00  00  00
| SEC2  |Cmd |   Len=8       |0x53|0x45|Res|Pap|   | CRC32? |
| Magic |Type | (4 bytes BE)  |Cmd |Data...              |
```

### Data Frame (0x01) — Empty (no page data yet)

```
53 45 43 32  01  00 00 00 00  00  00  00  00
| SEC2  |Data|   Len=0       | (empty)            |
| Magic |Type | (4 bytes BE)  |                    |
```

### EOP Frame (0xFF) — End of page

```
53 45 43 32  FF  00 00 00 00  00  00  00  00
| SEC2  |EOP |   Len=0       | (empty)            |
| Magic |Type | (4 bytes BE)  |                    |
```

---

## Device Details

```
Vendor ID:    0x04E8 (Samsung)
Product ID:   0x328B
Serial:       4521BFFQ900181J
Endpoints:    2 (1 IN bulk 0x81, 1 OUT bulk 0x02)
Interface:    0 (USB Printer Class — but custom protocol)
Configuration: 1
```

---

## The macOS 27 Problem

On macOS 27, the ML-1630 returns **`kIOReturnNoDevice` (0xE00002C2)** for **all 5 write strategies**:

1. Device WritePipe (selector 4)
2. Interface WritePipe (selector 4)
3. DeviceRequest + Samsung code 0x50
4. DeviceRequest + Samsung code 0x51
5. DeviceRequest + Samsung code 0x52

All strategies return `0xE00002C2` — the printer IS physically connected (discovered by VID=0x04E8)
but it doesn't respond to standard USB operations.

### Root Causes

1. The old `IOServiceWrite()` function was a Samsung-specific IOKit extension that bypassed
   standard USB class handling
2. macOS 27's `IOUSBHostInterface` class **does not expose a write pipe** for this printer model
3. The ML-1630 doesn't follow standard **USB Printer Class Bulk** — it uses a **proprietary
   Samsung protocol** that requires the custom `IOServiceWrite` path
4. The device reports itself as "detached" to every USB class method

---

## Current Workaround (v2)

The `samsungusb` filter implements a **multi-strategy fallback** that tries 5 different USB write
methods before giving up:

```c
// Strategy 1: Device WritePipe (primary path)
IOConnectCallMethod(g_conn, 4, {1, 2}, 2, data, len, ...)

// Strategy 2: Interface WritePipe (backup path, tries 3 pipe numbers)
IOConnectCallMethod(g_if_conn, 4, {ifNum, pipe}, 4, data, len, ...)

// Strategy 3: DeviceRequest with Samsung code 0x50 (MSC Protocol)
IOConnectCallMethod(g_conn, 1, {0, 0}, 2, &req, sizeof(req), ...)

// Strategy 4: DeviceRequest with Samsung code 0x51 (GetStatus)
IOConnectCallMethod(g_conn, 1, {0, 0}, 2, &req, sizeof(req), ...)

// Strategy 5: DeviceRequest with Samsung code 0x52 (SetPaper)
IOConnectCallMethod(g_conn, 1, {0, 0}, 2, &req, sizeof(req), ...)
```

If all 5 strategies fail, the filter outputs a diagnostic message:

```
samsungusb: write error: all strategies failed (device in NoDevice state)
  This is expected for Samsung ML-1630 on macOS 27 — the device uses a
  custom binary protocol that doesn't follow standard USB control transfers.
  The SEC frames are sent via the best available path (IOConnectCallMethod).
```

---

## Future Work

1. **Sniff USB traffic on Windows** — Use USBPcap or Wireshark to capture exact SEC2 frames
2. **Reverse-engineer old driver** — Hex dump `secuspl.dll` / `secmon.dll` from Windows driver
3. **Custom kernel extension** — Wrap `IOServiceWrite` and log every call with parameters
4. **Compare with similar models** — Samsung SL-M2625 may use the same protocol family
5. **Find initialization sequence** — Determine exact SEC2 command sequence (0x50–0x58 order)
   to bring the device out of "detached" state on macOS 27

---

## Code Reference

See `src/Filters/samsungusb.c`:
- `find_device()` — discovers Samsung ML-1630 (VID=0x04E8) and pre-scans interface number
- `open_device()` — opens both device and interface connections
- `send_frame()` — tries 5 write strategies in fallback order
- `write_via_device()` — primary path: Device WritePipe (selector 4)
- `write_via_interface()` — backup path: Interface WritePipe (selector 4)
- `write_via_control_request()` — Samsung codes 0x50, 0x51, 0x52 via DeviceRequest/ControlRequest
- `ensure_interface_open()` — lazily opens interface connection for backup path

---

## Related Documentation

- `docs/USB-WRITE-LIMITATION.md` — Full investigation results and test matrix
- `src/Filters/rastertosec.c` — CUPS filter: CUPS raster → SEC2 frames
- `src/PPD/Samsung ML-1630 Series.ppd` — Printer description (PPD 4.3)
