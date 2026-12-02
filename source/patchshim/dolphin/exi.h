/* Shim for Swiss's dolphin/exi.h: the game's EXI lock maps onto libogc2's */
#pragma once

#include <ogc/exi.h>

#define EXI_SPEED_16MHZ EXI_SPEED16MHZ
#define EXILock(chan, dev, cb) EXI_Lock((chan), (dev), (cb))
#define EXIUnlock(chan) EXI_Unlock(chan)
