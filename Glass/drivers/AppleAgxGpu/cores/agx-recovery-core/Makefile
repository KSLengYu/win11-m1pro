# SPDX-License-Identifier: MIT
CC ?= cc
CFLAGS ?= -std=c11 -O2 -Wall -Wextra -Werror -Wpedantic -Wconversion

.PHONY: all test sanitize static clean

all: test_agx_recovery

test_agx_recovery: agx_recovery.c test_agx_recovery.c agx_recovery.h
	$(CC) $(CFLAGS) agx_recovery.c test_agx_recovery.c -o $@

test: test_agx_recovery
	./test_agx_recovery

sanitize:
	$(CC) -std=c11 -O1 -g -Wall -Wextra -Werror -Wpedantic -Wconversion \
		-fsanitize=address,undefined -fno-omit-frame-pointer \
		agx_recovery.c test_agx_recovery.c -o test_agx_recovery_sanitize
	./test_agx_recovery_sanitize

static:
	$(CC) -std=c11 -Wall -Wextra -Werror -Wpedantic -Wconversion -fsyntax-only \
		agx_recovery.c test_agx_recovery.c
	clang --analyze -std=c11 -Wall -Wextra -Werror -Wpedantic \
		agx_recovery.c test_agx_recovery.c

clean:
	rm -f test_agx_recovery test_agx_recovery_sanitize *.plist
	rm -rf test_agx_recovery_sanitize.dSYM
