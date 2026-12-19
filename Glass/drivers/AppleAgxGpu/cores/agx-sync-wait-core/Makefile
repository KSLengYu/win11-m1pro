CC ?= cc
CFLAGS ?= -std=c11 -O2 -Wall -Wextra -Werror -Wpedantic

.PHONY: all test clean

all: test_agx_sync_wait

test_agx_sync_wait: agx_sync_wait.c agx_sync_wait.h test_agx_sync_wait.c
	$(CC) $(CFLAGS) agx_sync_wait.c test_agx_sync_wait.c -o $@

test: test_agx_sync_wait
	./test_agx_sync_wait

clean:
	rm -f test_agx_sync_wait
