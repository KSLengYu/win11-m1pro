# Host test of AppleMtpHidDxe's portable DockChannel/MTP framing, HID-to-UEFI
# SimpleTextInputEx keyboard translation, repeat/queue behavior, key-notify
# matching, and 'MTPH' preboot handoff CRC32 ABI.
# usage: make && ./mtp_conin_test

MU ?= ../../..
DRV := $(MU)/Silicon/Apple/AppleSiliconPkg/Drivers/AppleMtpHidDxe
CFLAGS := -std=gnu11 -O1 -g -Wall -Wextra -Werror -DAPPLE_MTP_CONIN_HOST_TEST -fsanitize=address,undefined -fno-sanitize-recover=all -I$(DRV)

mtp_conin_test: mtp_conin_test.c $(DRV)/AppleMtpConInCore.c $(DRV)/AppleMtpConInCore.h
	cc $(CFLAGS) -o $@ mtp_conin_test.c $(DRV)/AppleMtpConInCore.c

clean:
	rm -rf mtp_conin_test mtp_conin_test.dSYM
