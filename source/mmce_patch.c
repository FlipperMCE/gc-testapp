/*
 * Runs Swiss's in-game MMCE patch inside the test app.
 *
 * The patch source (default: swiss-flipper cube/patches/mmce/mmce_block.c,
 * see the Makefile) is compiled unchanged against patchshim/, which maps the
 * parts of the game's OS it uses onto libogc2:
 *   OSSetAlarm/OSCancelAlarm  -> SYS_SetAlarm/SYS_CancelAlarm (both run the
 *                                handler from the decrementer interrupt)
 *   set_interrupt_handler     -> IRQ_Request (same interrupt numbers)
 *   mask/unmask_interrupts    -> __MaskIrq/__UnmaskIrq
 *   EXILock/EXIUnlock         -> EXI_Lock/EXI_Unlock
 *   VAR_EXI_* / VAR_SECTOR_BUF -> variables here
 * Requests are issued like Swiss's frag layer does: any byte offset and
 * length, the patch caps each call at its batch size and the caller continues.
 */
#include "dolphin/os.h"

#include <stdio.h>
#include <string.h>

#include <ogc/exi.h>
#include <ogc/lwp.h>

#include "mmce_patch.h"

char VAR_EXI_SLOT[1];
char VAR_EXI_CPR[2];
char VAR_EXI_REGS[4] __attribute__((aligned(4)));
char VAR_SECTOR_BUF[0x200] __attribute__((aligned(32)));

/* ------------------------------------------------------------ alarms */

static void alarm_trampoline(syswd_t wd, void *arg) {
    OSAlarm *alarm = arg;
    alarm->handler(alarm, NULL);
}

/* Alarm counts per handler, for the stall dump */
#define N_ALARM_STATS 6
static struct { OSAlarmHandler handler; u32 count; } alarm_stats[N_ALARM_STATS];
static u32 alarm_count(OSAlarmHandler handler) {
    for (int i = 0; i < N_ALARM_STATS; ++i)
        if (alarm_stats[i].handler == handler)
            return alarm_stats[i].count;
    return 0;
}

void OSSetAlarm(OSAlarm *alarm, OSTime tick, OSAlarmHandler handler) {
    for (int i = 0; i < N_ALARM_STATS; ++i) {
        if (alarm_stats[i].handler == handler || !alarm_stats[i].handler) {
            alarm_stats[i].handler = handler;
            alarm_stats[i].count++;
            break;
        }
    }
    if (!alarm->created) {
        SYS_CreateAlarm(&alarm->wd);
        alarm->created = true;
    }
    alarm->handler = handler;
    u64 ns = (u64)tick * 1000000ull / TB_TIMER_CLOCK;
    if (ns < 1000)
        ns = 1000; /* "now": next decrementer interrupt */
    const struct timespec ts = {(time_t)(ns / 1000000000ull), (long)(ns % 1000000000ull)};
    SYS_SetAlarm(alarm->wd, &ts, alarm_trampoline, alarm);
}

void OSCancelAlarm(OSAlarm *alarm) {
    if (alarm->created)
        SYS_CancelAlarm(alarm->wd);
}

/* ------------------------------------------------------------ interrupts */

static OSInterruptHandler handlers[32];
static irq_handler_t saved[32];
static bool saved_valid[32];

static u32 patch_mask; /* interrupts the patch has unmasked, like Swiss's irq.mask */
static u32 patch_irqs; /* interrupts taken by the patch's handlers */

/* Like Swiss's dispatch_interrupt: the patch's handler while the patch has the
 * interrupt unmasked, otherwise libogc2's (the "game's") handler. */
static void irq_trampoline(u32 irq, frame_context *ctx) {
    if (irq < 32 && handlers[irq] && (patch_mask & IRQMASK(irq))) {
        ++patch_irqs;
        handlers[irq]((OSInterrupt)irq, NULL);
    } else if (irq < 32 && saved_valid[irq] && saved[irq]) {
        saved[irq](irq, ctx);
    }
}

OSInterruptHandler set_interrupt_handler(OSInterrupt interrupt, OSInterruptHandler handler) {
    OSInterruptHandler old = handlers[interrupt];
    handlers[interrupt] = handler;
    irq_handler_t prev = IRQ_Request(interrupt, irq_trampoline);
    if (!saved_valid[interrupt]) {
        saved[interrupt] = prev; /* libogc2's own handler, restored by patch_end */
        saved_valid[interrupt] = true;
    }
    return old;
}

