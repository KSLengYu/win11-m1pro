CC ?= cc
CFLAGS ?= -std=c11 -O2 -Wall -Wextra -Werror -Wpedantic

.PHONY: all test clean

all: test_agx_genxml_pack

test_agx_genxml_pack: agx_genxml_pack.c test_agx_genxml_pack.c agx_genxml_pack.h
	$(CC) $(CFLAGS) agx_genxml_pack.c test_agx_genxml_pack.c -o $@

test: test_agx_genxml_pack
	./test_agx_genxml_pack

clean:
	rm -f test_agx_genxml_pack
