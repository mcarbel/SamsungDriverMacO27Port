# Samsung ML-1630 Driver — Deployment Guide for macOS 27

## Quick Install

```bash
# Mount the DMG (double-click in Finder) or:
hdiutil attach output/Samsung-ML-1630-Driver-macOS27-*.dmg

# Install the package:
sudo installer -pkg "/Volumes/Samsung ML-1630 Driver/Samsung-ML-1630-Driver-macOS27-*.pkg" -target /

# Add the printer queue:
sudo lpadmin -p Samsung-ML-1630 -E -m SamsungML1630 -v custom://Samsung-ML-1630

# Enable and accept jobs:
sudo cupsenable Samsung-ML-1630
sudo cupsaccept Samsung-ML-1630
```

## Uninstall

```bash
# Remove printer queues:
sudo lpadmin -x Samsung-ML-1630 2>/dev/null || true

# Remove all files:
sudo rm -rf /Library/Printers/SamsungDriverMacO27Port

# Restart CUPS:
sudo cupsrestart
```

## Files Installed

| File | Location |
|------|----------|
| rastertosec_bin | /Library/Printers/SamsungDriverMacO27Port/Filters/ |
| samsungusb | /Library/Printers/SamsungDriverMacO27Port/Filters/ |
| rastertosec (wrapper) | /Library/Printers/SamsungDriverMacO27Port/Filters/ |
| PPD | /Library/Printers/SamsungDriverMacO27Port/PPD/ |
| samsung-uninstall | /Library/Printers/SamsungDriverMacO27Port/bin/ |

## Verify Installation

```bash
# Check files:
ls -la /Library/Printers/SamsungDriverMacO27Port/Filters/
ls -la /Library/Printers/SamsungDriverMacO27Port/PPD/

# Check printer queue:
lpstat -p | grep Samsung

# Check CUPS:
cupsctl | grep WebInterface
```

## Build from Source

```bash
make package    # Build installer and DMG
make install    # Install to /Library/Printers/SamsungDriverMacO27Port
make add-printer  # Add printer queue to CUPS
```
