# SPDX-License-Identifier: MIT
CC ?= cc
CFLAGS ?= -std=c11 -O2 -Wall -Wextra -Werror -Wpedantic

.PHONY: all test clean

all: test_agx_dsd

test_agx_dsd: agx_dsd.c agx_dsd.h test_agx_dsd.c
	$(CC) $(CFLAGS) agx_dsd.c test_agx_dsd.c -o $@

test: test_agx_dsd
	./test_agx_dsd

clean:
	rm -f test_agx_dsd
