# SPDX-License-Identifier: MIT
CC ?= cc
CFLAGS ?= -std=c11 -O2 -Wall -Wextra -Werror -Wpedantic

.PHONY: all test clean

all: test_agx_time

test_agx_time: agx_time.c agx_time.h test_agx_time.c
	$(CC) $(CFLAGS) agx_time.c test_agx_time.c -o $@

test: test_agx_time
	./test_agx_time

clean:
	rm -f test_agx_time
