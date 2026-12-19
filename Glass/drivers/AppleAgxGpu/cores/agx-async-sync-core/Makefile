CC ?= cc
CFLAGS ?= -std=c11 -O2 -Wall -Wextra -Werror -Wpedantic

.PHONY: all test sanitize static clean

all: test_agx_async_sync

test_agx_async_sync: agx_async_sync.c test_agx_async_sync.c agx_async_sync.h
	$(CC) $(CFLAGS) agx_async_sync.c test_agx_async_sync.c -o $@

test: test_agx_async_sync
	./test_agx_async_sync

sanitize:
	$(CC) -std=c11 -O1 -g -Wall -Wextra -Werror -Wpedantic \
		-fsanitize=address,undefined -fno-omit-frame-pointer \
		agx_async_sync.c test_agx_async_sync.c -o test_agx_async_sync_sanitize
	./test_agx_async_sync_sanitize

static:
	$(CC) -std=c11 -Wall -Wextra -Werror -Wpedantic -fsyntax-only \
		agx_async_sync.c test_agx_async_sync.c
	clang --analyze -std=c11 -Wall -Wextra -Werror -Wpedantic \
		agx_async_sync.c test_agx_async_sync.c

clean:
	rm -f test_agx_async_sync test_agx_async_sync_sanitize *.plist
