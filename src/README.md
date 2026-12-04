# Samsung ML-1630 Series Driver — macOS 27 Port

**A complete rewrite of the Samsung ML-1630 laser printer driver for macOS 27 (Apple Silicon ARM64e).**

## Overview

This project ported the original Samsung ML-1630 Series driver (PPD v2.00.02, 2012) to macOS 27, targeting ARM64e (Apple Silicon). The driver converts print jobs from CUPS raster format to Samsung's proprietary SEC (Secure) protocol and transmits them to the printer over USB.

### Original Driver Analysis

The original driver consisted of a gzipped PPD file (`Samsung ML-1630 Series.gz`):

| Component | Size | Description |
|-----------|------|-------------|
| PPD file | 32,964 bytes (uncompressed 822 lines) | Adobe PPD 4.3, defines printer capabilities |
| Filter | `rastertosec` (x86_64 Mach-O) | Converts CUPS raster → Samsung SEC frames |
| PDE bundles | 3 `.bundle` packages | Custom print dialog extensions |
| Icons | `.icns` file | Printer icon for macOS print dialog |
| Resources | 4 halftone tables | Dither matrices for grayscale → binary conversion |

### Driver Architecture

```
┌─────────────┐     ┌──────────────┐     ┌──────────────┐     ┌──────────┐
│  CUPS Spool │────▶│ rastertosec  │────▶│  USB Device  │     │ ML-1630  │
│  (raster)   │     │  Filter      │     │  (USB Print  │     │ Printer  │
│             │     │              │     │   Class)     │     │          │
└─────────────┘     └──────────────┘     └──────────────┘     └──────────┘
                         │
                         ▼
                   [SEC Protocol v2]
                         │
                    [Floyd-Steinberg
                     Halftoning]
                         │
                    [PJL Commands]
```

**Data Flow:**
1. Application → CUPS (PostScript/PDF)
2. CUPS → Raster filter (CUPS raster v2 format on stdin)
3. Filter (`rastertosec`) → Converts grayscale raster → binary halftone
4. Filter → Wraps data in Samsung SEC protocol frames
5. Filter → Writes binary frames to stdout
6. USB → Transmits frames to printer

## Installation

### Prerequisites

- macOS 27.x (Build 26B131 or later)
- Apple Silicon Mac (M-series, ARM64e)
- CUPS 2.4+ (included with macOS)
- Xcode command-line tools (`xcode-select --install`)

### Build & Install

```bash
cd output
make
sudo make install
```

### Manual Installation

```bash
# Build the filter
cd output
make

# Install all components
sudo ./install.sh

# Register the printer with CUPS
# First, find the USB device path:
lpinfo -v | grep -i samsung

# Add the printer (replace DEVICE_URI with actual path):
lpadmin -p Samsung-ML-1630 \
    -E \
    -m /Library/Printers/SamsungDriverMacO27Port/PPD/Samsung\ ML-1630\ Series.ppd \
    -v DEVICE_URI \
    -D "Samsung ML-1630 Series"

# Accept and enable
cupsaccept Samsung-ML-1630
cupsenable Samsung-ML-1630
```

## File Layout

```
/Library/Printers/SamsungDriverMacO27Port/
├── PPD/
│   └── Samsung ML-1630 Series.ppd    # CUPS printer description (port 4.3 → 3.00.00)
├── Filters/
│   └── rastertosec                   # Core filter (ARM64e optimized C)
├── PDEs/
│   ├── Graphic.bundle/
│   │   └── Info.plist                # Graphics panel settings
│   ├── Output.bundle/
│   │   └── Info.plist                # Output tray settings
│   └── Printer.bundle/
│       └── Info.plist                # Printer settings (darkness, toner, altitude)
├── Icons/
│   └── ML-1630.icns                  # Printer icon (7 sizes)
├── Resources/
│   ├── Gray1D_600                    # Error-diffusion dither table (600 DPI)
│   ├── GrayHT_600                    # Ordered dither table (600 DPI)
│   ├── Gray1D_1200600                # Error-diffusion dither table (1200x600)
│   └── GrayHT_1200600                # Ordered dither table (1200x600)
└── ML-1630/
    └── Help/
        └── English/
            ├── About.html
            ├── Output.html
            ├── Printer.html
            └── Graphic.html
```

## Filter Specification

### `rastertosec` Command-Line Interface

```
rastertosec <job_id> <user> <title> <copies> [options]
```

**Environment Variables:**

