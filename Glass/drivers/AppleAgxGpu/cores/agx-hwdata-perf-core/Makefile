# SPDX-License-Identifier: MIT
CC ?= cc
CFLAGS ?= -std=c11 -O2 -Wall -Wextra -Werror -Wpedantic -Wconversion

.PHONY: all test sanitize static clean

all: test_agx_hwdata_perf

test_agx_hwdata_perf: agx_hwdata_perf.c test_agx_hwdata_perf.c agx_hwdata_perf.h
	$(CC) $(CFLAGS) agx_hwdata_perf.c test_agx_hwdata_perf.c -o $@

test: test_agx_hwdata_perf
	./test_agx_hwdata_perf

sanitize:
	$(CC) -std=c11 -O1 -g -Wall -Wextra -Werror -Wpedantic -Wconversion \
		-fsanitize=address,undefined -fno-omit-frame-pointer \
		agx_hwdata_perf.c test_agx_hwdata_perf.c \
		-o test_agx_hwdata_perf_sanitize
	./test_agx_hwdata_perf_sanitize

static:
	$(CC) -std=c11 -Wall -Wextra -Werror -Wpedantic -Wconversion -fsyntax-only \
		agx_hwdata_perf.c test_agx_hwdata_perf.c
	clang --analyze -std=c11 -Wall -Wextra -Werror -Wpedantic \
		agx_hwdata_perf.c test_agx_hwdata_perf.c

clean:
	rm -f test_agx_hwdata_perf test_agx_hwdata_perf_sanitize *.plist
	rm -rf test_agx_hwdata_perf_sanitize.dSYM
