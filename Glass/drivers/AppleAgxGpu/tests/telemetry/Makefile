# SPDX-License-Identifier: MIT
CC ?= cc
CFLAGS ?= -std=c11 -Wall -Wextra -Werror -O2
DRIVER := ../../src/driver

.PHONY: test clean

test: test_apple_agx_gpu_telemetry
	./test_apple_agx_gpu_telemetry

test_apple_agx_gpu_telemetry: test_apple_agx_gpu_telemetry.c $(DRIVER)/AppleAgxGpuTelemetry.h
	$(CC) $(CFLAGS) -I$(DRIVER) -o $@ test_apple_agx_gpu_telemetry.c

clean:
	rm -f test_apple_agx_gpu_telemetry
