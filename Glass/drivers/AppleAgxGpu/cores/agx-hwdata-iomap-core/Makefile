# SPDX-License-Identifier: MIT
CC ?= cc
CFLAGS ?= -std=c11 -O2 -Wall -Wextra -Werror -Wpedantic -Wconversion

.PHONY: all test sanitize static clean

all: test_agx_hwdata_iomap

test_agx_hwdata_iomap: agx_hwdata_iomap.c test_agx_hwdata_iomap.c agx_hwdata_iomap.h
	$(CC) $(CFLAGS) agx_hwdata_iomap.c test_agx_hwdata_iomap.c -o $@

test: test_agx_hwdata_iomap
	./test_agx_hwdata_iomap

sanitize:
	$(CC) -std=c11 -O1 -g -Wall -Wextra -Werror -Wpedantic -Wconversion \
		-fsanitize=address,undefined -fno-omit-frame-pointer \
		agx_hwdata_iomap.c test_agx_hwdata_iomap.c \
		-o test_agx_hwdata_iomap_sanitize
	./test_agx_hwdata_iomap_sanitize

static:
	$(CC) -std=c11 -Wall -Wextra -Werror -Wpedantic -Wconversion -fsyntax-only \
		agx_hwdata_iomap.c test_agx_hwdata_iomap.c
	clang --analyze -std=c11 -Wall -Wextra -Werror -Wpedantic \
		agx_hwdata_iomap.c test_agx_hwdata_iomap.c

clean:
	rm -f test_agx_hwdata_iomap test_agx_hwdata_iomap_sanitize *.plist
	rm -rf test_agx_hwdata_iomap_sanitize.dSYM
