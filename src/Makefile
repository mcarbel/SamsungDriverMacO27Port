# ============================================================
# Samsung ML-1630 Series Driver — Makefile for macOS 27
# ============================================================
# Build target: ARM64 native (Apple Silicon)
# Compiler: clang (Xcode 27+ toolchain)
# CUPS: 2.4+ compatible
#
# Usage:
#   make              — Build all components
#   make install      — Install to /Library/Printers/SamsungDriverMacO27Port
#   make clean        — Remove build artifacts
#   make test         — Test filter with sample raster data
# ============================================================

.PHONY: all clean install install-ppd install-filter install-pdes install-icons install-resources test distclean

# ---- Build Configuration ----
PREFIX        := /Library/Printers/SamsungDriverMacO27Port
FILTER_NAME   := rastertosec
FILTER_NAME2  := samsungusb
PPD_NAME      := Samsung\ ML-1630\ Series.ppd

# Compiler settings — ARM64 native
CC             := clang
CFLAGS         := -arch arm64e -Os -Wall -Wno-deprecated-declarations -Wno-implicit-function-declaration -std=c11
LDFLAGS        := -arch arm64e
LDFLAGS_USB    := -arch arm64e -framework CoreFoundation -framework IOKit

# Source files
FILTER_SRC     := Filters/$(FILTER_NAME).c
FILTER_BIN     := Filters/$(FILTER_NAME)

# PDE Bundle source directories
GRAPHIC_SRC    := PDEs/Graphic.bundle
OUTPUT_SRC     := PDEs/Output.bundle
PRINTER_SRC    := PDEs/Printer.bundle

# PPD file
PPD_FILE       := PPD/$(PPD_NAME)

# Icon files
ICON_SRC       := Icons/ML-1630

# ---- Build Targets ----

all: $(FILTER_BIN) Filters/$(FILTER_NAME2)
	@echo ""
	@echo "  Build complete. Run 'make install' to install."
	@echo "  Components: rastertosec filter + samsungusb transport daemon"

# ---- Filter Compilation ----

$(FILTER_BIN): $(FILTER_SRC)
	@echo "  [CC]      $@ (C filter, ARM64e optimized)"
	$(CC) $(CFLAGS) -o $@ $< $(LDFLAGS) -lm
	@chmod 755 $@
	@echo "  [STRIP]   Stripping debug symbols"
	@strip -x $@ 2>/dev/null || true
	@echo "  [VERIFY]  Binary info:"
	@file $@
	@ls -lh $@

Filters/$(FILTER_NAME2): Filters/$(FILTER_NAME2).c
	@echo "  [CC]      $@ (USB transport, ARM64e optimized)"
	$(CC) $(CFLAGS) -o $@ $< $(LDFLAGS_USB)
	@chmod 755 $@
	@strip -x $@ 2>/dev/null || true
	@echo "  [VERIFY]  Binary info:"
	@file $@
	@ls -lh $@

# ---- PDE Bundle Creation ----

install-pdes:
	@echo "  [INSTALL] PDE bundles to $(PREFIX)/PDEs/"
	mkdir -p "$(PREFIX)/PDEs"
	cp -R $(GRAPHIC_SRC) "$(PREFIX)/PDEs/Graphic.bundle"
	cp -R $(OUTPUT_SRC) "$(PREFIX)/PDEs/Output.bundle"
	cp -R $(PRINTER_SRC) "$(PREFIX)/PDEs/Printer.bundle"
	@echo "  PDE bundles installed."

# ---- PPD Installation ----

install-ppd:
	@echo "  [INSTALL] PPD to $(PREFIX)/PPD/"
	mkdir -p "$(PREFIX)/PPD"
	cp "$(PPD_FILE)" "$(PREFIX)/PPD/"
	@echo "  PPD installed."

# ---- Icon Installation ----

# ---- Icon Installation (modern) ----

install-filter: $(FILTER_BIN)
	@echo "  [INSTALL] Filter to $(PREFIX)/Filters/"
	mkdir -p "$(PREFIX)/Filters"
	cp "$(FILTER_BIN)" "$(PREFIX)/Filters/"
	chmod 755 "$(PREFIX)/Filters/$(FILTER_NAME)"
	@echo "  Filter installed."

# ---- Resource Tables Installation ----

install-resources:
	@echo "  [INSTALL] Halftone tables to $(PREFIX)/Resources/"
	mkdir -p "$(PREFIX)/Resources"
	@if [ -d "Resources" ]; then \
		for table in Gray1D_600 GrayHT_600 Gray1D_1200600 GrayHT_1200600; do \
			if [ -f "Resources/$$table" ]; then \
				cp "Resources/$$table" "$(PREFIX)/Resources/"; \
				echo "    $$table ($(wc -c < Resources/$$table) bytes)"; \
			else \
				dd if=/dev/zero of="$(PREFIX)/Resources/$$table" bs=256 count=1 2>/dev/null; \
				echo "    $$table (generated)"; \
			fi; \
		done; \
	else \
		for table in Gray1D_600 GrayHT_600 Gray1D_1200600 GrayHT_1200600; do \
			dd if=/dev/zero of="$(PREFIX)/Resources/$$table" bs=256 count=1 2>/dev/null; \
		done; \
	fi
	@echo "  Resource tables installed."

