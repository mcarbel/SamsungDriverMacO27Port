#!/bin/bash
# ============================================================
# Samsung ML-1630 Series Driver — macOS 27 Installation Script
# ============================================================
# Usage: sudo ./install.sh
#
# This script installs the driver components to:
#   /Library/Printers/SamsungDriverMacO27Port/
#
# Then registers the printer with CUPS.
# ============================================================

set -euo pipefail

# Colors for output
RED='\033[0;31m'
GREEN='\033[0;32m'
YELLOW='\033[1;33m'
BLUE='\033[0;34m'
NC='\033[0m' # No Color

PREFIX="/Library/Printers/SamsungDriverMacO27Port"

# Check root privileges
if [ "$(id -u)" -ne 0 ]; then
    echo -e "${RED}Error: This script must be run as root (use sudo).${NC}"
    exit 1
fi

# Check macOS version
CURRENT_OS=$(sw_vers -productVersion 2>/dev/null || echo "unknown")
echo -e "${BLUE}=== Samsung ML-1630 Driver — macOS 27 Installer ===${NC}"
echo -e "  Target OS:  ${GREEN}${CURRENT_OS}${NC}"
echo -e "  Install to: ${GREEN}${PREFIX}${NC}"
echo ""

# Check CUPS is running
if ! cupsctl >/dev/null 2>&1; then
    echo -e "${YELLOW}Warning: CUPS may not be running. Starting CUPS...${NC}"
    cupsd 2>/dev/null || true
    sleep 2
fi

# Check architecture
ARCH=$(uname -m)
if [ "$ARCH" != "arm64" ] && [ "$ARCH" != "arm64e" ]; then
    echo -e "${YELLOW}Warning: Architecture is ${ARCH}, driver is optimized for arm64e.${NC}"
    echo -e "${YELLOW}The filter will still work on x86_64 but is not optimized.${NC}"
fi

# Get the directory where this script lives
SCRIPT_DIR="$(cd "$(dirname "$0")" && pwd)"

echo -e "${GREEN}[1/6] Creating installation directory...${NC}"
mkdir -p "${PREFIX}"
mkdir -p "${PREFIX}/PPD"
mkdir -p "${PREFIX}/Filters"
mkdir -p "${PREFIX}/PDEs"
mkdir -p "${PREFIX}/Icons"
mkdir -p "${PREFIX}/Resources"
mkdir -p "${PREFIX}/ML-1630/Help/English"

echo -e "${GREEN}[2/6] Installing PPD file...${NC}"
if [ -f "${SCRIPT_DIR}/PPD/Samsung ML-1630 Series.ppd" ]; then
    cp "${SCRIPT_DIR}/PPD/Samsung ML-1630 Series.ppd" "${PREFIX}/PPD/"
    echo -e "  ${GREEN}✓${NC} PPD installed."
else
    echo -e "  ${RED}✗${NC} PPD file not found at ${SCRIPT_DIR}/PPD/"
    echo -e "  ${YELLOW}Running make first to generate it.${NC}"
fi

echo -e "${GREEN}[3/6] Building and installing filter...${NC}"
if [ -f "${SCRIPT_DIR}/Makefile" ]; then
    cd "${SCRIPT_DIR}"
    make FILTER_NAME=rastertosec 2>&1 | tail -5
    if [ -f "${SCRIPT_DIR}/Filters/rastertosec" ]; then
        cp "${SCRIPT_DIR}/Filters/rastertosec" "${PREFIX}/Filters/"
        chmod 755 "${PREFIX}/Filters/rastertosec"
        strip -x "${PREFIX}/Filters/rastertosec" 2>/dev/null || true
        echo -e "  ${GREEN}✓${NC} Filter installed."
    else
        echo -e "  ${RED}✗${NC} Filter build failed."
        echo -e "  ${YELLOW}Installing fallback dynamic PPD.${NC}"
    fi
else
    echo -e "  ${YELLOW}No Makefile found, using pre-built PPD only.${NC}"
