CC ?= cc
CFLAGS ?= -std=c11 -O2 -Wall -Wextra -Werror -Wpedantic

.PHONY: all test clean

all: test_kmd_syncobj

test_kmd_syncobj: kmd_syncobj.c test_kmd_syncobj.c kmd_syncobj.h
	$(CC) $(CFLAGS) kmd_syncobj.c test_kmd_syncobj.c -o $@

test: test_kmd_syncobj
	./test_kmd_syncobj

clean:
	rm -f test_kmd_syncobj
