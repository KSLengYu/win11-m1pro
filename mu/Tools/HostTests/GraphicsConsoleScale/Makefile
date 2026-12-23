# Host test of GraphicsConsoleDxe's portable HiDPI glyph scaling, 80x25 clamp,
# nearest-neighbor pixel replication, and scaled cursor XOR core.
# usage: make && ./graphics_console_scale_test

MU ?= ../../..
DRV := $(MU)/Silicon/Apple/AppleSiliconPkg/Override/MdeModulePkg/Universal/Console/GraphicsConsoleDxe
CFLAGS := -std=gnu11 -O1 -g -Wall -Wextra -Werror -DGRAPHICS_CONSOLE_SCALE_HOST_TEST -fsanitize=address,undefined -fno-sanitize-recover=all -I$(DRV)

graphics_console_scale_test: graphics_console_scale_test.c $(DRV)/GraphicsConsoleScaleCore.c $(DRV)/GraphicsConsoleScaleCore.h
	cc $(CFLAGS) -o $@ graphics_console_scale_test.c $(DRV)/GraphicsConsoleScaleCore.c

clean:
	rm -rf graphics_console_scale_test graphics_console_scale_test.dSYM
