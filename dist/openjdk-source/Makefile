# Build libopenjdkjvm.so and libopenjdkjvmti.so with the Android NDK, see ../README.md. License: Apache-2.0
NDK    ?= /opt/homebrew/share/android-ndk
ENGINE ?= ../..
LLVM   := $(NDK)/toolchains/llvm/prebuilt/darwin-x86_64
SYS    := $(LLVM)/sysroot
CXX    := $(LLVM)/bin/clang++ --target=aarch64-linux-android35
SRC    := ../art-src
A      := $(SRC)/art
OUT    := out
MAKEFLAGS += -j$(shell sysctl -n hw.ncpu)

ART_DEFS
ART_INC
ART_OPT

TI   := $(patsubst ../%.cc,$(OUT)/%.o,$(wildcard ../openjdkjvmti/*.cc))
CFG  := $(OUT)/cxx/__config_site $(OUT)/cxx/__configuration/availability.h
LINK  = $(CXX) -shared -fuse-ld=lld -nostdlib++ -Wl,-soname,$(@F) -Wl,--no-undefined -Wl,--gc-sections -Wl,-z,max-page-size=16384 \
  -Wl,--build-id=sha1 -Wl,--exclude-libs,ALL -L$(ENGINE)/art/prebuilt -L$(ENGINE)/rootfs-35/apex/com.android.art/lib64 \
  -L$(ENGINE)/rootfs-35/system/lib64 -L$(ENGINE)/rootfs-35/apex/com.android.runtime/lib64/bionic -o $@ $^

all: $(OUT)/libopenjdkjvm.so $(OUT)/libopenjdkjvmti.so
	$(LLVM)/bin/llvm-strip --strip-unneeded $^
$(OUT)/libopenjdkjvm.so: $(OUT)/openjdkjvm/OpenjdkJvm.o
	$(LINK) -lart -lartbase -lbase -llog -lnativehelper -l:libc++.so
$(OUT)/libopenjdkjvmti.so: $(TI)
	$(LINK) -lart -lartbase -ldexfile -lbase -llog -l:libc++.so
$(OUT)/%.o: ../%.cc $(CFG)
	@mkdir -p $(@D)
	$(CXX) $(OPT) $(DEFS) $(INC) -std=gnu++20 -fno-rtti -fno-exceptions -c -o $@ $<
# Android's C++ library calls its namespace std::__1, the NDK's std::__ndk1. It is also a little older.
$(OUT)/cxx/__config_site: $(SYS)/usr/include/c++/v1/__config_site
	@mkdir -p $(@D)
	sed 's/_LIBCPP_ABI_NAMESPACE __ndk1/_LIBCPP_ABI_NAMESPACE __1/' $< > $@
$(OUT)/cxx/__configuration/availability.h: $(SYS)/usr/include/c++/v1/__configuration/availability.h
	@mkdir -p $(@D)
	sed 's/\(_LIBCPP_AVAILABILITY_HAS_HASH_MEMORY\) .*/\1 0/' $< > $@
clean:
	rm -rf $(OUT)
.PHONY: all clean
