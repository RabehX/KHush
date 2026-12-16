# SPDX-License-Identifier: GPL-3.0-or-later
KP_DIR      ?= ../KernelPatch
ANDROID_SDK ?= $(or $(ANDROID_HOME),$(ANDROID_SDK_ROOT),$(HOME)/Android/Sdk)
NDK_DIR     ?= $(or $(ANDROID_NDK_HOME),$(ANDROID_NDK_ROOT),$(lastword $(sort $(wildcard $(ANDROID_SDK)/ndk/*))))
NDK_BIN     ?= $(NDK_DIR)/toolchains/llvm/prebuilt/linux-x86_64/bin

ifdef TARGET_COMPILE
CC := $(TARGET_COMPILE)gcc
LD := $(TARGET_COMPILE)ld
STRIP := $(TARGET_COMPILE)strip
ARCH_FLAGS :=
else
CC := $(NDK_BIN)/clang
LD := $(NDK_BIN)/ld.lld
STRIP := $(NDK_BIN)/llvm-strip
ARCH_FLAGS := --target=aarch64-none-elf
endif

INCLUDE_DIRS := . include patch/include linux/include linux/arch/arm64/include linux/tools/arch/arm64/include
INCLUDE_FLAGS := $(foreach dir,$(INCLUDE_DIRS),-I$(KP_DIR)/kernel/$(dir))

CFLAGS := $(ARCH_FLAGS) -std=gnu11 -nostdinc -O2 -Wall -Wextra \
          -fno-builtin -fno-stack-protector -fno-common -fno-PIE \
          -mcmodel=small -mgeneral-regs-only -ffixed-x18 -mbranch-protection=none \
          -D__KERNEL__ -DKHUSH_KPM -I../core $(INCLUDE_FLAGS)
ifeq ($(KHUSH_DEBUG),1)
CFLAGS += -DKHUSH_DEBUG=1
endif

OBJS := kpm_main.o core_policy.o core_binder.o core_ctl.o
TARGET := khush.kpm

.PHONY: all clean

all: $(TARGET)

$(TARGET): $(OBJS)
	$(LD) -r -o $@ $(OBJS)
	$(STRIP) --strip-unneeded $@

kpm_main.o: kpm_main.c ../core/core.h ../core/uapi.h ../core/arm64_ro_write.h ../core/kruntime.h
	$(CC) $(CFLAGS) -c -o $@ $<

core_policy.o: ../core/policy.c ../core/core.h ../core/path.h
	$(CC) $(CFLAGS) -c -o $@ $<

core_binder.o: ../core/binder.c ../core/core.h ../core/parcel.h ../core/slice.h ../core/uapi.h ../core/binder_tid.h
	$(CC) $(CFLAGS) -c -o $@ $<

core_ctl.o: ../core/ctl.c ../core/core.h
	$(CC) $(CFLAGS) -Os -c -o $@ $<

clean:
	rm -f $(OBJS) $(TARGET)
