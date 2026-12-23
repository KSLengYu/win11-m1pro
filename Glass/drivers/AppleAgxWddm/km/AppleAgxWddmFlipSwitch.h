/* SPDX-License-Identifier: MIT */
#ifndef APPLE_AGX_WDDM_FLIP_SWITCH_H
#define APPLE_AGX_WDDM_FLIP_SWITCH_H

/*
 * The flip-drop switch (178-flipswitch).
 *
 * Item (g), 178-flips, made SetVidPnSourceAddress, its MPO revisions and the
 * plane-off drop a flip for a state the driver made itself and report its
 * owed completion from the vsync worker (AppleAgxWddmDisplay.c, the
 * AgxwDisplayFlipDrop helpers). The fresh reader found D2 to D5 in that code.
 * The coordinator's ruling: "for boot 178 the drop behaviour is switched OFF
 * and the flip path answers as it did at a254ea6f; (g) is finished on the
 * boot 2 track with D2 to D5 fixed and its interleavings reviewed."
 *
 * 0 (the default, and what build-package.py and the kernel check compile:
 * build-macos.sh under env -i passes no define for it): every hook of (g) is
 * its a254ea6f form, the drop helpers are not compiled, the drop lock and the
 * latch clears are never taken, and AgxwFlipDropsV1 is never written. The
 * adapter keeps the drop fields (AppleAgxWddm.h), all zero, so no offset
 * moves. 1: (g) as merged (11ded4e5, 2a07aefb), the boot 2 track's build.
 * The host harness builds both (integration/j813-paging-model/flips.py).
 */
#ifndef AGXW_FLIP_DROPS_ENABLED
#define AGXW_FLIP_DROPS_ENABLED 0
#endif
#if AGXW_FLIP_DROPS_ENABLED != 0 && AGXW_FLIP_DROPS_ENABLED != 1
#error "AGXW_FLIP_DROPS_ENABLED must be 0 or 1"
#endif

#endif /* APPLE_AGX_WDDM_FLIP_SWITCH_H */
