CC ?= cc
CFLAGS ?= -std=c11 -O2 -Wall -Wextra -Werror -Wpedantic

.PHONY: all test clean

all: test_kmd_uapi

test_kmd_uapi: kmd_uapi.c test_kmd_uapi.c kmd_uapi.h
	$(CC) $(CFLAGS) kmd_uapi.c test_kmd_uapi.c -o $@

test: test_kmd_uapi
	./test_kmd_uapi

clean:
	rm -f test_kmd_uapi
