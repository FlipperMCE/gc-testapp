/*
 * FlipperMCE test app (GameCube, libogc2). Read-only: nothing is written to
 * the card. Output goes to the screen and to a USB Gecko in the other slot.
 *
 * SD Gecko (FlipperMCE in SDGecko Mode): reads the same sectors three ways
 * and logs every byte the console sees:
 *   CS      responses and data read with chip select asserted (slot A style,
 *           libogc2 IMM transfer mode)
 *   noCS    responses and data read with EXI_SelectSD (no chip select),
 *           CPU transfers
 *   noCSdma like noCS, data block by EXI DMA (libogc2 DMA transfer mode,
 *           what libogc2 and Swiss sd-v2 always use in slot B and SP2)
 * and runs the stock libogc2 SD Gecko driver, which also reads the
 * reference data for the MMCE tests.
 *
 * MMCE (FlipperMCE in memory card mode, mmce_test.c): gekkoboot's MMCE
 * driver and Swiss's in-game MMCE patch, compared with the SD Gecko data.
 *
 * Without controller input for 3 s it runs everything once and prints
 * machine-readable "@@RIG ..." lines (gc-rig skill); "@@RIG MODE gc" asks the
 * rig to switch the FlipperMCE to memory card mode in between.
 * Buttons: L/R target slot, Z EXI speed, A libogc2 SD Gecko test, X raw
 * comparison, Y raw noCSdma repeat test, B MMCE + patch tests, START exit.
 */
#include <gccore.h>
#include <ogc/exi.h>
#include <ogc/timesupp.h>
#include <ogc/usbgecko.h>
#include <sdcard/card_cmn.h>
#include <sdcard/card_io.h>

#include <malloc.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "sdcrc.h"
#include "testapp.h"


enum { MODE_CS, MODE_NOCS, MODE_NOCS_DMA, MODE_COUNT };
static const char *const mode_name[MODE_COUNT] = {"CS     ", "noCS   ", "noCSdma"};

s32 target = EXI_CHANNEL_1;
s32 speed = EXI_SPEED32MHZ;
s32 gecko = -1;

static bool raw_ready;
static bool raw_block_addr;

static u8 *buf[MODE_COUNT];
static u8 *ref_buf;
static u8 *big_buf;

const char *slot_name(s32 chn) {
    return chn == 0 ? "slot A" : chn == 1 ? "slot B" : "SP2";
}

/* ------------------------------------------------------------ raw EXI */

typedef struct {
    u8 r1;
    int r1_polls;
    u8 r1_bytes[16];
    u32 tok_polls;
    u8 odd[8];      /* first poll bytes that were neither 0xFF nor 0xFE */
    int n_odd;
    u16 crc_rx, crc_calc;
    u32 us;
    int err;        /* 0 ok, else see err_text */
} trace_t;

static const char *err_text(int err) {
    switch (err) {
        case 0: return "ok";
        case 1: return "no EXI select";
        case 2: return "R1 timeout";
        case 3: return "R1 error";
        case 4: return "token timeout";
        case 5: return "CRC mismatch";
        default: return "?";
    }
}

static bool select_dev(int mode) {
    return mode == MODE_CS ? EXI_Select(target, EXI_DEVICE_0, speed) != 0
                           : EXI_SelectSD(target, EXI_DEVICE_0, speed) != 0;
}

/* libogc2 __card_writecmd: 10 dummy bytes, command, CRC, with chip select */
static bool raw_writecmd(u8 cmd, u32 arg) {
    u8 dummy[10];
    u8 c[6] = {(u8)(0x40 | cmd), (u8)(arg >> 24), (u8)(arg >> 16), (u8)(arg >> 8), (u8)arg, 0};
    c[5] = sd_crc7_byte(c, 5);

    EXI_LockEx(target, EXI_DEVICE_0);
    if (!EXI_Select(target, EXI_DEVICE_0, speed)) {
        EXI_Unlock(target);
        return false;
    }
    EXI_ImmEx(target, dummy, sizeof(dummy), EXI_READ);
    EXI_ImmEx(target, c, 5, EXI_WRITE);
    EXI_ImmEx(target, &c[5], 1, EXI_WRITE);
    EXI_Deselect(target);
    EXI_Unlock(target);
    return true;
}

