CC ?= cc
CFLAGS ?= -std=c11 -O2 -Wall -Wextra -Werror -Wpedantic

.PHONY: all test clean

all: test_agx_initdata

test_agx_initdata: agx_initdata.c test_agx_initdata.c agx_initdata.h ../agx-cmdstream-core/agx_cmdstream.c ../agx-cmdstream-core/agx_cmdstream.h
	$(CC) $(CFLAGS) agx_initdata.c ../agx-cmdstream-core/agx_cmdstream.c test_agx_initdata.c -o $@

test: test_agx_initdata
	./test_agx_initdata

clean:
	rm -f test_agx_initdata
