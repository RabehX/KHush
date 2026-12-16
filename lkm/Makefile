# SPDX-License-Identifier: GPL-2.0-or-later
ifdef KDIR
KMI        ?= $(notdir $(patsubst %/,%,$(KDIR)))
MDIR       := $(realpath $(dir $(abspath $(lastword $(MAKEFILE_LIST)))))
ARCH       ?= arm64
LLVM       ?= 1
LLVM_IAS   ?= 1
PAHOLE     ?= $(or $(shell command -v pahole 2>/dev/null),true)

KSRC_MF    := $(or $(wildcard $(KDIR)/source/Makefile),$(shell awk '/^include /{print $$2; exit}' "$(KDIR)/Makefile" 2>/dev/null),$(KDIR)/Makefile)
HAS_MO     := $(shell grep -q 'KBUILD_EXTMOD_OUTPUT' "$(KDIR)/Makefile" "$(KSRC_MF)" 2>/dev/null && echo 1)

ifeq ($(HAS_MO),1)
KBUILD_ARGS := M=$(MDIR) MO=$(MDIR)
else
KBUILD_ARGS := M=$(MDIR)
endif

export KHUSH_DEBUG

.PHONY: all clean

all:
	$(MAKE) -C $(KDIR) $(KBUILD_ARGS) ARCH=$(ARCH) LLVM=$(LLVM) LLVM_IAS=$(LLVM_IAS) PAHOLE=$(PAHOLE) KHUSH_DEBUG=$(KHUSH_DEBUG) modules -j$$(nproc)

clean:
	$(MAKE) -C $(KDIR) $(KBUILD_ARGS) ARCH=$(ARCH) LLVM=$(LLVM) LLVM_IAS=$(LLVM_IAS) clean
else
ANDROID_SDK ?= $(or $(ANDROID_HOME),$(ANDROID_SDK_ROOT),$(HOME)/Android/Sdk)
NDK_DIR     ?= $(or $(ANDROID_NDK_HOME),$(ANDROID_NDK_ROOT),$(lastword $(sort $(wildcard $(ANDROID_SDK)/ndk/*))))
NDK_BIN     ?= $(NDK_DIR)/toolchains/llvm/prebuilt/linux-x86_64/bin
CC := $(NDK_BIN)/clang
LD := $(NDK_BIN)/ld.lld
STRIP := $(NDK_BIN)/llvm-strip

CFLAGS := --target=aarch64-none-elf -std=gnu11 -O2 -Wall -Wextra \
          -fno-builtin -fno-stack-protector -fno-common -fno-PIE \
          -mcmodel=small -mgeneral-regs-only -ffixed-x18 \
          -mbranch-protection=standard \
          -I../core

ifdef VERMAGIC
CFLAGS += -DKHUSH_VERMAGIC='"$(VERMAGIC)"'
endif
ifeq ($(KHUSH_DEBUG),1)
CFLAGS += -DKHUSH_DEBUG=1
endif

OBJS := lkm_main.o core_policy.o core_binder.o core_ctl.o
TARGET := khush.ko

export KHUSH_DEBUG

.PHONY: all clean

all: $(TARGET)

$(TARGET): $(OBJS) khush.lds
	$(LD) -r -T khush.lds -o $@ $(OBJS)
	$(STRIP) --strip-unneeded $@

lkm_main.o: lkm_main.c ../core/core.h ../core/uapi.h ../core/arm64_ro_write.h ../core/kruntime.h
	$(CC) $(CFLAGS) -c -o $@ $<

core_policy.o: ../core/policy.c ../core/core.h ../core/path.h
	$(CC) $(CFLAGS) -c -o $@ $<

core_binder.o: ../core/binder.c ../core/core.h ../core/parcel.h ../core/slice.h ../core/uapi.h ../core/binder_tid.h
	$(CC) $(CFLAGS) -c -o $@ $<

core_ctl.o: ../core/ctl.c ../core/core.h
	$(CC) $(CFLAGS) -Os -c -o $@ $<

clean:
	rm -f $(OBJS) $(TARGET)
endif
