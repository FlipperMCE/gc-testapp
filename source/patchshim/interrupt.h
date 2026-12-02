/* Shim for Swiss's base/interrupt.h, implemented in mmce_patch.c */
#pragma once

#include "dolphin/os.h"

OSInterruptHandler set_interrupt_handler(OSInterrupt interrupt, OSInterruptHandler handler);
OSInterruptMask mask_interrupts(OSInterruptMask mask);
OSInterruptMask unmask_interrupts(OSInterruptMask mask);
