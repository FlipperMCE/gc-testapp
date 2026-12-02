#pragma once

#include <gctypes.h>

/* Swiss's in-game MMCE patch, run on libogc2 (see mmce_patch.c) */

enum { PATCH_OK, PATCH_REFUSED, PATCH_STALLED };

/* Point the patch at an EXI channel (device 0) and clock */
bool patch_begin(s32 chn, s32 speed);
/* Stop it and give libogc2 its interrupt handlers back */
void patch_end(void);
/* The channel's EXI status register (interrupt masks and flags) */
u32 patch_csr(void);

/*
 * Read length bytes starting pos bytes into the sector lba, the way Swiss's
 * frag layer does. Blocks until done; a request without progress for 2 s is
 * reported with the patch's state, reset and returned as PATCH_STALLED.
 */
int patch_read(void *dst, u32 lba, u32 pos, u32 length, u32 *us);

extern u32 patch_stall_us; /* a request without progress for this long is a stall */
