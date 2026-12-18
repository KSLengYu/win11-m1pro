# Host test of the D1 AHCI handshake parser and board table
# (AppleSiliconPkg CarrierAhciHandshake.h), the code CarrierAhciDxe runs on
# /chosen/aura,windows-ahci-v1, and of the J804 wrapper J804AhciHandshake.h.
# No inputs, no private data.
# usage: make && ./ahci_handshake_test

MU ?= ../../..
SHARED := $(MU)/Silicon/Apple/AppleSiliconPkg/Include
J804 := $(MU)/Platform/MacBookPro2026Pkg/Include
CFLAGS := -std=gnu11 -O1 -g -Wall -Wextra -Werror -fsanitize=address,undefined -Ishim -I$(SHARED) -I$(J804)
ahci_handshake_test: ahci_handshake_test.c $(SHARED)/CarrierAhciHandshake.h $(J804)/J804AhciHandshake.h $(J804)/J804Windows.h
	cc $(CFLAGS) -o $@ ahci_handshake_test.c
clean:
	rm -f ahci_handshake_test