/* libogc2 __card_readresponse: up to 16 polls for bit 7 = 0, then extra bytes */
static int raw_response(int mode, trace_t *t, u8 *extra, int n_extra) {
    EXI_LockEx(target, EXI_DEVICE_0);
    if (!select_dev(mode)) {
        EXI_Unlock(target);
        return 1;
    }
    int ret = 2;
    for (t->r1_polls = 0; t->r1_polls < 16;) {
        u8 b;
        EXI_ImmEx(target, &b, 1, EXI_READ);
        t->r1_bytes[t->r1_polls++] = b;
        if (!(b & 0x80)) {
            t->r1 = b;
            ret = 0;
            break;
        }
    }
    if (ret == 0 && n_extra > 0)
        EXI_ImmEx(target, extra, n_extra, EXI_READ);
    EXI_Deselect(target);
    EXI_Unlock(target);
    return ret;
}

static int raw_cmd(int mode, u8 cmd, u32 arg, trace_t *t, u8 *extra, int n_extra) {
    memset(t, 0, sizeof(*t));
    if (!raw_writecmd(cmd, arg))
        return t->err = 1;
    return t->err = raw_response(mode, t, extra, n_extra);
}

/* libogc2 __card_dataread: poll for 0xFE (1.5 s), data, CRC16 */
static int raw_dataread(int mode, u8 *dst, trace_t *t) {
    EXI_LockEx(target, EXI_DEVICE_0);
    if (!select_dev(mode)) {
        EXI_Unlock(target);
        return t->err = 1;
    }
    const u64 start = gettime();
    u8 b;
    EXI_ImmEx(target, &b, 1, EXI_READ);
    t->tok_polls = 1;
    while (b != 0xFE) {
        if (b != 0xFF && t->n_odd < (int)sizeof(t->odd))
            t->odd[t->n_odd++] = b;
        if (diff_usec(start, gettime()) > 1500000) {
            EXI_Deselect(target);
            EXI_Unlock(target);
            return t->err = 4;
        }
        EXI_ImmEx(target, &b, 1, EXI_READ);
        ++t->tok_polls;
    }
    if (mode == MODE_NOCS_DMA) {
        DCInvalidateRange(dst, SECTOR);
        EXI_DmaEx(target, dst, SECTOR, EXI_READ);
    } else {
        EXI_ImmEx(target, dst, SECTOR, EXI_READ);
    }
    u8 crc[2];
    EXI_ImmEx(target, crc, 2, EXI_READ);
    EXI_Deselect(target);
    EXI_Unlock(target);

    t->us = diff_usec(start, gettime());
    t->crc_rx = (u16)((crc[0] << 8) | crc[1]);
    t->crc_calc = sd_crc16(dst, SECTOR);
    return t->err = (t->crc_rx == t->crc_calc) ? 0 : 5;
}

static int raw_read(int mode, u32 lba, u8 *dst, trace_t *t) {
    memset(dst, 0x55, SECTOR);
    if (raw_cmd(mode, 17, raw_block_addr ? lba : lba * SECTOR, t, NULL, 0))
        return t->err;
    if (t->r1 != 0)
        return t->err = 3;
    return raw_dataread(mode, dst, t);
}

