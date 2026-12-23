# SPDX-License-Identifier: MIT
#
# agxkmd.sys skeleton -- see README.md "Build reality" before expecting this
# to produce a .sys file. It does not, and cannot, on this host.
#
# `make test` builds and runs ONLY the portable, host-compilable slice of
# the driver (src/portable/): ioctl argument validation, the
# device -> VM -> BO -> queue object-table bookkeeping, and the
# IoControlCode <-> ioctl-id dispatch decode. That is genuinely all the
# *logic* in this skeleton that has no WDK or hardware dependency.
#
# `make` alone does NOT attempt to build src/driver/ -- those files require
# <ntddk.h>/<wdf.h> (the Windows Driver Kit) and an ARM64 MSVC/clang-cl
# toolchain, neither of which exists on this machine. There is no target
# here that pretends otherwise; see NEEDS-HARDWARE.md and README.md
# "Build reality" for what a real build and a real test would require.

.PHONY: all test clean

all: test

test:
	$(MAKE) -C src/portable test

clean:
	$(MAKE) -C src/portable clean
