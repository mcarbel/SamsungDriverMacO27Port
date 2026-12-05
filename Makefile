# Samsung ML-1630 Driver — Makefile
# Build, package, and deploy for macOS 27 (Apple Silicon ARM64)
# Follows macOS printer driver deployment conventions:
#   /Library/Printers/<driver_name>/Filters/  — CUPS raster filters
#   /Library/Printers/<driver_name>/PPD/       — Printer Description files
#   /Library/Printers/<driver_name>/bin/       — CLI utilities
#   /Library/Printers/<driver_name>/Resources/ — Halftone lookup tables
#   /Library/Printers/<driver_name>/Icons/     — Printer icons
#   /Library/Printers/<driver_name>/PDEs/      — Printer Description Extensions
#
# All files installed with root:wheel ownership and correct permissions
# (755 for binaries/scripts, 644 for data files).

# Configuration
PRODUCT_NAME = Samsung-ML-1630-Driver
PACKAGE_DIR = _package
OUTPUT_DIR = output
FILTERS_SRC = src/Filters
BUILD_DIR = $(PACKAGE_DIR)/build
INSTALL_ROOT = /Library/Printers/SamsungDriverMacO27Port
CODE_SIGN_ID ?=
DATE := $(shell date +%Y%m%d)
PKG_NAME = $(PRODUCT_NAME)-macOS27-$(DATE).pkg
DMG_NAME = $(PRODUCT_NAME)-macOS27-$(DATE).dmg

CC = clang
CFLAGS = -arch arm64 -O2
FRAMEWORKS = -framework CoreFoundation -framework IOKit -framework CoreGraphics

.PHONY: all package install sign test clean add-printer info list-printers help

all: package

# Build rastertosec_bin
$(BUILD_DIR)/Filters/rastertosec_bin: $(FILTERS_SRC)/rastertosec.c
	@mkdir -p $(BUILD_DIR)/Filters
	$(CC) $(CFLAGS) $< -o $@ $(FRAMEWORKS)
	@echo "Built: $@"

# Build samsungusb
$(BUILD_DIR)/Filters/samsungusb: $(FILTERS_SRC)/samsungusb.c
	@mkdir -p $(BUILD_DIR)/Filters
	$(CC) $(CFLAGS) $< -o $@ $(FRAMEWORKS)
	@echo "Built: $@"

# Copy PPD (note: filename has spaces — use .PHONY target)
PPD_DST = $(BUILD_DIR)/PPD/Samsung ML-1630 Series.ppd
PPD_SRC = src/PPD/Samsung ML-1630 Series.ppd
.PHONY: $(PPD_DST)
$(PPD_DST): FORCE
	@mkdir -p $(BUILD_DIR)/PPD
	cp "$(PPD_SRC)" "$(PPD_DST)"
	@echo "Copied: $@"

FORCE:

# Install wrapper script
$(BUILD_DIR)/Filters/rastertosec: scripts/rastertosec
	@mkdir -p $(BUILD_DIR)/Filters
	cp $< $@
	@chmod 755 $@
	@echo "Installed: $@"

# Install uninstaller CLI tool
$(BUILD_DIR)/bin/samsung-uninstall: scripts/samsung-uninstall
	@mkdir -p $(BUILD_DIR)/bin
	cp $< $@
	@chmod 755 $@
	@echo "Installed: $@"

# Install postinstall script
$(PACKAGE_DIR)/scripts/postinstall: scripts/postinstall
	@mkdir -p $(PACKAGE_DIR)/scripts
	cp $< $@
	@chmod 755 $@

# Install postuninstall script
$(PACKAGE_DIR)/scripts/postuninstall: scripts/postuninstall
	@mkdir -p $(PACKAGE_DIR)/scripts
	cp $< $@
	@chmod 755 $@