/* Responses read with chip select: works in every slot */
static bool raw_init(void) {
    trace_t t;
    u8 extra[4];

    raw_ready = false;
    EXI_LockEx(target, EXI_DEVICE_0);
    if (EXI_SelectSD(target, EXI_DEVICE_0, speed)) {
        u8 dummy[16];
        EXI_ImmEx(target, dummy, sizeof(dummy), EXI_READ);
        EXI_Deselect(target);
    }
    EXI_Unlock(target);

    int i;
    for (i = 0; i < 3; ++i)
        if (raw_cmd(MODE_CS, 0, 0, &t, NULL, 0) == 0 && t.r1 == 0x01)
            break;
    if (i == 3) {
        printf("raw init: CMD0 failed (%s, r1=%02x)\n", err_text(t.err), t.r1);
        return false;
    }
    raw_cmd(MODE_CS, 8, 0x1AA, &t, extra, 4);
    printf("raw init: CMD8 r1=%02x r7=%02x%02x%02x%02x\n", t.r1, extra[0], extra[1], extra[2], extra[3]);

    const u64 start = gettime();
    do {
        raw_cmd(MODE_CS, 55, 0, &t, NULL, 0);
        raw_cmd(MODE_CS, 41, 0x40000000, &t, NULL, 0);
        if (t.err == 0 && t.r1 == 0)
            break;
    } while (diff_usec(start, gettime()) < 1000000);
    if (t.err || t.r1) {
        printf("raw init: ACMD41 failed (%s, r1=%02x)\n", err_text(t.err), t.r1);
        return false;
    }
    raw_cmd(MODE_CS, 58, 0, &t, extra, 4);
    raw_block_addr = (extra[0] & 0x40) != 0;
    raw_cmd(MODE_CS, 59, 1, &t, NULL, 0); /* CRC on, like libogc2 */
    raw_cmd(MODE_CS, 16, SECTOR, &t, NULL, 0);
    printf("raw init: ok, OCR %02x%02x%02x%02x, %s addressing\n", extra[0], extra[1], extra[2], extra[3],
           raw_block_addr ? "block" : "byte");
    raw_ready = true;
    return true;
}

/* ------------------------------------------------------------ analysis */

/* Is a equal to b shifted by k bits (k > 0: a lags b, i.e. extra bits in
 * front)? prev is the byte on the bus before b[0] (the 0xFE token). */
static int shift_match(const u8 *a, const u8 *b, int k) {
    int same = 0;
    for (int i = 1; i < SECTOR - 1; ++i) {
        u8 v = k > 0 ? (u8)((b[i] >> k) | (b[i - 1] << (8 - k)))
                     : (u8)((b[i] << -k) | (b[i + 1] >> (8 + k)));
        if (a[i] == v)
            ++same;
    }
    return same;
}

static bool compare(const u8 *got, const u8 *ref) {
    int diff = -1, n = 0;
    for (int i = 0; i < SECTOR; ++i)
        if (got[i] != ref[i]) {
            if (diff < 0) diff = i;
            ++n;
        }
    if (diff < 0) {
        printf(" =ref");
        return true;
    }
    printf(" DIFF %d bytes from @%d", n, diff);
    for (int k = -7; k <= 7; ++k)
        if (k && shift_match(got, ref, k) > SECTOR * 9 / 10) {
            printf(" (= ref shifted %+d bits)", k);
            break;
        }
    printf(" got");
    for (int i = diff; i < diff + 6 && i < SECTOR; ++i) printf(" %02x", got[i]);
    printf(" ref");
    for (int i = diff; i < diff + 6 && i < SECTOR; ++i) printf(" %02x", ref[i]);
    return false;
}

static void print_trace(int mode, u32 lba, const trace_t *t) {
    printf("%08lx %s %-13s r1=%02x", (unsigned long)lba, mode_name[mode], err_text(t->err), t->r1);
    if (t->r1_polls != 1) {
        printf("(");
        for (int i = 0; i < t->r1_polls; ++i) printf(i ? " %02x" : "%02x", t->r1_bytes[i]);
        printf(")");
    }
    if (t->err == 0 || t->err >= 4) {
        printf(" tok@%lu %luus", (unsigned long)t->tok_polls, (unsigned long)t->us);
        if (t->n_odd) {
            printf(" odd:");
            for (int i = 0; i < t->n_odd; ++i) printf(" %02x", t->odd[i]);
        }
        if (t->err == 5)
            printf(" crc rx %04x calc %04x", t->crc_rx, t->crc_calc);
    }
}

/* ------------------------------------------------------------ tests */

const u32 test_lbas[N_LBAS] = {0, 0x800, 0x801, 0x802, 0x1000, 0x12345};
u8 test_ref[N_LBAS][SECTOR] __attribute__((aligned(32)));
bool test_ref_valid[N_LBAS];
u8 *ref_region;
bool ref_region_valid;

/* Returns the number of reads per mode (ok[] counts the good ones), -1 if
 * the card could not be initialised */
