# Samsung ML-1630 Series Driver — Unified Makefile (macOS ARM64)
#
# Builds the native ARM64 CUPS raster-to-QPDL/SPL-2 filter (`rastertosec`),
# USB diagnostic tool (`check_usb`), round-trip unit test suite, and macOS
# installer (.pkg + .dmg).
#
# Deployment layout:
#   /Library/Printers/SamsungDriverMacO27Port/
#     ├── Filters/rastertosec
#     ├── PPD/Samsung ML-1630 Series.ppd
#     └── bin/{check_usb, samsung-uninstall}

PRODUCT_NAME  := Samsung-ML-1630-Driver
VERSION       := 3.1.0
PKG_ID        := com.samsung.SamsungML1630Driver
INSTALL_ROOT  := /Library/Printers/SamsungDriverMacO27Port
MACOS_PPD_DIR := /Library/Printers/PPDs/Contents/Resources

BUILD_DIR     := build
PACKAGE_DIR   := _package
OUTPUT_DIR    := output
DATE          := $(shell date +%Y%m%d)
PKG_NAME      := $(PRODUCT_NAME)-macOS-arm64-$(VERSION)-$(DATE).pkg
DMG_NAME      := $(PRODUCT_NAME)-macOS-arm64-$(VERSION)-$(DATE).dmg

CC            := clang
CFLAGS        := -arch arm64 -O2 -std=c11 -Wall -Wextra -Werror
CUPS_LIBS     := -lcups -lcupsimage -lm
USB_FRAMEWORKS:= -framework CoreFoundation -framework IOKit
CODE_SIGN_ID  ?=

FILTER_SRC    := src/Filters/rastertosec.c
FILTER_BIN    := $(BUILD_DIR)/Filters/rastertosec
USB_SRC       := src/Utils/check_usb.c
USB_BIN       := $(BUILD_DIR)/bin/check_usb
PPD_SRC       := src/PPD/Samsung ML-1630 Series.ppd
TEST_BIN      := $(BUILD_DIR)/test_qpdl

.PHONY: all build test test-ppd package sign install add-printer clean info list-printers help

all: build

build: $(FILTER_BIN) $(USB_BIN)
	@echo "Build complete: $(FILTER_BIN), $(USB_BIN)"

$(FILTER_BIN): $(FILTER_SRC)
	@mkdir -p $(BUILD_DIR)/Filters
	$(CC) $(CFLAGS) $< -o $@ $(CUPS_LIBS)
	@chmod 755 $@
	@echo "Built: $@"

$(USB_BIN): $(USB_SRC)
	@mkdir -p $(BUILD_DIR)/bin
	$(CC) $(CFLAGS) $< -o $@ $(USB_FRAMEWORKS)
	@chmod 755 $@
	@echo "Built: $@"

$(TEST_BIN): tests/test_qpdl.c
	@mkdir -p $(BUILD_DIR)
	$(CC) $(CFLAGS) $< -o $@ $(CUPS_LIBS)

# Validate PPD syntax, translations, and dimensions with cupstestppd
test-ppd:
	@echo "=== Validating PPD with cupstestppd ==="
	@cupstestppd -I filters "$(PPD_SRC)"

# Build and run end-to-end CUPS Raster v2 -> QPDL v2 (Algo 0x11) round-trip tests
test: $(FILTER_BIN) $(TEST_BIN) test-ppd
	@echo "=== Running CUPS Raster -> QPDL v2 Round-Trip Tests ==="
	@$(TEST_BIN) $(FILTER_BIN)

# Sign compiled binaries (optional; set CODE_SIGN_ID)
sign: build
	@if [ -n "$(CODE_SIGN_ID)" ]; then \
		codesign --force --options runtime -s "$(CODE_SIGN_ID)" -v "$(FILTER_BIN)"; \
		codesign --force --options runtime -s "$(CODE_SIGN_ID)" -v "$(USB_BIN)"; \
		echo "Signed binaries with: $(CODE_SIGN_ID)"; \
	else \
		echo "Set CODE_SIGN_ID='Developer ID Application: ...' to sign binaries."; \
	fi

# Stage payload and build .pkg + .dmg installer
package: build
	@rm -rf $(PACKAGE_DIR)
	@mkdir -p "$(PACKAGE_DIR)/root/Filters" \
	          "$(PACKAGE_DIR)/root/PPD" \
	          "$(PACKAGE_DIR)/root/bin" \
	          "$(PACKAGE_DIR)/scripts" \
	          "$(PACKAGE_DIR)/dmg_stage" \
	          "$(OUTPUT_DIR)"
	@cp "$(FILTER_BIN)" "$(PACKAGE_DIR)/root/Filters/rastertosec"
	@chmod 755 "$(PACKAGE_DIR)/root/Filters/rastertosec"
	@cp "$(USB_BIN)" "$(PACKAGE_DIR)/root/bin/check_usb"
	@chmod 755 "$(PACKAGE_DIR)/root/bin/check_usb"
	@cp scripts/samsung-uninstall "$(PACKAGE_DIR)/root/bin/samsung-uninstall"
	@chmod 755 "$(PACKAGE_DIR)/root/bin/samsung-uninstall"
	@cp "$(PPD_SRC)" "$(PACKAGE_DIR)/root/PPD/Samsung ML-1630 Series.ppd"
	@chmod 644 "$(PACKAGE_DIR)/root/PPD/Samsung ML-1630 Series.ppd"
	@cp scripts/postinstall "$(PACKAGE_DIR)/scripts/postinstall"
	@chmod 755 "$(PACKAGE_DIR)/scripts/postinstall"
	@xattr -cr "$(PACKAGE_DIR)/root" "$(PACKAGE_DIR)/scripts" 2>/dev/null || true
	@COPYFILE_DISABLE=1 pkgbuild \
		--identifier "$(PKG_ID)" \
		--version "$(VERSION)" \
		--install-location "$(INSTALL_ROOT)" \
		--scripts "$(PACKAGE_DIR)/scripts" \
		--root "$(PACKAGE_DIR)/root" \
		"$(OUTPUT_DIR)/$(PKG_NAME)"
	@cp "$(OUTPUT_DIR)/$(PKG_NAME)" "$(PACKAGE_DIR)/dmg_stage/"
	@cp README.md "$(PACKAGE_DIR)/dmg_stage/" 2>/dev/null || true
	@rm -f "$(OUTPUT_DIR)/$(DMG_NAME)"
	@hdiutil create -volname "Samsung ML-1630 Driver $(VERSION)" \
		-format UDZO -srcfolder "$(PACKAGE_DIR)/dmg_stage" \
		"$(OUTPUT_DIR)/$(DMG_NAME)" >/dev/null
	@echo "Package: $(OUTPUT_DIR)/$(PKG_NAME)"
	@echo "DMG:     $(OUTPUT_DIR)/$(DMG_NAME)"