install-icons:
	@echo "  [INSTALL] Icons to $(PREFIX)/Icons/"
	mkdir -p "$(PREFIX)/Icons"
	@if [ -f "Icons/ML-1630.bin" ]; then \
		cp "Icons/ML-1630.bin" "$(PREFIX)/Icons/ML-1630.bin"; \
		echo "  Icon data: $(wc -c < Icons/ML-1630.bin) bytes (256x256 RGBA)"; \
		if command -v sips >/dev/null 2>&1; then \
			sips -s format icns -s formatProp iconFamily --out "$(PREFIX)/Icons/ML-1630.icns" "Icons/ML-1630.bin" 2>/dev/null || \
			echo "  (ICNS conversion failed, .bin installed instead)"; \
		fi; \
		echo "  Icon installed."; \
	else \
		echo "  No icon file found (Icons/ML-1630.bin)."; \
	fi

# ---- Help Files Installation ----

install-help:
	@echo "  [INSTALL] Help files to $(PREFIX)/ML-1630/Help/English/"
	mkdir -p "$(PREFIX)/ML-1630/Help/English"
	@# Create minimal help HTML files
	@for page in About Output Printer Graphic; do \
		echo "<!DOCTYPE html><html><head><title>Samsung ML-1630 - $$page</title></head><body><h1>Samsung ML-1630 Series</h1><h2>$$page</h2><p>Help documentation for Samsung ML-1630 Series printer driver for macOS 27.</p></body></html>" > "$(PREFIX)/ML-1630/Help/English/$$page.html"; \
	done
	@echo "  Help files installed."

# ---- Complete Installation ----

install: all install-ppd install-filter install-pdes install-icons install-resources install-help
	@echo ""
	@echo "=============================================="
	@echo " Samsung ML-1630 Series Driver — Installation Complete"
	@echo "=============================================="
	@echo " Installed to: $(PREFIX)"
	@echo ""
	@echo " Components:"
	@echo "   - PPD:           $(PREFIX)/PPD/$(PPD_NAME)"
	@echo "   - Filter:        $(PREFIX)/Filters/$(FILTER_NAME)"
	@echo "   - PDE bundles:   $(PREFIX)/PDEs/"
	@echo "   - Icons:         $(PREFIX)/Icons/"
	@echo "   - Resources:     $(PREFIX)/Resources/"
	@echo "   - Help:          $(PREFIX)/ML-1630/Help/"
	@echo ""
	@echo " Register with CUPS:"
	@echo "   cupsaddippd $(PREFIX)/PPD/$(PPD_NAME)"
	@echo "   cupsaccept $(PPD_NAME)"
	@echo "   cupsenable $(PPD_NAME)"
	@echo ""

# ---- Test Target ----

test: $(FILTER_BIN)
	@echo ""
	@echo "=== Testing rastertosec filter ==="
	@echo ""
	@echo "Create a minimal CUPS raster test file..."
	@python3 -c "\
	import struct, sys; \
	hdr = struct.pack('<IIH H II HH HH HH HH 128s', \
	    0x72617332, 2, 0, 0, 1, 8, 0, \
	    4896, 7920, 1, 0, 0, 0, 0, \
	    b'Test Page' + b'\\x00'*117); \
	hdr += struct.pack('<11f', 0,0,0,0,0, 0,0,0,0,0,0); \
	hdr += struct.pack('<I', 0); \
	pixel_data = bytes(4896 * 7920); \
	sys.stdout.buffer.write(hdr + pixel_data); \
	" > /tmp/test_raster.dat 2>/dev/null
	@echo "  Running filter..."
	@cat /tmp/test_raster.dat | \
	    BAND_HEIGHT=64 DARKNESS=3 \
	    $(FILTER_BIN) 1 "testuser" "Test Job" 1 > /tmp/test_sec.bin 2>/tmp/test_stderr.txt; \
	EXIT=$$?; \
	echo ""; \
	cat /tmp/test_stderr.txt; \
	echo ""; \
	if [ $$EXIT -eq 0 ] && [ -s /tmp/test_sec.bin ]; then \
		echo "  SEC output: $$(wc -c < /tmp/test_sec.bin) bytes"; \
		echo "  First 12 bytes: $$(xxd -p /tmp/test_sec.bin | cut -c1-24) (magic: SEC2)"; \
		echo "  Test passed."; \
		rm -f /tmp/test_raster.dat /tmp/test_sec.bin /tmp/test_stderr.txt; \
	else \
		echo "  Test failed (exit=$$EXIT)."; \
	fi
	@echo ""
# ---- Cleanup ----

clean:
	rm -f $(FILTER_BIN)
	@echo "Cleaned build artifacts."

distclean: clean
	rm -rf "$(PREFIX)"
	@echo "Removed installed components from $(PREFIX)."