static int test_raw_compare(int ok[MODE_COUNT]) {
    printf("\n== raw comparison, %s, EXI speed %ld\n", slot_name(target), (long)speed);
    memset(ok, 0, sizeof(int) * MODE_COUNT);
    if (!raw_ready && !raw_init())
        return -1;
    for (unsigned i = 0; i < N_LBAS; ++i) {
        const u32 lba = test_lbas[i];
        trace_t t;
        for (int mode = 0; mode < MODE_COUNT; ++mode) {
            raw_read(mode, lba, buf[mode], &t);
            print_trace(mode, lba, &t);
            if (mode == MODE_CS) {
                memcpy(ref_buf, buf[mode], SECTOR);
                printf(" data %02x %02x %02x %02x", ref_buf[0], ref_buf[1], ref_buf[2], ref_buf[3]);
                if (t.err == 0) ++ok[mode];
            } else if (t.err == 0 || t.err == 5) {
                if (compare(buf[mode], ref_buf) && t.err == 0) ++ok[mode];
            }
            printf("\n");
        }
    }
    return (int)N_LBAS;
}

/* Returns the number of failed reads out of 200, -1 if it could not run */
static int test_raw_repeat(void) {
    int fails = -1;
    printf("\n== noCSdma repeat, %s: 200 reads alternating 0x0 / 0x800 / 0x12345\n", slot_name(target));
    if (!raw_ready && !raw_init())
        return -1;
    static const u32 lbas[3] = {0, 0x800, 0x12345};
    u8 *ref[3] = {NULL, NULL, NULL};
    trace_t t;
    for (int i = 0; i < 3; ++i) {
        ref[i] = memalign(32, SECTOR);
        raw_read(MODE_CS, lbas[i], ref[i], &t);
        if (t.err) {
            print_trace(MODE_CS, lbas[i], &t);
            printf(" (reference read failed)\n");
            goto out;
        }
    }
    fails = 0;
    for (int n = 0; n < 200; ++n) {
        const int i = n % 3;
        raw_read(MODE_NOCS_DMA, lbas[i], buf[MODE_NOCS_DMA], &t);
        const bool same = t.err == 0 && memcmp(buf[MODE_NOCS_DMA], ref[i], SECTOR) == 0;
        if (!same) {
            if (++fails <= 10) {
                printf("#%d ", n);
                print_trace(MODE_NOCS_DMA, lbas[i], &t);
                if (t.err == 0 || t.err == 5) compare(buf[MODE_NOCS_DMA], ref[i]);
                printf("\n");
            }
        }
    }
    printf("%d of 200 failed\n", fails);
out:
    for (int i = 0; i < 3; ++i) free(ref[i]);
    return fails;
}

typedef struct {
    s32 init;
    int read_errors;  /* of N_LBAS single-sector reads */
    int cmd18_errors; /* of 64 64-sector reads */
    u32 kib_s;
} ogc_result_t;

