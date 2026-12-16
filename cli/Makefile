# SPDX-License-Identifier: GPL-3.0-or-later
ANDROID_SDK ?= $(or $(ANDROID_HOME),$(ANDROID_SDK_ROOT),$(HOME)/Android/Sdk)
NDK_DIR     ?= $(or $(ANDROID_NDK_HOME),$(ANDROID_NDK_ROOT),$(lastword $(sort $(wildcard $(ANDROID_SDK)/ndk/*))))
NDK_BIN     ?= $(NDK_DIR)/toolchains/llvm/prebuilt/linux-x86_64/bin
CC := $(firstword $(wildcard \
	$(NDK_BIN)/aarch64-linux-android28-clang \
	$(NDK_BIN)/aarch64-linux-android29-clang \
	$(NDK_BIN)/aarch64-linux-android30-clang \
	$(NDK_BIN)/aarch64-linux-android31-clang))
CFLAGS := -Os -Wall -Wextra -ffunction-sections -fdata-sections -fPIE -fstack-protector-strong -D_FORTIFY_SOURCE=2
LDFLAGS := -pie -Wl,--gc-sections -Wl,-s -Wl,-z,max-page-size=16384 -Wl,-z,common-page-size=16384 -Wl,-z,relro,-z,now

TARGET := khush-ctl

.PHONY: all clean

all: $(TARGET)

$(TARGET): khush_ctl.c ../core/uapi.h
	$(CC) $(CFLAGS) $(LDFLAGS) -o $@ khush_ctl.c

clean:
	rm -f $(TARGET)