OSInterruptMask mask_interrupts(OSInterruptMask mask) {
    patch_mask &= ~mask;
    __MaskIrq(mask);
    return patch_mask;
}

OSInterruptMask unmask_interrupts(OSInterruptMask mask) {
    patch_mask |= mask;
    __UnmaskIrq(mask);
    return patch_mask;
}

/* ------------------------------------------------------------ the patch */

#include MMCE_PATCH_SRC

/* ------------------------------------------------------------ harness */

static volatile bool cb_done;
static volatile u32 cb_length;

static void on_complete(void *buffer, uint32_t length) {
    cb_length = length;
    cb_done = true;
}

bool patch_begin(s32 chn, s32 speed) {
    if (chn < 0 || chn > 2)
        return false;
    VAR_EXI_SLOT[0] = (char)(chn | (EXI_DEVICE_0 << 2));
    VAR_EXI_CPR[0] = (char)((1 << 3) | speed); /* chip select 0, clock */
    *(volatile u32 **)VAR_EXI_REGS = (volatile u32 *)(0xCC006800 + chn * 0x14);
    reset_device();
    return true;
}

u32 patch_csr(void) {
    return exi_regs[0];
}

void patch_end(void) {
    reset_device();
    for (int i = 0; i < 32; ++i) {
        if (saved_valid[i])
            IRQ_Request(i, saved[i]);
        saved_valid[i] = false;
        handlers[i] = NULL;
    }
}

/* The memory card status byte as the patch's card_busy() reads it */
static u8 card_status(void) {
    select_device((exi_cpr & ~7) | EXI_SPEED_16MHZ);
    immediate_write(0x83000000, 2);
    exi_regs[3] = 1;
    while (exi_regs[3] & 1);
    const u8 status = exi_regs[4] >> 24;
    deselect_device();
    return status;
}

/* Interrupt-driven patch: count ready interrupts; polling patch: ready polls */
#ifdef ready_interrupt
#define ready_events() patch_irqs
#define READY_EVENT "patch interrupts"
#else
#define ready_events() alarm_count(ready_alarm)
#define READY_EVENT "ready polls"
#endif
static u32 retries_at_issue, polls_at_issue;

static void dump_state(u32 lba, u32 pos, u32 length, u32 got) {
    volatile u32 *r = exi_regs;
    const u32 csr = r[0];
    printf("  STALL path: start_request retries %lu, " READY_EVENT " %lu since issue; patch irq mask %08lx; "
           "int_mask=%d ready=%d card status %02x\n",
           (unsigned long)(alarm_count(start_request) - retries_at_issue),
           (unsigned long)(ready_events() - polls_at_issue), (unsigned long)patch_mask, (int)(csr & EXI_READY_MASK),
           (int)!!(csr & EXI_READY), card_status());
    printf("  STALL lba %08lx pos %lu len %lu (got %lu): active=%d transferred=%u locked=%d dma=%d cache=%d "
           "csr=%08lx len=%08lx cr=%08lx\n",
           (unsigned long)lba, (unsigned long)pos, (unsigned long)length, (unsigned long)got,
           mmce.active ? (int)(mmce.active - mmce.queue) : -1, mmce.transferred, mmce.locked, mmce.dma_active,
           mmce.cache_valid, (unsigned long)r[0], (unsigned long)r[2], (unsigned long)r[3]);
}

u32 patch_stall_us = 2000000;

int patch_read(void *dst, u32 lba, u32 pos, u32 length, u32 *us) {
    const u64 start = gettime();
    u32 got = 0;
    while (got < length) {
        cb_done = false;
        retries_at_issue = alarm_count(start_request);
        polls_at_issue = ready_events();
        if (!do_read_write_async((u8 *)dst + got, length - got, pos + got, lba, false, on_complete))
            return PATCH_REFUSED;
        const u64 issued = gettime();
        while (!cb_done) {
            if (diff_usec(issued, gettime()) > patch_stall_us) {
                dump_state(lba, pos, length, got);
                reset_device();
                return PATCH_STALLED;
            }
            LWP_YieldThread();
        }
        if (cb_length == 0)
            return PATCH_REFUSED;
        got += cb_length;
    }
    if (us)
        *us = diff_usec(start, gettime());
    return PATCH_OK;
}
