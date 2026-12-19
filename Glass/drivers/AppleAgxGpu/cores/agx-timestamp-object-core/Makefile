# SPDX-License-Identifier: MIT
CC ?= cc
CFLAGS ?= -std=c11 -O2 -Wall -Wextra -Werror -Wpedantic
SANITIZER_FLAGS ?= -O1 -g -fsanitize=address,undefined -fno-omit-frame-pointer

.PHONY: all test sanitizer analyze clean

all: test_agx_timestamp_object test_agx_timestamp_platform

test_agx_timestamp_object: agx_timestamp_object.c agx_timestamp_object.h test_agx_timestamp_object.c
	$(CC) $(CFLAGS) agx_timestamp_object.c test_agx_timestamp_object.c -o $@

test_agx_timestamp_platform: agx_timestamp_object.c agx_timestamp_object.h agx_timestamp_platform.c agx_timestamp_platform.h test_agx_timestamp_platform.c
	$(CC) $(CFLAGS) agx_timestamp_object.c agx_timestamp_platform.c test_agx_timestamp_platform.c -o $@

test: test_agx_timestamp_object test_agx_timestamp_platform
	./test_agx_timestamp_object
	./test_agx_timestamp_platform

sanitizer:
	$(CC) $(CFLAGS) $(SANITIZER_FLAGS) agx_timestamp_object.c test_agx_timestamp_object.c -o test_agx_timestamp_object_san
	./test_agx_timestamp_object_san
	$(CC) $(CFLAGS) $(SANITIZER_FLAGS) agx_timestamp_object.c agx_timestamp_platform.c test_agx_timestamp_platform.c -o test_agx_timestamp_platform_san
	./test_agx_timestamp_platform_san

analyze:
	$(CC) --analyze -std=c11 -Wall -Wextra -Wpedantic agx_timestamp_object.c -o /dev/null
	$(CC) --analyze -std=c11 -Wall -Wextra -Wpedantic test_agx_timestamp_object.c -o /dev/null
	$(CC) --analyze -std=c11 -Wall -Wextra -Wpedantic agx_timestamp_platform.c -o /dev/null
	$(CC) --analyze -std=c11 -Wall -Wextra -Wpedantic test_agx_timestamp_platform.c -o /dev/null

clean:
	rm -f test_agx_timestamp_object test_agx_timestamp_object_san \
		test_agx_timestamp_platform test_agx_timestamp_platform_san *.plist
