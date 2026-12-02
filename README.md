# gc-testapp

GameCube test program for the FlipperMCE: SD Gecko reads, MMCE reads with
gekkoboot's driver, and Swiss's in-game MMCE patch compiled unchanged from a
Swiss checkout. Read-only on the microSD.

Results go to the console and, with a USB Gecko, to its serial port as
`@@RIG` lines for the `gc-rig` test rig (`@@RIG START`, `@@RIG RESULT ...`,
`@@RIG MODE gc|sdgecko`, `@@RIG FMCE <tag> <command>`, `@@RIG END`).

## Build

With the current libogc2 image (the Swiss checkout mounted read-only):

    docker run --rm -v "$PWD":/src -v ~/git/swiss-flipper-rebased:/swiss:ro -w /src \
        ghcr.io/extremscorner/libogc2:latest make SWISS_PATCHES=/swiss/cube/patches

Or locally: `make LIBOGC2=<libogc2 install or tree> SWISS_PATCHES=<swiss>/cube/patches`.
`EXTRA_CFLAGS=-DGAP_SWEEP` adds a deselect-to-select gap sweep (needs a patch
copy that exports `patch_select_gap_us`).

## Run

Upload `gc-testapp.dol` over the USB Gecko. The target is the memory card slot
without the USB Gecko. Without a button press it runs automatically:

1. SD Gecko (FlipperMCE in SDGecko Mode): raw CMD17 reads with and without
   chip select at 27 and 13.5 MHz, repeated reads, the libogc2 driver, and a
   reference region (LBA 0x40000, 128 KiB).
2. `@@RIG MODE gc`, then MMCE: gekkoboot's driver (`source/mmceblk.c`), and the
   Swiss patch (`source/mmce_patch.c` maps the game OS calls it uses onto
   libogc2, like Swiss's interrupt dispatch). Patch cases: aligned and random
   reads, soaks with EXI0 traffic and with a game-like EXI callback, an
   abandoned read, and memory card reloads in the middle of a soak.

A request without progress for 2 s (15 s during card reloads) is reported as
`STALL` with the patch's state.
