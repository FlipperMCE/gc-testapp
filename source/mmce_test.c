/*
 * MMCE tests: gekkoboot's MMCE driver (mmceblk.c) and Swiss's in-game MMCE
 * patch (mmce_patch.c), both read-only, checked against the SD Gecko
 * reference data.
 */
#include "testapp.h"

#include <malloc.h>
#include <stdio.h>
#include <string.h>
#include <unistd.h>

#include <ogc/exi.h>
#include <ogc/lwp.h>
#include <ogc/timesupp.h>

#include "mmce_patch.h"
#include "mmceblk.h"

#define REF_BYTES (REF_SECTORS * SECTOR)
#define MAX_FRAG  16384u
#define MAX_STALLS 20 /* each costs 2 s: stop a case that keeps stalling */

static DISC_INTERFACE *mmce_disc(void) {
    return target == 0 ? &__io_mmce0 : &__io_mmce1;
}

bool wait_for_mmce(u32 seconds) {
    if (target > 1)
        return false; /* the driver knows slots A and B only */
    DISC_INTERFACE *disc = mmce_disc();
    disc->startup(disc);
    const u64 start = gettime();
    do {
        if (disc->isInserted(disc))
            return true;
        usleep(250000);
    } while (diff_usec(start, gettime()) < seconds * 1000000u);
    return false;
}

static int first_diff(const u8 *a, const u8 *b, u32 n) {
    for (u32 i = 0; i < n; ++i)
        if (a[i] != b[i])
            return (int)i;
    return -1;
}

/* ------------------------------------------------------------ driver */

/* Returns the region as read by the driver (NULL on errors) */
static u8 *test_driver(void) {
    DISC_INTERFACE *disc = mmce_disc();
    u8 *buf = memalign(32, 64 * SECTOR);
    u8 *region = memalign(32, REF_BYTES);
    int read_ok = 0, compared = 0, matched = 0;

    printf("\n== MMCE driver (gekkoboot mmceblk), %s\n", slot_name(target));
    for (int i = 0; i < N_LBAS; ++i) {
        memset(buf, 0x55, SECTOR);
        const bool ok = disc->readSectors(disc, test_lbas[i], 1, buf);
        printf("%08lx read %s data %02x %02x %02x %02x", (unsigned long)test_lbas[i], ok ? "ok  " : "FAIL", buf[0],
               buf[1], buf[2], buf[3]);
        if (ok) {
            ++read_ok;
            if (test_ref_valid[i]) {
                ++compared;
                const int d = first_diff(buf, test_ref[i], SECTOR);
                if (d < 0) {
                    ++matched;
                    printf(" =sdgecko");
                } else {
                    printf(" DIFF from sdgecko @%d: %02x vs %02x", d, buf[d], test_ref[i][d]);
                }
            }
        }
        printf("\n");
    }

    bool region_ok = true;
    for (u32 s = 0; s < REF_SECTORS && region_ok; s += 32)
        region_ok = disc->readSectors(disc, REF_LBA + s, 32, region + s * SECTOR);
    const char *region_state = !region_ok ? "read-error" : !ref_region_valid ? "no-reference"
                               : first_diff(region, ref_region, REF_BYTES) < 0 ? "=sdgecko" : "DIFF";
    printf("region %08lx+%u: %s\n", (unsigned long)REF_LBA, REF_SECTORS, region_state);

    const u64 start = gettime();
    int errors = 0;
    for (int i = 0; i < 64; ++i)
        if (!disc->readSectors(disc, 0x800 + (u32)i * 64, 64, buf))
            ++errors;
    const u32 us = diff_usec(start, gettime());
    const unsigned long kib_s = us ? (unsigned long)(2048ull * 1000000 / us) : 0;
    printf("2 MiB in 64-sector reads: %d errors, %lu ms, %lu KiB/s\n", errors, (unsigned long)(us / 1000), kib_s);

    printf("@@RIG RESULT mmce_driver read=%d/%d match=%d/%d region=%s errors=%d/64 kib_s=%lu\n", read_ok, N_LBAS,
           matched, compared, region_state, errors, kib_s);
    free(buf);
    if (!region_ok) {
        free(region);
        return NULL;
    }
    return region;
}

/* ------------------------------------------------------------ patch */

static u32 rng_state;
static u32 rnd(void) {
    rng_state ^= rng_state << 13;
    rng_state ^= rng_state >> 17;
    rng_state ^= rng_state << 5;
    return rng_state;
}

/* EXI channel 0 traffic like a game's RTC reads (device 1, the IPL chip) */
static volatile bool traffic_run;
static volatile u32 traffic_ops;
static void *traffic_thread(void *arg) {
    while (traffic_run) {
        if (EXI_Lock(EXI_CHANNEL_0, EXI_DEVICE_1, NULL)) {
            if (EXI_Select(EXI_CHANNEL_0, EXI_DEVICE_1, EXI_SPEED8MHZ)) {
                u32 cmd = 0x20000000, rtc; /* RTC read */
                EXI_ImmEx(EXI_CHANNEL_0, &cmd, 4, EXI_WRITE);
                EXI_ImmEx(EXI_CHANNEL_0, &rtc, 4, EXI_READ);
                EXI_Deselect(EXI_CHANNEL_0);
                ++traffic_ops;
            }
            EXI_Unlock(EXI_CHANNEL_0);
        }
        usleep(200);
    }
    return NULL;
}

