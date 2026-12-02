# FlipperMCE test app for the GameCube (libogc2).
#
#   make [LIBOGC2=<libogc2 install or build dir>] [SWISS_PATCHES=...] [MMCE_PATCH=...]
#
# The Swiss MMCE patch is compiled from SWISS_PATCHES/MMCE_PATCH unchanged
# (default: the swiss-flipper-rebased checkout next to this repository, the
# in-game block patch that Swiss builds into mmce.bin, read-only like mmce.bin).
#
# LIBOGC2 defaults to $(DEVKITPRO)/libogc2. Supported layouts: the current
# devkitPro install (gamecube/include, gamecube/lib), an older install
# (include/, lib/cube/), and a libogc2 source tree built with "make cube"
# (gc/, lib/cube/).

DEVKITPRO ?= /opt/devkitpro
DEVKITPPC ?= $(DEVKITPRO)/devkitPPC
LIBOGC2   ?= $(DEVKITPRO)/libogc2
SWISS_PATCHES ?= $(abspath $(CURDIR)/../swiss-flipper-rebased/cube/patches)
MMCE_PATCH    ?= mmce/mmce_block.c

PREFIX  := $(DEVKITPPC)/bin/powerpc-eabi-
CC      := $(PREFIX)gcc
ELF2DOL := $(DEVKITPRO)/tools/bin/elf2dol

ifneq ($(wildcard $(LIBOGC2)/gamecube/include/gccore.h),)
INC := $(LIBOGC2)/gamecube/include
LIB := $(LIBOGC2)/gamecube/lib
else
INC := $(if $(wildcard $(LIBOGC2)/include/gccore.h),$(LIBOGC2)/include,$(LIBOGC2)/gc)
LIB := $(LIBOGC2)/lib/cube
endif

MACHDEP := -DGEKKO -mogc -mcpu=750 -meabi -mhard-float
CFLAGS  := -O2 -Wall -Wextra -Wno-unused-parameter $(MACHDEP) -I$(INC) $(EXTRA_CFLAGS)
LDFLAGS := $(MACHDEP) -L$(LIB) -Wl,-Map,build/gc-testapp.map

SRC := $(wildcard source/*.c)
OBJ := $(SRC:source/%.c=build/%.o)

all: gc-testapp.dol

build/%.o: source/%.c source/*.h | build
	$(CC) $(CFLAGS) -c $< -o $@

build/mmce_patch.o: source/mmce_patch.c source/mmce_patch.h source/patchshim/*.h source/patchshim/dolphin/*.h \
                    $(SWISS_PATCHES)/$(MMCE_PATCH) | build
	$(CC) $(CFLAGS) -Wno-sign-compare -Isource/patchshim -DWRITE=0 \
	    -DMMCE_PATCH_SRC='"$(SWISS_PATCHES)/$(MMCE_PATCH)"' -c $< -o $@

build/mmceblk.o: source/mmceblk.c source/mmceblk.h | build
	$(CC) $(CFLAGS) -Wno-unused-variable -c $< -o $@

build:
	mkdir -p build

gc-testapp.elf: $(OBJ)
	$(CC) $(LDFLAGS) $^ -logc -lm -o $@

gc-testapp.dol: gc-testapp.elf
	$(ELF2DOL) $< $@

clean:
	rm -rf build gc-testapp.elf gc-testapp.dol

.PHONY: all clean
