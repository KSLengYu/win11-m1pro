CC ?= cc
CFLAGS ?= -std=c11 -O2 -Wall -Wextra -Werror -Wpedantic

.PHONY: all test clean

all: test_apple_pmgr

test_apple_pmgr: apple_pmgr.c test_apple_pmgr.c apple_pmgr.h
	$(CC) $(CFLAGS) apple_pmgr.c test_apple_pmgr.c -o $@

test: test_apple_pmgr
	./test_apple_pmgr

clean:
	rm -f test_apple_pmgr
