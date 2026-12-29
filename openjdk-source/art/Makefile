# Build libopenjdkjvm.so and libopenjdkjvmti.so with the Android NDK, see ../README.md. License: Apache-2.0
API    ?= 35
ifneq ($(API),35)
  V    := -$(API)
endif
NDK    ?= /opt/homebrew/share/android-ndk
ENGINE ?= ../..
LLVM   := $(NDK)/toolchains/llvm/prebuilt/darwin-x86_64
SYS    := $(LLVM)/sysroot
CXX    := $(LLVM)/bin/clang++ --target=aarch64-linux-android35
SRC    := ../art-src$(V)
A      := $(SRC)/art
OUT    := out$(V)
MAKEFLAGS += -j$(shell sysctl -n hw.ncpu)

DEFS = $(LIBARTDEF) -DNDEBUG -DART_TARGET -DART_TARGET_ANDROID -DART_ENABLE_CODEGEN_arm64 \
  -DART_DEFAULT_GC_TYPE_IS_CMC -DART_USE_READ_BARRIER=1 -DART_READ_BARRIER_TYPE_IS_BAKER=1 \
  -DART_USE_GENERATIONAL_CC=1 -DART_USE_GENERATIONAL_GC=1 -DART_USE_TLAB=1 -DART_PAGE_SIZE_AGNOSTIC=1 -DUSE_D8_DESUGAR=1 \
  -DART_STACK_OVERFLOW_GAP_arm=8192 -DART_STACK_OVERFLOW_GAP_arm64=8192 -DART_STACK_OVERFLOW_GAP_riscv64=8192 \
  -DART_STACK_OVERFLOW_GAP_x86=8192 -DART_STACK_OVERFLOW_GAP_x86_64=8192 -DART_FRAME_SIZE_LIMIT=1744 \
  -DART_BASE_ADDRESS=0x70000000 '-DART_BASE_ADDRESS_MIN_DELTA=(-0x1000000)' -DART_BASE_ADDRESS_MAX_DELTA=0x1000000 \
  -DVIXL_INCLUDE_TARGET_AARCH64 -DVIXL_CODE_BUFFER_MALLOC -DINCFS_SUPPORT_DISABLED=1 -DZLIB_CONST -DFMT_CONSTEVAL= $(EXTRA)
INC := -nostdinc++ -I$(OUT)/cxx -isystem $(SYS)/usr/include/c++/v1 -Istubs -Istubs/x/y \
  $(addprefix -I$(A)/,runtime compiler compiler/export compiler/jit libartbase libdexfile libdexfile/external/include libprofile \
    libelffile cmdline sigchainlib disassembler dex2oat dex2oat/include libartpalette/include libnativebridge/include \
    libnativeloader/include tools/cpp-define-generator dt_fd_forward/export adbconnection .) -I../openjdkjvmti$(V) -I../openjdkjvmti$(V)/include \
  $(addprefix -I$(SRC)/,system/libbase/include libnativehelper/include_jni libnativehelper/header_only_include libnativehelper/include \
    libnativehelper/include_platform libnativehelper/include_platform_header_only \
    system/unwinding/libunwindstack/include system/libziparchive/include system/libziparchive/incfs_support/include \
    system/libprocinfo/include system/logging/liblog/include system/core/libcutils/include system/core/libutils/include \
    system/core/libprocessgroup/include external/lz4/lib external/lzma/C external/dlmalloc external/fmtlib/include \
    external/tinyxml2 packages/modules/adb/libs/adbconnection/include external/cpu_features/include external/vixl/src external/vixl/src/aarch64 bionic/libc/platform)
OPT    := -O2 -g1 -fPIC -ffunction-sections -fdata-sections -fstrict-aliasing -fvisibility=protected \
  -fno-omit-frame-pointer -Wno-everything -Werror=return-type \
  -ftrivial-auto-var-init=zero -ffp-contract=off  # Android builds everything with these two, and ART relies on both

TI   := $(patsubst ../%.cc,$(OUT)/%.o,$(wildcard ../openjdkjvmti$(V)/*.cc))
CFG  := $(OUT)/cxx/__config_site $(OUT)/cxx/__configuration/availability.h
LINK  = $(CXX) -shared -fuse-ld=lld -nostdlib++ -Wl,-soname,$(@F) -Wl,--no-undefined -Wl,--gc-sections -Wl,-z,max-page-size=16384 \
  -Wl,--build-id=sha1 -Wl,--exclude-libs,ALL -L$(ENGINE)/$(if $(V),art/$(API),art)/prebuilt -L$(ENGINE)/rootfs-$(API)/apex/com.android.art/lib64 \
  -L$(ENGINE)/rootfs-$(API)/system/lib64 -L$(ENGINE)/rootfs-$(API)/apex/com.android.runtime/lib64/bionic -o $@ $^

all: $(OUT)/libopenjdkjvm.so $(OUT)/libopenjdkjvmti.so
	$(LLVM)/bin/llvm-strip --strip-unneeded $^
$(OUT)/libopenjdkjvm.so: $(OUT)/openjdkjvm$(V)/OpenjdkJvm.o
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
