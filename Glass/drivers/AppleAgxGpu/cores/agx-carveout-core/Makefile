# SPDX-License-Identifier: MIT
CC ?= cc
CFLAGS ?= -std=c11 -O2 -Wall -Wextra -Werror -Wpedantic -Wconversion

.PHONY: all test sanitize static clean

all: test_agx_carveout

test_agx_carveout: agx_carveout.c test_agx_carveout.c agx_carveout.h
	$(CC) $(CFLAGS) agx_carveout.c test_agx_carveout.c -o $@

test: test_agx_carveout
	./test_agx_carveout

sanitize:
	$(CC) -std=c11 -O1 -g -Wall -Wextra -Werror -Wpedantic -Wconversion \
		-fsanitize=address,undefined -fno-omit-frame-pointer \
		agx_carveout.c test_agx_carveout.c -o test_agx_carveout_sanitize
	./test_agx_carveout_sanitize

static:
	$(CC) -std=c11 -Wall -Wextra -Werror -Wpedantic -Wconversion -fsyntax-only \
		agx_carveout.c test_agx_carveout.c
	clang --analyze -std=c11 -Wall -Wextra -Werror -Wpedantic \
		agx_carveout.c test_agx_carveout.c

clean:
	rm -f test_agx_carveout test_agx_carveout_sanitize *.plist
	rm -rf test_agx_carveout_sanitize.dSYM
