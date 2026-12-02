/* Shim for Swiss's cube/patches/base/common.h: just what the MMCE patch uses,
 * mapped onto libogc2 so the patch source compiles unchanged in the test app. */
#pragma once

#include <stdbool.h>
#include <stdint.h>
#include <gctypes.h>
#include <ogc/machine/processor.h>

#ifndef MIN
#define MIN(x, y) ((x) < (y) ? (x) : (y))
#endif

/* Processor interface registers (SP2 ready line) */
#define PI ((volatile u32 *)0xCC003000)

/* Swiss's reserved-area variables, set up by mmce_patch.c */
extern char VAR_EXI_SLOT[1];
extern char VAR_EXI_CPR[2];
extern char VAR_EXI_REGS[4];
extern char VAR_SECTOR_BUF[0x200];

#define disable_interrupts() ({ u32 _level; _CPU_ISR_Disable(_level); _level; })
#define restore_interrupts(level) _CPU_ISR_Restore(level)
