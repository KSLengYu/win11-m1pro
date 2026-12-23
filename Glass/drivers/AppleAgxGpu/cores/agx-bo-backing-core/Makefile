# SPDX-License-Identifier: MIT
CC ?= cc
CFLAGS ?= -std=c11 -O2 -Wall -Wextra -Werror -Wpedantic -Wconversion

.PHONY: all test clean

all: test_agx_bo_backing

test_agx_bo_backing: agx_bo_backing.c agx_bo_backing.h test_agx_bo_backing.c
	$(CC) $(CFLAGS) agx_bo_backing.c test_agx_bo_backing.c -o $@

test: test_agx_bo_backing
	./test_agx_bo_backing

clean:
	rm -f test_agx_bo_backing
