# USB Transport Investigation & Resolution — Samsung ML-1630 on macOS 27

## Summary (Resolved in v3.1.0)

Earlier revisions of this project implemented a custom USB transport (`samsungusb.c` and direct IOKit calls in `rastertosec.c`) that called `IOConnectCallMethod()` directly on `IOUSBHostDevice` / `IOUSBInterface` handles and hit `kIOReturnNoDevice` (`0xE00002C2`).

**This limitation is now resolved:** the custom USB transport has been removed, and the driver uses **CUPS's built-in `usb://` backend**, which natively enumerates and prints to the Samsung ML-1630 over standard USB Printer Class (Interface Class 7) on macOS 27.

---

## Root Cause of the Previous `0xE00002C2` Failures

1. **Direct `IOConnectCallMethod` on `IOUSBHostDevice` is not the public macOS USB API**:
   - Calling raw kernel selector numbers (`1`, `3`, `4`) via `IOConnectCallMethod` on an `IOServiceOpen` handle bypasses Apple's `IOUSBDeviceInterface` / `IOUSBInterfaceInterface` plugin layer and does not claim the USB interface or open bulk pipes.
   - `IOServiceWrite` was never a standard macOS IOKit USB API.
2. **CUPS filters must not write directly to USB**:
   - In CUPS architecture, raster filters read `application/vnd.cups-raster` from `stdin` (or `argv[6]`) and write printer-language bytes (PJL + QPDL v2) to **`stdout`**.
   - CUPS's `usb` backend handles USB discovery, power management/wake, interface claiming, bulk OUT transfers, and error recovery automatically.
3. **macOS CUPS natively detects the ML-1630**:
   Running `lpinfo -v` on macOS 27.2.1 (ARM64) directly enumerates the printer:
   ```
   direct usb://Samsung/ML-1630%20Series?serial=<SERIAL>
   ```

---

## Current Setup

1. Install the driver (`sudo make install` or via the `.pkg` installer).
2. Register the queue with CUPS's native `usb://` backend:
   ```bash
   make add-printer
   ```
3. To inspect USB enumeration separately, run the diagnostic tool:
   ```bash
   /Library/Printers/SamsungDriverMacO27Port/bin/check_usb
   ```
