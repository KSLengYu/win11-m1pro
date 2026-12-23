# SPDX-License-Identifier: MIT
CC ?= cc
CFLAGS ?= -std=c11 -O2 -Wall -Wextra -Werror -Wpedantic -Wconversion
RTKIT = ../../../AppleRtkit

.PHONY: all test clean

all: test_agx_rtkit_transport

test_agx_rtkit_transport: agx_rtkit_transport.c agx_rtkit_transport.h \
		test_agx_rtkit_transport.c $(RTKIT)/AppleAscCore.c \
		$(RTKIT)/AppleRtkitCore.c $(RTKIT)/AppleRtkitRuntimeCore.c
	$(CC) $(CFLAGS) agx_rtkit_transport.c test_agx_rtkit_transport.c \
		$(RTKIT)/AppleAscCore.c $(RTKIT)/AppleRtkitCore.c \
		$(RTKIT)/AppleRtkitRuntimeCore.c -o $@

test: test_agx_rtkit_transport
	./test_agx_rtkit_transport

clean:
	rm -f test_agx_rtkit_transport
