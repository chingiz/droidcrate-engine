# Development only: our drivers for Android's own (Google's) files. The results are committed.
# Needs the NDK; for `display` also the SDK's aidl and Android's interface files in ../camera/aidl-src. They are these
# folders of https://android.googlesource.com/platform/hardware/interfaces (tag android-15.0.0_r1): common/aidl,
# common/fmq/aidl and in graphics/ common/aidl, allocator/aidl, composer/aidl.
NDK   ?= $(or $(ANDROID_NDK_HOME),$(ANDROID_NDK_ROOT),/opt/homebrew/share/android-ndk)
SDK   ?= $(or $(ANDROID_HOME),$(ANDROID_SDK_ROOT),$(HOME)/Library/Android/sdk)
TOOLS := $(NDK)/toolchains/llvm/prebuilt/darwin-x86_64/bin
CC    := $(TOOLS)/aarch64-linux-android24-clang
CXX   := $(TOOLS)/aarch64-linux-android33-clang++
WARN  := -Wall -Wextra -Wno-unused-parameter -Werror
FLAGS := -std=c23 -O2 -fPIC -fvisibility=hidden $(WARN)
LINK  := -Wl,-z,max-page-size=16384 -Wl,--build-id=none -s

all: gralloc.droidcrate.so mapper2.droidcrate.so hwcomposer.droidcrate.so hwcomposer2.droidcrate.so audio.primary.droidcrate.so droidcrate-audio droidcrate-display
# The first is also the mapper.droidcrate.so of Android 14 and newer
gralloc.droidcrate.so: gralloc.c mapper.c buffer.c buffer.h hal.h
	$(CC) $(FLAGS) -shared $(LINK) -o $@ gralloc.c mapper.c buffer.c
# For Android 8 to 13. Android's libutils.so, which it needs, is the same for it in all versions.
mapper2.droidcrate.so: mapper2.cpp buffer.c buffer.h hal.h
	mkdir -p $(OUT)
	$(CC) $(FLAGS) -c -o $(OUT)/buffer2.o buffer.c
	$(CXX) --target=aarch64-linux-android26 -std=c++20 -O2 -fPIC -fvisibility=hidden -fno-rtti -fno-exceptions $(WARN) -Wno-c99-extensions \
		-shared -static-libstdc++ -ffunction-sections -Wl,--gc-sections,--exclude-libs,ALL $(LINK) -o $@ mapper2.cpp $(OUT)/buffer2.o ../rootfs-35/system/lib64/libutils.so
hwcomposer.droidcrate.so: hwcomposer.c screen.c screen.h buffer.h hal.h
	$(CC) $(FLAGS) -shared $(LINK) -o $@ hwcomposer.c screen.c
# The same for Android 12, where it is installed as hwcomposer.droidcrate.so, too
hwcomposer2.droidcrate.so: hwcomposer2.c screen.c buffer.c screen.h buffer.h hal.h
	$(CC) $(FLAGS) -shared $(LINK) -o $@ hwcomposer2.c screen.c buffer.c
audio.primary.droidcrate.so: audio.c hal.h
	$(CC) $(FLAGS) -shared $(LINK) -o $@ audio.c
droidcrate-audio: audio-service.cpp
	$(CXX) --target=aarch64-linux-android30 -std=c++20 -O2 -fPIE -fno-rtti -fno-exceptions $(WARN) \
		-static-libstdc++ -ffunction-sections -Wl,--gc-sections $(LINK) -o $@ $< ../rootfs-30/system/lib64/libhidlbase.so

IN  := ../camera/aidl-src
OUT := ../build/display
AIDL = $(SDK)/build-tools/36.0.0/aidl --lang=ndk --structured --stability vintf -o $(OUT)/gen -h $(OUT)/gen \
	$(addprefix -I$(IN)/,common/aidl common/fmq/aidl graphics/common/aidl graphics/allocator/aidl graphics/composer/aidl)
FILES = $(shell find $(1) -name '*.aidl' -not -path '*/aidl_api/*')
$(OUT)/all.cpp:
	mkdir -p $(OUT)/gen
	$(AIDL) --version 3 $(call FILES,$(IN)/graphics/composer/aidl)
	$(AIDL) --version 2 $(call FILES,$(addprefix $(IN)/,common/aidl graphics/common/aidl graphics/allocator/aidl))
	find $(OUT)/gen -name '*.cpp' | sed 's|.*/gen/\(.*\)|#include "\1"|' > $@
CXXFLAGS = -std=c++20 -O2 -fPIC -fvisibility=hidden -I$(OUT)/gen -I$(SDK)/platforms/android-37.0/optional/libbinder_ndk_cpp -ffunction-sections -fdata-sections -ffile-prefix-map=$(SDK)=sdk -ffile-prefix-map=$(abspath ..)=.
$(OUT)/all.o: $(OUT)/all.cpp
	$(CXX) $(CXXFLAGS) -c -o $@ $<
$(OUT)/display.o: display.cpp screen.h buffer.h hal.h $(OUT)/all.cpp
	$(CXX) $(CXXFLAGS) $(WARN) -Wno-c99-extensions -c -o $@ $<
$(OUT)/%.o: %.c screen.h buffer.h hal.h $(OUT)/all.cpp
	$(CC) $(FLAGS) -c -o $@ $<
droidcrate-display: $(addprefix $(OUT)/,display.o screen.o buffer.o all.o)
	$(CXX) -static-libstdc++ -Wl,--gc-sections $(LINK) -o $@ $^ -lbinder_ndk -llog -ldl
.PHONY: all