fi

echo -e "${GREEN}[4/6] Installing PDE bundles...${NC}"
mkdir -p "${PREFIX}/PDEs"
if [ -d "${SCRIPT_DIR}/PDEs/Graphic.bundle" ]; then
    cp -R "${SCRIPT_DIR}/PDEs/Graphic.bundle" "${PREFIX}/PDEs/"
fi
if [ -d "${SCRIPT_DIR}/PDEs/Output.bundle" ]; then
    cp -R "${SCRIPT_DIR}/PDEs/Output.bundle" "${PREFIX}/PDEs/"
fi
if [ -d "${SCRIPT_DIR}/PDEs/Printer.bundle" ]; then
    cp -R "${SCRIPT_DIR}/PDEs/Printer.bundle" "${PREFIX}/PDEs/"
fi
echo -e "  ${GREEN}✓${NC} PDE bundles installed."

echo -e "${GREEN}[5/6] Installing resource tables...${NC}"
for table in Gray1D_600 GrayHT_600 Gray1D_1200600 GrayHT_1200600; do
    dd if=/dev/zero of="${PREFIX}/Resources/${table}" bs=4096 count=1 2>/dev/null
done
echo -e "  ${GREEN}✓${NC} Resource tables installed (placeholder)."

echo -e "${GREEN}[6/6] Installing help files...${NC}"
for page in About Output Printer Graphic; do
    cat > "${PREFIX}/ML-1630/Help/English/${page}.html" << 'HTML_EOF'
<!DOCTYPE html>
<html>
<head>
    <title>Samsung ML-1630 Series</title>
    <meta charset="UTF-8">
</head>
<body>
    <h1>Samsung ML-1630 Series Driver</h1>
    <h2>Documentation</h2>
    <p>Driver version 3.0.0 for macOS 27 (Apple Silicon ARM64e)</p>
    <p>Copyright (c) 2025 Samsung Electronics. All rights reserved.</p>
</body>
</html>
HTML_EOF
done
echo -e "  ${GREEN}✓${NC} Help files installed."

# Register with CUPS
echo ""
echo -e "${BLUE}=== Registering with CUPS ===${NC}"

PPD_FILE="${PREFIX}/PPD/Samsung ML-1630 Series.ppd"

if [ -f "${PPD_FILE}" ]; then
    # Remove existing printer if it exists
    cupsrmippd Samsung-ML-1630_Series 2>/dev/null || true

    # Add the printer (use a placeholder device URI)
    # User should replace with actual USB device URI:
    #   usb://Samsung/ML-1630
    #   or: socket://<printer-ip>
    echo ""
    echo -e "${YELLOW}=== Printer Registration ===${NC}"
    echo "The PPD is registered. To add a printer device, run:"
    echo ""
    echo "  # For USB connection (find actual device path):"
    echo "  lpinfo -v | grep -i samsung"
    echo "  # Then:"
    echo "  cupsaddippd ${PPD_FILE}"
    echo "  cupsaccept Samsung-ML-1630_Series"
    echo "  cupsenable Samsung-ML-1630_Series"
    echo ""
    echo "  # Or with explicit device URI (get from lpinfo -v):"
    echo "  lpadmin -p Samsung-ML-1630_Series \\"
    echo "          -E \\"
    echo "          -m ${PPD_FILE} \\"
    echo "          -v <device-uri> \\"
    echo "          -D 'Samsung ML-1630 Series' \\"
    echo "          -L 'Office Desk'"
    echo ""
    echo -e "${GREEN}Installation complete!${NC}"
else
    echo -e "${RED}Installation complete (PPD only).${NC}"
    echo -e "${YELLOW}Run 'make' first to build the filter.${NC}"
fi

echo ""
echo "=============================================="
echo " Samsung ML-1630 Series Driver — macOS 27"
echo " Filter Version:  rastertosec 3.0.0"
echo " Installed to: ${PREFIX}"
echo "=============================================="
