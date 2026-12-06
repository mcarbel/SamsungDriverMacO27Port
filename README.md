# Samsung ML-1630 Series Driver for macOS (Apple Silicon ARM64)

Native Apple Silicon (`arm64`) CUPS printer driver for the **Samsung ML-1630 Series** monochrome laser printer (`VID 0x04E8`, `PID 0x328B`) on modern macOS (including macOS 27).

## Architecture

```
Application (PDF)
   │
   ▼
macOS CUPS + cgpdftoraster (application/vnd.cups-raster, 1-bit K or 8-bit Gray)
   │
   ▼
rastertosec (ARM64 C11 filter linking system libcups + libcupsimage)
   ├── Parses CUPS Raster v2 via cupsRasterOpen / cupsRasterReadHeader2 / cupsRasterReadPixels
   ├── Optional 2-row Floyd-Steinberg halftoning for 8-bit/24-bit input
   ├── Emits Samsung PJL job header & footer
   └── Encodes QPDL v2 / SPL-2 pages (300-DPI grid header, 128-line FixedBandWidth bands, Algorithm 0x11)
   │ stdout
   ▼
CUPS Native USB Backend (usb://Samsung/ML-1630%20Series?serial=...)
   │
   ▼
Samsung ML-1630 Printer
```

## Requirements

- Apple Silicon Mac (`arm64`) with macOS and Xcode Command Line Tools (`xcode-select --install`)
- System CUPS (`libcups`, `libcupsimage` — included with macOS SDK; zero third-party dependencies)

## Build & Verify

```bash
# Compile filter (rastertosec) and USB diagnostic utility (check_usb)
make build

# Validate PPD (cupstestppd) and run bit-exact CUPS Raster v2 -> QPDL v2 round-trip tests
make test

# Build macOS installer (.pkg) and disk image (.dmg) in output/
make package
```

## Install & Add Printer

```bash
# Direct install to /Library/Printers/SamsungDriverMacO27Port
sudo make install

# Auto-detect the connected ML-1630 USB URI and register the CUPS queue
make add-printer

# Or specify the URI explicitly (find it with `lpinfo -v | grep -i samsung`)
make add-printer DEVICE_URI='usb://Samsung/ML-1630%20Series?serial=...'
```

Alternatively, double-click the `.pkg` inside `output/Samsung-ML-1630-Driver-*.dmg`.

## Uninstall

```bash
sudo /Library/Printers/SamsungDriverMacO27Port/bin/samsung-uninstall --force
```

## Repository Layout

```
├── Makefile                              # Unified ARM64 build, test, package, and install system
├── src/
│   ├── Filters/rastertosec.c             # CUPS Raster v2 -> PJL + QPDL v2 (Algorithm 0x11) filter
│   ├── PPD/Samsung ML-1630 Series.ppd    # Validated PPD 4.3 (600 & 1200x600 DPI, 10 languages)
│   └── Utils/check_usb.c                 # IOKit (IOUSBHostDevice) USB diagnostic utility
├── scripts/
│   ├── postinstall                       # Package post-install permissions & PPD registration
│   └── samsung-uninstall                 # CLI uninstaller
├── tests/
│   └── test_qpdl.c                       # End-to-end CUPS Raster -> QPDL v2 round-trip test
├── docs/
│   ├── SAMSUNG-ML1630-PROTOCOL.md        # QPDL v2 / SPL-2 & Algorithm 0x11 wire specification
│   ├── USB-WRITE-LIMITATION.md           # Root-cause analysis & resolution via CUPS usb:// backend
│   └── FEATURES.md                       # Supported options, resolutions, and media sizes
└── Samsung ML-1630 Series                # Original 2012 Samsung PPD (reference)
```

## License & Attribution

QPDL v2 / SPL-2 protocol documentation and interoperability details follow the established open-source Samsung QPDL specification (as documented by SpliX / OpenPrinting). Original PPD metadata Copyright (c) 2008 Samsung Electronics Inc.
