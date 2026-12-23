# SPDX-License-Identifier: MIT
#
# Paths below point at ../../cores/<seam>/ -- this driver's own self-contained
# copy of the seams it wraps (drivers/AppleAgxGpu/cores/, see
# ../driver/agxkmd.h's header comment). Originally (WindowsASi/gpu/agxkmd/)
# these were -I../../../../src/<seam> reaching a repo-root src/; only the
# path depth changed for this repo's layout, never the seam sources.
CC ?= cc
CFLAGS ?= -std=c11 -O2 -Wall -Wextra -Werror -Wpedantic
INCLUDES = -I../../cores/kmd-uapi-core -I../../cores/kmd-syncobj-core \
           -I../../cores/agx-uat-core -I../../cores/agx-cmdstream-core \
           -I../../cores/agx-async-sync-core

SRCS = agxkmd_objtable.c agxkmd_validate.c agxkmd_dispatch.c agxkmd_t6020_params.c \
       test_agxkmd_portable.c \
       ../../cores/kmd-uapi-core/kmd_uapi.c \
       ../../cores/agx-uat-core/agx_uat.c
HDRS = agxkmd_objtable.h agxkmd_validate.h agxkmd_dispatch.h agxkmd_t6020_params.h

.PHONY: all test sanitize static clean

all: test_agxkmd_portable test_agxkmd_async_submit

test_agxkmd_portable: $(SRCS) $(HDRS)
	$(CC) $(CFLAGS) $(INCLUDES) $(SRCS) -o $@

test_agxkmd_async_submit: agxkmd_async_submit.c agxkmd_async_submit.h \
		test_agxkmd_async_submit.c \
		../../cores/agx-async-sync-core/agx_async_sync.c \
		../../cores/kmd-syncobj-core/kmd_syncobj.c
	$(CC) $(CFLAGS) $(INCLUDES) agxkmd_async_submit.c \
		test_agxkmd_async_submit.c \
		../../cores/agx-async-sync-core/agx_async_sync.c \
		../../cores/kmd-syncobj-core/kmd_syncobj.c -o $@

test: test_agxkmd_portable test_agxkmd_async_submit
	./test_agxkmd_portable
	./test_agxkmd_async_submit

sanitize:
	$(CC) -std=c11 -O1 -g -Wall -Wextra -Werror -Wpedantic \
		-fsanitize=address,undefined -fno-omit-frame-pointer $(INCLUDES) \
		agxkmd_async_submit.c test_agxkmd_async_submit.c \
		../../cores/agx-async-sync-core/agx_async_sync.c \
		../../cores/kmd-syncobj-core/kmd_syncobj.c \
		-o test_agxkmd_async_submit_sanitize
	./test_agxkmd_async_submit_sanitize

static:
	$(CC) -std=c11 -Wall -Wextra -Werror -Wpedantic $(INCLUDES) \
		-fsyntax-only agxkmd_async_submit.c test_agxkmd_async_submit.c \
		../../cores/agx-async-sync-core/agx_async_sync.c \
		../../cores/kmd-syncobj-core/kmd_syncobj.c
	clang --analyze -std=c11 -Wall -Wextra -Werror -Wpedantic $(INCLUDES) \
		agxkmd_async_submit.c test_agxkmd_async_submit.c \
		../../cores/agx-async-sync-core/agx_async_sync.c \
		../../cores/kmd-syncobj-core/kmd_syncobj.c

clean:
	rm -f test_agxkmd_portable test_agxkmd_async_submit \
		test_agxkmd_async_submit_sanitize *.plist
	rm -rf test_agxkmd_async_submit_sanitize.dSYM
