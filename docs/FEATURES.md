# Samsung ML-1630 Driver — Feature Documentation (v3.1.0)

## Overview

A native Apple Silicon (`arm64`) CUPS raster filter and PPD for the **Samsung ML-1630 Series** monochrome laser printer on macOS.

### Hardware Supported
- **Model**: Samsung ML-1630 Series (`VID 0x04E8`, `PID 0x328B`)
- **Language**: PJL + QPDL v2 (SPL-2), Compression Algorithm `0x11`
- **Transport**: Standard CUPS `usb://` backend (USB Printer Class)

---

## Core Capabilities

| Feature | Implementation |
|---------|----------------|
| **CUPS Raster v2 input** | Standard `libcupsimage` (`cupsRasterOpen`, `cupsRasterReadHeader2`, `cupsRasterReadPixels`) |
| **Multi-page jobs** | Loops over all pages in the CUPS raster stream with per-page `PAGE:` accounting |
| **Input formats** | 1-bit K/W (direct), 8-bit Grayscale/K, and 24-bit RGB (2-row Floyd-Steinberg halftoning) |
| **Resolutions** | `600x600 DPI` (Normal) and `1200x600 DPI` (Best) |
| **Band geometry** | ML-1630 `FixedBandWidth` (`4960 px` @ 600 DPI, `9920 px` @ 1200 DPI), `128`-line bands, blank-band skipping |
| **Compression** | Self-contained QPDL Algorithm `0x11` (64-entry backward-offset LZ coding + 32-bit BE byte-sum checksum) |
| **PJL options** | `Darkness` (Light/Normal/Dark, 1–5), `TonerSave` (Economode), `AltitudeOption` (Low/High), `Reprint` (Jam Recovery), `MediaType` (9 paper types) |
| **Paper sizes** | Letter, Executive, A4, A5, A6, B5 (JIS), ISOB5, plus Custom (`297.64–612 × 419.53–842 pt`) |
| **Localizations** | 10 languages in PPD (`en`, `de`, `es`, `fr`, `it`, `ko`, `nl`, `pt`, `zh_CN`, `zh_TW`) |

---

## Verification

Run the automated test suite:

```bash
make test
```

This performs two checks:
1. **`cupstestppd`**: Verifies PPD 4.3 conformance, media dimensions, and all 10 translation tables with zero errors or warnings.
2. **`tests/test_qpdl.c`**: Generates a real multi-page CUPS Raster v2 stream (Page 1: 1-bit K @ 600×600 DPI Letter with a blank middle band; Page 2: 8-bit Grayscale gradient @ 1200×600 DPI A4), runs `rastertosec`, verifies all PJL commands, QPDL v2 headers, checksums, and footers, and **decompresses Algorithm `0x11` back to raw pixels** to confirm bit-for-bit equality.
