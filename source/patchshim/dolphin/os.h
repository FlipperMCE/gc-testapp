/* Shim for Swiss's dolphin/os.h: alarms, ticks, interrupts, caches */
#pragma once

#include <gctypes.h>
#include <ogc/cache.h>
#include <ogc/irq.h>
#include <ogc/system.h>
#include <ogc/timesupp.h>

#define OS_BASE_UNCACHED 0xC0000000
#define OS_TIMER_CLOCK   (TB_TIMER_CLOCK * 1000u) /* ticks per second */

typedef u32 OSTick;
typedef s64 OSTime;

static inline OSTick OSGetTick(void) { return (OSTick)gettick(); }
#define OSMillisecondsToTicks(msec) ((msec) * (OS_TIMER_CLOCK / 1000))
#define OSMicrosecondsToTicks(usec) (((usec) * (OS_TIMER_CLOCK / 125000)) / 8)

typedef struct OSContext OSContext; /* never dereferenced by the patch */

typedef struct OSAlarm OSAlarm;
typedef void (*OSAlarmHandler)(OSAlarm *alarm, OSContext *context);
struct OSAlarm {
    OSAlarmHandler handler;
    syswd_t wd;
    bool created;
};
void OSSetAlarm(OSAlarm *alarm, OSTime tick, OSAlarmHandler handler);
void OSCancelAlarm(OSAlarm *alarm);

/* Dolphin OS and libogc2 number the interrupts the same way */
typedef s16 OSInterrupt;
typedef u32 OSInterruptMask;
typedef void (*OSInterruptHandler)(OSInterrupt interrupt, OSContext *context);
#define OS_INTERRUPT_EXI_0_EXI IRQ_EXI0_EXI
#define OS_INTERRUPT_EXI_0_TC IRQ_EXI0_TC
#define OS_INTERRUPT_PI_DEBUG IRQ_PI_DEBUG
#define OS_INTERRUPTMASK(interrupt) (0x80000000U >> (interrupt))