/* A device-interrupt handler on the target channel, like the game's CARD
 * library has while a memory card is mounted. It clears the interrupt that
 * the patch polls for, unless the patch's EXI lock keeps it masked. */
static volatile u32 stolen;
static s32 card_like_callback(s32 chn, s32 dev) {
    ++stolen;
    return 1;
}

/* MCE_SET_ACCESS_MODE (0x8B 0x02 mode); the device raises INT when done.
 * Leaving exclusive mode (1 -> 0) makes the FlipperMCE reload its memory card
 * image, with the device absent for seconds: what Swiss's libogc2 shutdown
 * does right before a game starts. */
static bool set_access_mode(u8 mode) {
    volatile u32 *csr = (volatile u32 *)(0xCC006800 + target * 0x14);
    if (!EXI_LockEx(target, EXI_DEVICE_0))
        return false;
    *csr = (*csr & 0x405) | 0x002; /* clear EXIINT */
    u8 cmd[3] = {0x8B, 0x02, mode};
    bool ok = EXI_Select(target, EXI_DEVICE_0, EXI_SPEED16MHZ);
    ok = ok && EXI_ImmEx(target, cmd, sizeof(cmd), EXI_WRITE);
    EXI_Deselect(target);
    EXI_Unlock(target);
    const u64 start = gettime();
    while (ok && !(*csr & 0x002)) {
        if (diff_usec(start, gettime()) > 10000000)
            return false;
        usleep(1000);
    }
    *csr = (*csr & 0x405) | 0x002;
    return ok;
}

/* Start a read of 8 sectors and never fetch them, like a host that was reset
 * or missed the INT. The device must take the next read anyway. */
static bool abandon_read(void) {
    volatile u32 *csr = (volatile u32 *)(0xCC006800 + target * 0x14);
    if (!EXI_LockEx(target, EXI_DEVICE_0))
        return false;
    *csr = (*csr & 0x405) | 0x002; /* clear EXIINT */
    u8 cmd[8] = {0x8B, 0x20, (u8)(REF_LBA >> 24), (u8)(REF_LBA >> 16), (u8)(REF_LBA >> 8), (u8)REF_LBA, 0, 8};
    bool ok = EXI_Select(target, EXI_DEVICE_0, EXI_SPEED16MHZ);
    ok = ok && EXI_ImmEx(target, cmd, sizeof(cmd), EXI_WRITE);
    EXI_Deselect(target);
    EXI_Unlock(target);
    const u64 start = gettime();
    while (ok && !(*csr & 0x002)) {
        if (diff_usec(start, gettime()) > 2000000)
            return false;
        usleep(100);
    }
    *csr = (*csr & 0x405) | 0x002;
    return ok;
}

static int switches;
static void card_reload(void) {
    const bool ok = set_access_mode(1) && set_access_mode(0);
    printf("  access mode 1 -> 0 (card reload): %s\n", ok ? "ok" : "FAILED");
    switches += ok;
}

enum { LOAD_NONE, LOAD_EXI0, LOAD_CARD_CALLBACK, LOAD_CARD_SWITCH };

