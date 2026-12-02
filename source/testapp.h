#pragma once

#include <gccore.h>

#define SECTOR 512

extern s32 target; /* EXI channel under test: 0 = slot A, 1 = slot B, 2 = SP2 */
extern s32 speed;  /* EXI clock for the SD Gecko tests */
extern s32 gecko;  /* USB Gecko channel, -1 = none */
const char *slot_name(s32 chn);

#define N_LBAS 6
extern const u32 test_lbas[N_LBAS];

/*
 * Reference data, read through the SD Gecko with the CRC-checked libogc2
 * driver. MMCE reads the same raw microSD sectors, so both must match.
 */
#define REF_LBA     0x40000u
#define REF_SECTORS 256u
extern u8 test_ref[N_LBAS][SECTOR];
extern bool test_ref_valid[N_LBAS];
extern u8 *ref_region; /* REF_SECTORS sectors from REF_LBA */
extern bool ref_region_valid;

/* MMCE (FlipperMCE in memory card mode) answers in the target slot */
bool wait_for_mmce(u32 seconds);
/* gekkoboot's MMCE driver and Swiss's in-game patch; prints @@RIG RESULT lines */
void mmce_tests(void);
