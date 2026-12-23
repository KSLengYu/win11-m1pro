# SPDX-License-Identifier: MIT
CC ?= cc
CFLAGS ?= -std=c11 -O2 -Wall -Wextra -Werror -Wpedantic -Wconversion

.PHONY: all test sanitize static clean

all: test_agx_start_guard

test_agx_start_guard: agx_start_guard.c test_agx_start_guard.c agx_start_guard.h
	$(CC) $(CFLAGS) agx_start_guard.c test_agx_start_guard.c -o $@

test: test_agx_start_guard
	./test_agx_start_guard

sanitize:
	$(CC) -std=c11 -O1 -g -Wall -Wextra -Werror -Wpedantic -Wconversion \
		-fsanitize=address,undefined -fno-omit-frame-pointer \
		agx_start_guard.c test_agx_start_guard.c -o test_agx_start_guard_sanitize
	./test_agx_start_guard_sanitize

static:
	$(CC) -std=c11 -Wall -Wextra -Werror -Wpedantic -Wconversion -fsyntax-only \
		agx_start_guard.c test_agx_start_guard.c
	clang --analyze -std=c11 -Wall -Wextra -Werror -Wpedantic \
		agx_start_guard.c test_agx_start_guard.c

clean:
	rm -f test_agx_start_guard test_agx_start_guard_sanitize *.plist
	rm -rf test_agx_start_guard_sanitize.dSYM