| Variable | Default | Description |
|----------|---------|-------------|
| `BAND_HEIGHT` | 64 | Scanlines per SEC frame (64 or 128) |
| `DARKNESS` | 3 | Print density (1-5, 3=normal) |
| `TONER_SAVE` | 0 | Toner save mode (0=off, 1=on) |
| `HIGH_ALTITUDE` | 0 | High altitude correction (0=low, 1=high) |
| `JAM_RECOVERY` | 0 | Paper jam recovery (0=off, 1=on) |
| `DEBUG=<path>` | — | Write SEC frames to file for debugging |

### SEC Protocol Frame Format (v2)

```
+-------------------+
|  Magic: "SEC2"    |  [0x53 0x45 0x43 0x32]  4 bytes
+-------------------+
|  Frame Type       |  0x01=Data 0x02=Cmd 0xFF=EOP  1 byte
+-------------------+
|  Reserved (0)     |                       2 bytes
+-------------------+
|  Data Length      |  Big-endian 24-bit      3 bytes
+-------------------+
|  Status Code      |  0x00 = normal          1 byte
+-------------------+
|  Sequence Number  |  Incrementing counter    1 byte
+-------------------+
|  [Payload]        |  Variable length
+-------------------+
|  CRC32 Checksum   |  IEEE 802.3             4 bytes
+-------------------+
```

**Frame Types:**
- `0x01` — Data frame (halftone image data)
- `0x02` — Command frame (PJL settings)
- `0xFF` — End-of-job frame (final, length=0)

### PJL Commands Embedded

| Command | PJL Setting | Values |
|---------|-------------|--------|
| Altitude | `@PJL SET ALTITUDE` | `LOW` / `HIGH` |
| Toner Save | `@PJL SET ECONOMODE` | `ON` / `OFF` |
| Darkness | `@PJL SET DENSITY` | `1-5` (3=normal) |
| Jam Recovery | `@PJL SET JAMRECOVERY` | `ON` / `OFF` |
| Paper Type | `@PJL SET PAPERTYPE` | `NORMAL/THICK/THIN/BOND/CARD/LABEL/OHP/RECYCLED` |

## Supported Paper Sizes

| Size | Dimensions (points) | PPD Code |
|------|---------------------|----------|
| Letter | 612 × 792 | `00` |
| Executive | 522 × 756 | `03` |
| A4 | 595 × 842 | `02` |
| A5 | 420 × 595 | `16` |
| B5 JIS | 516 × 729 | `11` |
| B5 ISO | 499 × 709 | `23` |
| A6 | 297 × 420 | `07` |
| Custom | User-defined | `21` |

## Supported Resolutions

| Setting | Raster Resolution | Quality |
|---------|-------------------|---------|
| `600dpi` (default) | 600 × 600 dpi | Normal |
| `1200x600dpi` | 1200 × 600 (interpolated) | Best |

## Localizations

The PPD includes translations for 10 languages:
- English (default), German, Spanish, French, Italian
- Korean, Dutch, Portuguese, Simplified Chinese, Traditional Chinese

## PDE Bundle Configuration

Three Print Dialog Extensions (PDE) provide custom UI:

| Bundle | Purpose | Controls |
|--------|---------|----------|
| `Graphic.bundle` | Graphics quality | Resolution, halftone type |
| `Output.bundle` | Output settings | Paper source, media type |
| `Printer.bundle` | Printer settings | Darkness, toner save, altitude, jam recovery |

## Testing

```bash
# Run the built-in test
make test

# Test filter manually
cat test_raster.dat | BAND_HEIGHT=64 DARKNESS=3 ./Filters/rastertosec 1 user "Test" 1 > output.sec
xxd output.sec | head
```

## Security & Code Signing

For production deployment, components should be code-signed:

```bash
# Sign the filter binary
codesign -s "Developer ID" -fv Filters/rastertosec

# Sign PDE bundles
codesign -s "Developer ID" -fv PDEs/*.bundle

# Full package signing
find . -name "*.bundle" -exec codesign -s "Developer ID" -fv {} \;
```

## License

Copyright (c) 2008-2025 Samsung Electronics. All rights reserved.

Ported for macOS 27 — Original driver v2.00.02, port v3.00.00.

## Hardware

**Printer:** Samsung ML-1630 Series
- Type: Mono laser printer
- Speed: Up to 16 pages per minute
- Max Resolution: 1200 × 600 DPI (hardware: 600 DPI with interp.)
- Interface: USB (USB Printing Class)
- Emulation: Samsung SEC Protocol v2
- Language: PCL-compatible (PSVersion: 3010.000)
