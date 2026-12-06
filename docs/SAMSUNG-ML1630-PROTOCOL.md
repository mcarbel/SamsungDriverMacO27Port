# Samsung ML-1630 Protocol Specification — QPDL v2 / SPL-2

## Overview

The **Samsung ML-1630 Series** (`VID 0x04E8`, `PID 0x328B`) is a monochrome laser printer speaking **QPDL v2** (Quick Page Description Language, also known as **SPL-2** / Samsung Printer Language v2) over standard **USB Printer Class** bulk transport.

> **Note:** Earlier revisions of this repository attempted to send custom `"SEC2"` frames directly over raw IOKit calls. In Samsung's original macOS driver, `rastertosec` stood for *Samsung Electronics Co.*, and the wire format expected by ML-1630 firmware is standard **PJL + QPDL v2**.

---

## Stream Structure

```
1. PJL Job Header  (ASCII, ending with "@PJL ENTER LANGUAGE = QPDL\n")
2. For each page:
     a. Begin-Page Header (17 bytes, signature 0x00)
     b. 0..N Band Records (11-byte header 0x0C + 4-byte sub-header + Algo 0x11 data + 4-byte BE checksum)
     c. End-Page Footer   (3 bytes, signature 0x01)
3. PJL Job Footer  (0x09 + "\x1b%-12345X")
```

---

## 1. PJL Job Header

```
\x1b%-12345X@PJL DEFAULT SERVICEDATE=YYYYMMDD
@PJL SET USERNAME="<user>"
@PJL SET JOBNAME="<title>"
@PJL SET ECONOMODE=ON|OFF         (optional)
@PJL SET JAMRECOVERY=ON|OFF
@PJL SET DUPLEX=OFF
@PJL SET PAPERTYPE=OFF|NORMAL|THICK|THIN|BOND|CARD|LABEL|OHP|RECYCLED
@PJL SET ALTITUDE=LOW|HIGH
@PJL SET DENSITY=1..5
@PJL SET RET=NORMAL
@PJL ENTER LANGUAGE = QPDL
```

---

## 2. QPDL v2 Begin-Page Header (17 bytes)

| Offset | Size | Field | Value (ML-1630) |
|--------|------|-------|-----------------|
| `0x00` | 1 | Signature | `0x00` (Begin Page) |
| `0x01` | 1 | Y Resolution | `yRes / 100` (`6` for 600 DPI) |
| `0x02` | 2 | Copies | Big-endian 16-bit copy count |
| `0x04` | 1 | Paper Type | `0`=Letter, `1`=Legal, `2`=A4, `3`=Exec, `11`=B5, `12`=ISOB5, `16`=A5, `17`=A6, `21`=Custom |
| `0x05` | 2 | Width (300-DPI grid) | Big-endian `ceil(300 * width_pts / 72)` |
| `0x07` | 2 | Height (300-DPI grid) | Big-endian `ceil(300 * height_pts / 72)` |
| `0x09` | 1 | Paper Source | `1`=Auto, `2`=Manual, `4`=Tray 1 |
| `0x0A` | 1 | DocHeaderValue[0] | `0x00` |
| `0x0B` | 1 | Duplex | `0x01` (Simplex on QPDL v2) |
| `0x0C` | 1 | Tumble | `0x00` |
| `0x0D` | 1 | DocHeaderValue[1] | `0x00` |
| `0x0E` | 1 | QPDL Version | `0x02` |
| `0x0F` | 1 | Color Planes | `0x01` (Monochrome) |
| `0x10` | 1 | X Resolution | `xRes / 100` (`6` for 600 DPI, `12` for 1200x600 DPI) |

---

## 3. ML-1630 Band Geometry & Algorithm `0x11`

The ML-1630 requires **FixedBandWidth** (`*eFixedBandWidth: "1"` in the original PPD):

- **Band Height**: `128` scanlines (at 600 / 1200x600 DPI)
- **Band Width**:
  - 600 DPI: `4960 px` (`620` bytes/line) → `79,360` raw bytes per band
  - 1200x600 DPI: `9920 px` (`1240` bytes/line) → `158,720` raw bytes per band
- **Blank Band Skipping**: Completely white bands are omitted.
- **Pre-processing for Algorithm `0x11`**:
  1. Transpose rows into **column-major** order: `band[x_byte * bandHeight + y]`.
  2. Invert every byte (`~b`, so white = `0xFF`, black = `0x00`).

### Band Record Layout

| Offset | Size | Field | Description |
|--------|------|-------|-------------|
| `0` | 1 | Signature | `0x0C` (Band) |
| `1` | 1 | Band Number | 0-based band index (`y0 / bandHeight`) |
| `2` | 2 | Band Width | Big-endian width in pixels (`4960` or `9920`) |
| `4` | 2 | Band Height | Big-endian height in lines (`128`) |
| `6` | 1 | Compression | `0x11` (Algorithm 0x11) |
| `7` | 4 | Data Size | Big-endian `4 + compSize + 4` |
| `11` | 4 | Sub-header | Host-endian `0x09ABCDEF` (`EF CD AB 09` on ARM64 LE) |
| `15` | `compSize` | Payload | Algorithm `0x11` compressed stream |
| `15 + compSize` | 4 | Checksum | Big-endian 32-bit byte sum of sub-header + payload |

### Algorithm `0x11` Payload Format

1. `uint32_t uncompSize` (host-endian LE, matching `0x09ABCDEF` sub-header)
2. `uint16_t ptrTable[64]` (64 host-endian LE backward match offsets; always includes `1`)
3. `uint8_t rawPrefix[uncompSize]`
4. Token stream until `bandSize` bytes are reconstructed:
   - **Literal run** (`ctrl < 0x80`): copy `ctrl + 1` literal bytes (`1..128`).
   - **Back-reference** (`ctrl >= 0x80`, followed by `b1`):
     - `len = ((ctrl & 0x7F) | ((b1 & 0xC0) << 1)) + 3` (`3..514`)
     - `offset = ptrTable[b1 & 0x3F]`
     - Copy `len` bytes from `out[w - offset]`.

---

## 4. End-Page & End-Document

- **End-Page (3 bytes)**: `0x01`, `copies >> 8`, `copies & 0xFF`
- **End-Document (10 bytes)**: `0x09` followed by `\x1b%-12345X`
