# Host test of AppleUsbTypeCBringupDxe's portable xHCI ExitBootServices quiesce
# sequence (AppleXhciQuiesceCore.{h,c}), verifying halt + HCRST + CNR wait +
# IMAN/USBSTS clearing while keeping DWC3 core registers (>= 0xC000) untouched.
# usage: make && ./apple_usb_boot_test

MU ?= ../../..
DRV := $(MU)/Silicon/Apple/AppleSiliconPkg/Drivers/AppleUsbTypeCBringupDxe
CFLAGS := -std=gnu11 -O1 -g -Wall -Wextra -Werror -DAPPLE_USB_BOOT_HOST_TEST -fsanitize=address,undefined -fno-sanitize-recover=all -I$(DRV)

apple_usb_boot_test: apple_usb_boot_test.c $(DRV)/AppleXhciQuiesceCore.c $(DRV)/AppleXhciQuiesceCore.h
	cc $(CFLAGS) -o $@ apple_usb_boot_test.c $(DRV)/AppleXhciQuiesceCore.c

clean:
	rm -rf apple_usb_boot_test apple_usb_boot_test.dSYM