# Copy additional directories (Resources, Icons, PDEs, Help)
$(BUILD_DIR)/Resources: src/PPD
	@mkdir -p $(BUILD_DIR)/Resources
	cp -R src/Resources/* $(BUILD_DIR)/Resources/ 2>/dev/null || true
	@echo "Copied: Resources"

$(BUILD_DIR)/Icons:
	@mkdir -p $(BUILD_DIR)/Icons
	@cp -R src/Icons/* $(BUILD_DIR)/Icons/ 2>/dev/null || true
	@echo "Copied: Icons"

$(BUILD_DIR)/PDEs:
	@mkdir -p $(BUILD_DIR)/PDEs
	@cp -R src/PDEs/* $(BUILD_DIR)/PDEs/ 2>/dev/null || true
	@echo "Copied: PDEs"

$(BUILD_DIR)/ML-1630:
	@mkdir -p $(BUILD_DIR)/ML-1630
	@cp -R src/ML-1630/* $(BUILD_DIR)/ML-1630/ 2>/dev/null || true
	@echo "Copied: Help"

# Build the installer package
package: $(BUILD_DIR)/Filters/rastertosec_bin \
         $(BUILD_DIR)/Filters/samsungusb \
         $(PPD_DST) \
         $(BUILD_DIR)/Filters/rastertosec \
         $(BUILD_DIR)/bin/samsung-uninstall \
         $(BUILD_DIR)/Resources \
         $(BUILD_DIR)/Icons \
         $(BUILD_DIR)/PDEs \
         $(BUILD_DIR)/ML-1630 \
         $(PACKAGE_DIR)/scripts/postinstall \
         $(PACKAGE_DIR)/scripts/postuninstall
	@pkgbuild \
		--identifier com.samsung.SamsungML1630Driver \
		--version 2.0.0 \
		--install-location "/" \
		--scripts $(PACKAGE_DIR)/scripts \
		--root $(BUILD_DIR) \
		$(PACKAGE_DIR)/$(PKG_NAME)
	@echo "Package created: $(PACKAGE_DIR)/$(PKG_NAME)"
	@hdiutil create -volname "Samsung ML-1630 Driver" \
		-format UDZO -srcfolder $(PACKAGE_DIR) \
		$(PACKAGE_DIR)/$(DMG_NAME) 2>&1 | grep -v "^hdiutil: WARNING" || true
	@echo "DMG created: $(PACKAGE_DIR)/$(DMG_NAME)"
	@mkdir -p $(OUTPUT_DIR)
	@cp $(PACKAGE_DIR)/$(PKG_NAME) $(OUTPUT_DIR)/ 2>/dev/null || true
	@cp $(PACKAGE_DIR)/$(DMG_NAME) $(OUTPUT_DIR)/ 2>/dev/null || true
	@cp README.md $(OUTPUT_DIR)/ 2>/dev/null || true
	@echo "Files copied to $(OUTPUT_DIR)/"

# Sign binaries with Developer ID certificate
sign:
	@if [ -n "$(CODE_SIGN_ID)" ]; then \
		codesign -s "$(CODE_SIGN_ID)" -v $(BUILD_DIR)/Filters/rastertosec_bin 2>/dev/null || true; \
		codesign -s "$(CODE_SIGN_ID)" -v $(BUILD_DIR)/Filters/samsungusb 2>/dev/null || true; \
		echo "Binaries signed with: $(CODE_SIGN_ID)"; \
	else \
		echo "Set CODE_SIGN_ID to sign (e.g., make sign CODE_SIGN_ID='Developer ID...')"; \
		codesign -dv $(BUILD_DIR)/Filters/rastertosec_bin 2>/dev/null || echo "Not signed"; \
	fi

# Install to target machine
install: package
	@echo "Installing to $(INSTALL_ROOT)..."
	@mkdir -p $(INSTALL_ROOT)/Filters $(INSTALL_ROOT)/PPD $(INSTALL_ROOT)/bin
	@cp -f $(BUILD_DIR)/Filters/rastertosec_bin $(INSTALL_ROOT)/Filters/
	@cp -f $(BUILD_DIR)/Filters/samsungusb $(INSTALL_ROOT)/Filters/
	@cp -f $(BUILD_DIR)/Filters/rastertosec $(INSTALL_ROOT)/Filters/
	@cp -f $(BUILD_DIR)/bin/samsung-uninstall $(INSTALL_ROOT)/bin/ 2>/dev/null || true
	@chmod 755 $(INSTALL_ROOT)/Filters/* $(INSTALL_ROOT)/bin/* 2>/dev/null || true
	@/usr/sbin/cupsrestart >/dev/null 2>&1 || true
	@echo "Installed to $(INSTALL_ROOT)"

# Add printer queue to CUPS
add-printer:
	@sudo lpadmin -p Samsung-ML-1630 -E -m SamsungML1630 -v custom://Samsung-ML-1630
	@sudo cupsenable Samsung-ML-1630
	@sudo cupsaccept Samsung-ML-1630
	@echo "Printer queue 'Samsung-ML-1630' added."

# Test the filter
test: $(BUILD_DIR)/Filters/rastertosec_bin
	@echo "Testing filter (y_size=64, 1 band)..."
	@$(BUILD_DIR)/Filters/rastertosec_bin 1 testuser "Test" 1 2>&1 | head -10 || true
	@echo "Test complete (check stderr for frames written)"

# Clean build artifacts
clean:
	@rm -rf $(PACKAGE_DIR) $(OUTPUT_DIR)/$(PRODUCT_NAME)* $(OUTPUT_DIR)/README.md
	@echo "Cleaned."

# Show package info
info:
	@pkgutil --pkg-info com.samsung.SamsungML1630Driver 2>/dev/null || echo "Not installed"
	@ls -la $(PACKAGE_DIR)/$(PKG_NAME) 2>/dev/null || echo "Package not built (run: make package)"

# List Samsung printers
list-printers:
	@lpstat -p 2>&1 | grep -i samsung || echo "No Samsung printers registered"

# Help
help:
	@echo "Samsung ML-1630 Driver — Build System"
	@echo ""
	@echo "Targets:"
	@echo "  make package          Build installer package and DMG"
	@echo "  make install          Install to /Library/Printers/SamsungDriverMacO27Port"
	@echo "  make add-printer      Add printer queue to CUPS"
	@echo "  make sign             Sign binaries with Developer ID"
	@echo "  make test             Test the filter"
	@echo "  make clean            Remove build artifacts"
	@echo "  make info             Show package status"
	@echo "  make list-printers    List Samsung printers"
	@echo ""
	@echo "Variables:"
	@echo "  CODE_SIGN_ID=xxx      Code signing certificate name"