static void test_libogc2(ogc_result_t *res) {
    memset(res, 0, sizeof(*res));
    printf("\n== libogc2 sdgecko driver, %s\n", slot_name(target));
    raw_ready = false; /* the driver re-initialises the card */
    sdgecko_initIODefault();
    s32 r = res->init = sdgecko_initIO(target);
    printf("initIO %ld: transfer %s, %s addressing, speed %lu\n", (long)r,
           sdgecko_getTransferMode(target) == CARDIO_TRANSFER_DMA ? "DMA (no-CS reads)" : "IMM (CS reads)",
           sdgecko_getAddressingType(target) == CARDIO_ADDRESSING_BLOCK ? "block" : "byte",
           (unsigned long)sdgecko_getSpeed(target));
    if (r != 0)
        return;
    for (unsigned i = 0; i < N_LBAS; ++i) {
        memset(buf[0], 0x55, SECTOR);
        r = sdgecko_readSectors(target, test_lbas[i], 1, buf[0]);
        if (r != 0) ++res->read_errors;
        if (r == 0) memcpy(test_ref[i], buf[0], SECTOR);
        test_ref_valid[i] = r == 0;
        printf("%08lx readSectors %ld data %02x %02x %02x %02x .. %02x %02x\n", (unsigned long)test_lbas[i],
               (long)r, buf[0][0], buf[0][1], buf[0][2], buf[0][3], buf[0][510], buf[0][511]);
    }
    /* 2 MiB in 64-sector requests (CMD18) */
    const u64 start = gettime();
    int errors = 0;
    for (int i = 0; i < 64; ++i)
        if (sdgecko_readSectors(target, 0x800 + (u32)i * 64, 64, big_buf) != 0)
            ++errors;
    const u32 us = diff_usec(start, gettime());
    res->cmd18_errors = errors;
    res->kib_s = us ? (u32)(2048ull * 1000000 / us) : 0;
    printf("2 MiB CMD18: %d errors, %lu ms, %lu KiB/s\n", errors, (unsigned long)(us / 1000),
           (unsigned long)(us ? 2048ull * 1000000 / us : 0));

    /* Reference region for the MMCE tests (CRC-checked, retried) */
    ref_region_valid = true;
    for (u32 s = 0; s < REF_SECTORS && ref_region_valid; s += 64) {
        int tries = 0;
        while (sdgecko_readSectors(target, REF_LBA + s, 64, ref_region + s * SECTOR) != 0)
            if (++tries == 3) {
                ref_region_valid = false;
                break;
            }
    }
    printf("reference region %08lx+%u: %s\n", (unsigned long)REF_LBA, REF_SECTORS, ref_region_valid ? "ok" : "read errors");
    sdgecko_readSectors(target, 0, 1, buf[0]); /* ends the CMD18 stream */
}

/* ------------------------------------------------------------ automatic run */

/* Runs every test without a controller. Result lines start with
 * "@@RIG RESULT", the run ends with "@@RIG END" (see the gc-rig skill). */
/* An SD Gecko answers the EXI ID command with all ones (a memory card does
 * not), so this also waits for a FlipperMCE to switch into SDGecko Mode. */
static bool wait_for_sdgecko(u32 seconds) {
    const u64 start = gettime();
    do {
        /* Uncached: libogc2 keeps EXI_GetID() per insertion, and the FlipperMCE
         * switches from memory card to SD Gecko without one. */
        u32 id = 0;
        if (EXI_ProbeEx(target) == 1 && EXI_LockEx(target, EXI_DEVICE_0)) {
            const s32 ok = EXI_GetIDEx(target, EXI_DEVICE_0, &id);
            EXI_Unlock(target);
            if (ok && id == 0xFFFFFFFF)
                return true;
        }
        VIDEO_WaitVSync();
    } while (diff_usec(start, gettime()) < seconds * 1000000u);
    return false;
}

static void auto_sdgecko(void);

/* SD Gecko tests first (they also read the reference data), then the rig
 * switches the FlipperMCE to memory card mode for the MMCE tests. */
static void auto_run(void) {
    printf("@@RIG START testapp target=%s gecko=%s\n", slot_name(target), gecko < 0 ? "none" : slot_name(gecko));
    if (wait_for_sdgecko(30))
        auto_sdgecko();
    else
        printf("@@RIG RESULT sdgecko absent in %s after 30 s\n", slot_name(target));

    printf("@@RIG MODE gc\n");
    printf("(without the rig: switch the FlipperMCE to memory card mode now)\n");
    if (wait_for_mmce(60))
        mmce_tests();
    else
        printf("@@RIG RESULT mmce absent in %s after 60 s\n", slot_name(target));
    printf("@@RIG END\n");
}

static void auto_sdgecko(void) {
    static const s32 speeds[2] = {EXI_SPEED32MHZ, EXI_SPEED16MHZ};
    for (int s = 0; s < 2; ++s) {
        speed = speeds[s];
        raw_ready = false;
        int ok[MODE_COUNT];
        const int n = test_raw_compare(ok);
        if (n < 0)
            printf("@@RIG RESULT raw speed=%s init=failed\n", speed == EXI_SPEED32MHZ ? "27" : "13.5");
        else
            printf("@@RIG RESULT raw speed=%s cs=%d/%d nocs=%d/%d nocsdma=%d/%d\n",
                   speed == EXI_SPEED32MHZ ? "27" : "13.5", ok[MODE_CS], n, ok[MODE_NOCS], n, ok[MODE_NOCS_DMA], n);
    }
    speed = EXI_SPEED32MHZ;
    raw_ready = false;
    printf("@@RIG RESULT repeat speed=27 fails=%d/200\n", test_raw_repeat());
    ogc_result_t res;
    test_libogc2(&res);
    printf("@@RIG RESULT libogc2 init=%ld read_errors=%d/%d cmd18_errors=%d/64 kib_s=%lu\n", (long)res.init,
           res.read_errors, (int)N_LBAS, res.cmd18_errors, (unsigned long)res.kib_s);
}

