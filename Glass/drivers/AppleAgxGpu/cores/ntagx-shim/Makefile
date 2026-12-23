CC ?= cc
CFLAGS ?= -std=c11 -O2 -Wall -Wextra -Werror -Wpedantic

# Sibling seams reused, not reimplemented (see README.md): the pinned
# ioctl/uapi contract and the syncobj semantic state machine. Included via
# relative -I per this task's rule ("you MAY #include the sibling seams'
# headers via relative -I in your Makefile") -- their sources are compiled
# in as-is, never modified.
UAPI_DIR := ../kmd-uapi-core
SYNCOBJ_DIR := ../kmd-syncobj-core
INCLUDES := -I$(UAPI_DIR) -I$(SYNCOBJ_DIR)

.PHONY: all test clean

all: test_ntagx_shim

test_ntagx_shim: ntagx_shim.c test_ntagx_shim.c ntagx_shim.h \
                  $(UAPI_DIR)/kmd_uapi.c $(UAPI_DIR)/kmd_uapi.h \
                  $(SYNCOBJ_DIR)/kmd_syncobj.c $(SYNCOBJ_DIR)/kmd_syncobj.h
	$(CC) $(CFLAGS) $(INCLUDES) ntagx_shim.c test_ntagx_shim.c \
	    $(UAPI_DIR)/kmd_uapi.c $(SYNCOBJ_DIR)/kmd_syncobj.c -o $@

test: test_ntagx_shim
	./test_ntagx_shim

clean:
	rm -f test_ntagx_shim
