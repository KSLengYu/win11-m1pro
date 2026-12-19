# SPDX-License-Identifier: MIT
CC ?= cc
CFLAGS ?= -std=c11 -O2 -Wall -Wextra -Werror -Wpedantic

.PHONY: all test clean

all: test_agx_resource

test_agx_resource: agx_resource.c test_agx_resource.c agx_resource.h
	$(CC) $(CFLAGS) agx_resource.c test_agx_resource.c -o $@

test: test_agx_resource
	./test_agx_resource

clean:
	rm -f test_agx_resource
	rm -rf test_agx_resource.dSYM
