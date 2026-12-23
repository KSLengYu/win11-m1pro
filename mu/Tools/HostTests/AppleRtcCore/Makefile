# Host test of VirtualRealTimeClockLib's portable Apple SPMI PMU RTC protocol,
# 6-byte (1/32768 s signed 48-bit) and 8-byte (Baku whole-second) offset math,
# Gregorian calendar conversion, and monotonic counter advancement.
# usage: make && ./apple_rtc_core_test

MU ?= ../../..
LIB := $(MU)/Silicon/Apple/AppleSiliconPkg/Library/VirtualRealTimeClockLib
CFLAGS := -std=gnu11 -O1 -g -Wall -Wextra -Werror -DAPPLE_RTC_CORE_HOST_TEST -fsanitize=address,undefined -fno-sanitize-recover=all -I$(LIB)

apple_rtc_core_test: apple_rtc_core_test.c $(LIB)/AppleRtcCore.c $(LIB)/AppleRtcCore.h
	cc $(CFLAGS) -o $@ apple_rtc_core_test.c $(LIB)/AppleRtcCore.c

clean:
	rm -rf apple_rtc_core_test apple_rtc_core_test.dSYM