/* ------------------------------------------------------------ main */

static void menu(void) {
    printf("\nTarget %s, EXI speed %s, USB Gecko %s\n", slot_name(target),
           speed == EXI_SPEED32MHZ ? "27 MHz" : "13.5 MHz", gecko < 0 ? "none" : slot_name(gecko));
    if (gecko == target)
        printf("!! the USB Gecko is in the target slot\n");
    printf("L/R slot  Z speed  A libogc2  X raw compare  Y noCSdma repeat  B MMCE+patch  START exit\n");
}

int main(void) {
    VIDEO_Init();
    PAD_Init();
    GXRModeObj *rmode = VIDEO_GetPreferredMode(NULL);
    void *xfb = MEM_K0_TO_K1(SYS_AllocateFramebuffer(rmode));
    CON_Init(xfb, 20, 20, rmode->fbWidth, rmode->xfbHeight, rmode->fbWidth * VI_DISPLAY_PIX_SZ);
    VIDEO_Configure(rmode);
    VIDEO_SetNextFramebuffer(xfb);
    VIDEO_SetBlack(false);
    VIDEO_Flush();
    VIDEO_WaitVSync();
    if (rmode->viTVMode & VI_NON_INTERLACE)
        VIDEO_WaitVSync();

    for (s32 chn = 0; chn < 2 && gecko < 0; ++chn)
        if (usb_isgeckoalive(chn))
            gecko = chn;
    if (gecko >= 0) {
        CON_EnableGecko(gecko, true);
        target = gecko == 0 ? EXI_CHANNEL_1 : EXI_CHANNEL_0;
    }

    for (int i = 0; i < MODE_COUNT; ++i)
        buf[i] = memalign(32, SECTOR);
    ref_buf = memalign(32, SECTOR);
    big_buf = memalign(32, 64 * SECTOR);
    ref_region = memalign(32, REF_SECTORS * SECTOR);

    printf("FlipperMCE test app: SD Gecko, MMCE and Swiss MMCE patch reads (read-only)\n");
    printf("Automatic run in 3 s, press a button for the menu\n");
    bool interactive = false;
    for (int i = 0; i < 180 && !interactive; ++i) {
        VIDEO_WaitVSync();
        PAD_ScanPads();
        interactive = PAD_ButtonsDown(0) != 0;
    }
    if (!interactive)
        auto_run();
    menu();
    for (;;) {
        VIDEO_WaitVSync();
        PAD_ScanPads();
        const u32 down = PAD_ButtonsDown(0);
        if (!down)
            continue;
        if (down & PAD_TRIGGER_L) target = (target + 2) % 3;
        if (down & PAD_TRIGGER_R) target = (target + 1) % 3;
        if (down & (PAD_TRIGGER_L | PAD_TRIGGER_R)) raw_ready = false;
        if (down & PAD_TRIGGER_Z) {
            speed = speed == EXI_SPEED32MHZ ? EXI_SPEED16MHZ : EXI_SPEED32MHZ;
            raw_ready = false;
        }
        if (down & PAD_BUTTON_A) {
            ogc_result_t res;
            test_libogc2(&res);
        }
        if (down & PAD_BUTTON_X) {
            int ok[MODE_COUNT];
            test_raw_compare(ok);
        }
        if (down & PAD_BUTTON_Y) test_raw_repeat();
        if (down & PAD_BUTTON_B) {
            if (wait_for_mmce(5))
                mmce_tests();
            else
                printf("no MMCE in %s (FlipperMCE in memory card mode?)\n", slot_name(target));
        }
        if (down & PAD_BUTTON_START) break;
        menu();
    }
    return 0;
}