static void patch_case(const char *name, const u8 *ref, int requests, bool random, int load) {
    u8 *pool = memalign(32, MAX_FRAG + 64);
    int ok = 0, mismatch = 0, refused = 0, stalls = 0;
    u32 max_us = 0;
    u64 total_us = 0, bytes = 0;
    lwp_t thread = LWP_THREAD_NULL;

    stolen = 0;
    traffic_ops = 0;
    if (load == LOAD_EXI0) {
        traffic_run = true;
        LWP_CreateThread(&thread, traffic_thread, NULL, NULL, 16 * 1024, 80);
    } else if (load == LOAD_CARD_CALLBACK) {
        EXI_RegisterEXICallback(target, card_like_callback);
    }

    printf("@@RIG FMCE before_%s mmce stats\n", name);
    usleep(300000);
    printf("-- patch %s: %d %s reads, csr %08lx\n", name, requests, random ? "random frag" : "sequential 4 KiB",
           (unsigned long)patch_csr());
    for (int n = 0; n < requests; ++n) {
        u32 pos, len, skew;
        if (random) {
            pos = rnd() % (REF_BYTES - 1);
            const u32 room = REF_BYTES - pos;
            len = 1 + rnd() % (room < MAX_FRAG ? room : MAX_FRAG);
            skew = rnd() % 32; /* unaligned buffers take the patch's bounce path */
        } else {
            pos = ((u32)n * 4096u) % REF_BYTES;
            len = 4096;
            skew = 0;
        }
        if (load == LOAD_CARD_SWITCH && n % 500 == 0)
            card_reload(); /* between two requests, like Swiss before the game */
        u8 *dst = pool + skew;
        memset(dst, 0xA5, len);
        u32 us = 0;
        const int r = patch_read(dst, REF_LBA, pos, len, &us);
        if (r == PATCH_OK) {
            const int d = first_diff(dst, ref + pos, len);
            if (d < 0) {
                ++ok;
            } else if (++mismatch <= 5) {
                printf("  MISMATCH #%d pos %lu len %lu skew %lu: first diff @%d (sector %08lx+%lu) %02x vs %02x\n", n,
                       (unsigned long)pos, (unsigned long)len, (unsigned long)skew, d,
                       (unsigned long)(REF_LBA + (pos + d) / SECTOR), (unsigned long)((pos + d) % SECTOR), dst[d],
                       ref[pos + d]);
            }
            total_us += us;
            bytes += len;
            if (us > max_us)
                max_us = us;
        } else if (r == PATCH_STALLED) {
            ++stalls;
            printf("  (request #%d)\n", n);
            if (stalls == MAX_STALLS) {
                printf("  %d stalls: case aborted after %d requests\n", stalls, n + 1);
                requests = n + 1;
                break;
            }
        } else {
            ++refused;
        }
    }

    if (load == LOAD_EXI0) {
        traffic_run = false;
        LWP_JoinThread(thread, NULL);
    } else if (load == LOAD_CARD_CALLBACK) {
        EXI_RegisterEXICallback(target, NULL);
    }
    const unsigned long kib_s = total_us ? (unsigned long)(bytes * 1000000 / 1024 / total_us) : 0;
    printf("@@RIG RESULT patch_%s n=%d ok=%d mismatch=%d stalled=%d refused=%d max_ms=%lu avg_us=%lu kib_s=%lu", name,
           requests, ok, mismatch, stalls, refused, (unsigned long)(max_us / 1000),
           (unsigned long)(ok + mismatch ? total_us / (ok + mismatch) : 0), kib_s);
    if (load == LOAD_EXI0)
        printf(" exi0_ops=%lu", (unsigned long)traffic_ops);
    if (load == LOAD_CARD_CALLBACK)
        printf(" stolen=%lu", (unsigned long)stolen);
    if (load == LOAD_CARD_SWITCH)
        printf(" card_reloads=%d", switches);
    printf("\n");
    printf("@@RIG FMCE after_%s mmce stats\n", name);
    usleep(300000);
    free(pool);
}

#ifdef GAP_SWEEP
extern unsigned patch_select_gap_us; /* only in the experimental patch copy */
#endif

static void test_patch(const u8 *ref) {
    printf("\n== Swiss MMCE patch, %s (seed %08lx)\n", slot_name(target), (unsigned long)rng_state);
    if (!patch_begin(target, EXI_SPEED32MHZ)) {
        printf("@@RIG RESULT patch unsupported slot\n");
        return;
    }
#ifdef GAP_SWEEP
    static const unsigned gaps[] = {0, 1, 2, 3, 5};
    for (unsigned i = 0; i < sizeof(gaps) / sizeof(gaps[0]); ++i) {
        char name[32];
        patch_select_gap_us = gaps[i];
        sprintf(name, "gap%u_soak", gaps[i]);
        patch_case(name, ref, 1500, true, LOAD_NONE);
        sprintf(name, "gap%u_cardcb", gaps[i]);
        patch_case(name, ref, 1500, true, LOAD_CARD_CALLBACK);
    }
    patch_select_gap_us = 5;
#endif
    patch_case("aligned", ref, REF_SECTORS / 8, false, LOAD_NONE);
    patch_case("frag", ref, 1000, true, LOAD_NONE);
    patch_case("soak", ref, 3000, true, LOAD_NONE);
    patch_case("soak_exi0", ref, 3000, true, LOAD_EXI0);
    patch_case("soak_cardcb", ref, 3000, true, LOAD_CARD_CALLBACK);
    printf("  abandoned 8-sector read: %s\n", abandon_read() ? "started" : "FAILED");
    patch_case("after_abandon", ref, 200, true, LOAD_NONE);
    patch_stall_us = 15000000; /* a card reload takes ~3.5 s */
    patch_case("card_reload", ref, 1500, true, LOAD_CARD_SWITCH);
    patch_stall_us = 2000000;
    patch_end();
}

void mmce_tests(void) {
    rng_state = 0x2545F491u ^ (u32)gettime();
    if (target > 1) {
        printf("@@RIG RESULT mmce unsupported slot %s\n", slot_name(target));
        return;
    }
    u8 *driver_region = test_driver();
    const u8 *ref = ref_region_valid ? ref_region : driver_region;
    if (!ref) {
        printf("@@RIG RESULT patch skipped: no reference data\n");
        return;
    }
    if (!ref_region_valid)
        printf("(no SD Gecko reference: the patch is compared with the driver's reads)\n");
    test_patch(ref);
    free(driver_region);
}