# Install directly to local machine (run with sudo)
install: build
	@echo "Installing Samsung ML-1630 Driver to $(INSTALL_ROOT)..."
	@mkdir -p "$(INSTALL_ROOT)/Filters" "$(INSTALL_ROOT)/PPD" "$(INSTALL_ROOT)/bin" "$(MACOS_PPD_DIR)"
	@cp -f "$(FILTER_BIN)" "$(INSTALL_ROOT)/Filters/rastertosec"
	@cp -f "$(USB_BIN)" "$(INSTALL_ROOT)/bin/check_usb"
	@cp -f scripts/samsung-uninstall "$(INSTALL_ROOT)/bin/samsung-uninstall"
	@cp -f "$(PPD_SRC)" "$(INSTALL_ROOT)/PPD/Samsung ML-1630 Series.ppd"
	@cp -f "$(PPD_SRC)" "$(MACOS_PPD_DIR)/Samsung ML-1630 Series.ppd"
	@chown -R root:wheel "$(INSTALL_ROOT)"
	@chmod 755 "$(INSTALL_ROOT)" "$(INSTALL_ROOT)/Filters" "$(INSTALL_ROOT)/PPD" "$(INSTALL_ROOT)/bin"
	@chmod 755 "$(INSTALL_ROOT)/Filters/rastertosec" "$(INSTALL_ROOT)/bin/check_usb" "$(INSTALL_ROOT)/bin/samsung-uninstall"
	@chmod 644 "$(INSTALL_ROOT)/PPD/Samsung ML-1630 Series.ppd" "$(MACOS_PPD_DIR)/Samsung ML-1630 Series.ppd"
	@chown root:wheel "$(MACOS_PPD_DIR)/Samsung ML-1630 Series.ppd"
	@/bin/launchctl kickstart -k system/org.cups.cupsd >/dev/null 2>&1 || true
	@echo "Installed successfully."

# Register Samsung ML-1630 queue with CUPS using its native usb:// backend
add-printer:
	@URI="$(DEVICE_URI)"; \
	if [ -z "$$URI" ]; then \
		URI="$$(lpinfo -v 2>/dev/null | awk '/usb:\/\/Samsung\/ML-1630/ {print $$2; exit}')"; \
	fi; \
	if [ -z "$$URI" ]; then \
		echo "ERROR: No Samsung ML-1630 USB URI detected via 'lpinfo -v'." >&2; \
		echo "Connect the printer or pass DEVICE_URI='usb://Samsung/ML-1630%20Series?serial=...'." >&2; \
		exit 1; \
	fi; \
	echo "Registering printer with URI: $$URI"; \
	sudo lpadmin -p Samsung-ML-1630 -E \
		-P "$(INSTALL_ROOT)/PPD/Samsung ML-1630 Series.ppd" \
		-v "$$URI" \
		-D "Samsung ML-1630 Series"; \
	sudo cupsenable Samsung-ML-1630; \
	sudo cupsaccept Samsung-ML-1630; \
	echo "Printer queue 'Samsung-ML-1630' is ready."

clean:
	@rm -rf $(BUILD_DIR) $(PACKAGE_DIR) $(OUTPUT_DIR)
	@echo "Cleaned build and package artifacts."

info:
	@pkgutil --pkg-info "$(PKG_ID)" 2>/dev/null || echo "Package not installed via Installer"
	@ls -lh $(OUTPUT_DIR)/$(PRODUCT_NAME)* 2>/dev/null || echo "No packages built (run: make package)"

list-printers:
	@lpstat -p 2>&1 | grep -iE "samsung|ml-1630" || echo "No Samsung printers registered"

help:
	@echo "Samsung ML-1630 Series Driver — macOS ARM64 Build System"
	@echo ""
	@echo "Targets:"
	@echo "  make build          Compile rastertosec filter and check_usb utility"
	@echo "  make test           Validate PPD and run CUPS Raster -> QPDL v2 tests"
	@echo "  make package        Build macOS .pkg installer and .dmg image"
	@echo "  sudo make install   Install driver directly to $(INSTALL_ROOT)"
	@echo "  make add-printer    Register ML-1630 with CUPS native usb:// backend"
	@echo "  make sign           Code-sign binaries (requires CODE_SIGN_ID=...)"
	@echo "  make clean          Remove build, staging, and output directories"
	@echo "  make info           Show installed package and built artifacts"
	@echo "  make list-printers  List registered Samsung CUPS queues"
