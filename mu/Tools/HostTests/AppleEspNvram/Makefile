# Host test of AppleEspNvramDxe's portable dual-slot CRC32-verified UEFI NVRAM
# serialization, attribute filtering (preserving volatile phase indicators and
# excluding MemoryTypeInformation), canonical ordering, and corruption recovery.
# usage: make && ./apple_esp_nvram_test

MU ?= ../../..
DRV := $(MU)/Silicon/Apple/AppleSiliconPkg/Drivers/AppleEspNvramDxe
CFLAGS := -std=gnu11 -O1 -g -Wall -Wextra -Werror -DAPPLE_ESP_NVRAM_HOST_TEST -fsanitize=address,undefined -fno-sanitize-recover=all -I$(DRV)

apple_esp_nvram_test: apple_esp_nvram_test.c $(DRV)/AppleEspNvramCore.c $(DRV)/AppleEspNvramCore.h
	cc $(CFLAGS) -o $@ apple_esp_nvram_test.c $(DRV)/AppleEspNvramCore.c

clean:
	rm -rf apple_esp_nvram_test apple_esp_nvram_test.dSYM
