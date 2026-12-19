CC ?= cc
CFLAGS ?= -std=c11 -O2 -Wall -Wextra -Werror -Wpedantic

.PHONY: all test clean

all: test_agx_uat

test_agx_uat: agx_uat.c test_agx_uat.c agx_uat.h
	$(CC) $(CFLAGS) agx_uat.c test_agx_uat.c -o $@

test: test_agx_uat
	./test_agx_uat

clean:
	rm -f test_agx_uat
