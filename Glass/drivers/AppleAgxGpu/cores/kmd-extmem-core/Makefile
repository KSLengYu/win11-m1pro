CC ?= cc
CFLAGS ?= -std=c11 -O2 -Wall -Wextra -Werror -Wpedantic

.PHONY: all test clean

all: test_kmd_extmem

test_kmd_extmem: kmd_extmem.c test_kmd_extmem.c kmd_extmem.h
	$(CC) $(CFLAGS) kmd_extmem.c test_kmd_extmem.c -o $@

test: test_kmd_extmem
	./test_kmd_extmem

clean:
	rm -f test_kmd_extmem
