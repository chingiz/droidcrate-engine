# Development only: rebuild Android 7.0's runtime (ART) with the Android NDK, so that its heap can live
# above 4 GB (see ../README.md). Needs art-src-24/ and rootfs-24/.
#   make -C art/24          build the libraries into build/art-24/out
#   make -C art/24 prebuilt the same, and put them into art/24/prebuilt/
#   make -C art/24 patch    save the changes made in art-src-24/ as droidcrate.patch
NDK   ?= /opt/homebrew/share/android-ndk
BIN   := $(NDK)/toolchains/llvm/prebuilt/darwin-x86_64/bin
SYS   := $(NDK)/toolchains/llvm/prebuilt/darwin-x86_64/sysroot
SRC   := ../../art-src-24
A     := $(SRC)/art
O     := ../../build/art-24
OUT   := $(O)/out
ROOT  ?= ../../rootfs-24
LIB   := $(ROOT)/system/lib64
MAKEFLAGS += -j$(shell sysctl -n hw.ncpu)

CC  := $(BIN)/clang --target=aarch64-linux-android24
CXX := $(BIN)/clang++ --target=aarch64-linux-android24

# What Android's build passes to ART (build/Android.common_build.mk), for a 64-bit Arm phone.
DEFS = $(LIBARTDEF) -DNDEBUG -DART_TARGET -DART_ENABLE_CODEGEN_arm64 -DART_ENABLE_CODEGEN_arm -DART_DEFAULT_GC_TYPE_IS_CMS -DIMT_SIZE=64 \
  -DART_BASE_ADDRESS=0x70000000 '-DART_BASE_ADDRESS_MIN_DELTA=(-0x1000000)' -DART_BASE_ADDRESS_MAX_DELTA=0x1000000 \
  '-DART_DEFAULT_INSTRUCTION_SET_FEATURES=default' $(EXTRA)

# Android's C++ library calls its namespace std::__1, the NDK's std::__ndk1: same library, other name.
INC := -nostdinc++ -I$(O)/gen/cxx -isystem $(SYS)/usr/include/c++/v1 -Istubs -I$(O)/gen \
  $(addprefix -I$(A)/,runtime compiler disassembler cmdline sigchainlib .) \
  $(addprefix -I$(SRC)/,external/vixl/src external/lz4/lib external/lzma/C libnativehelper/include libnativehelper/include/nativehelper \
    system/core/include system/core/base/include system/core/libnativeloader/include system/core/libnativebridge/include)

OPT    := -O2 -g1 -fPIC -ffunction-sections -fdata-sections -fno-strict-aliasing -fvisibility=protected -fno-omit-frame-pointer \
  -Wno-everything -Werror=return-type -Wno-error=c++11-narrowing -ftrivial-auto-var-init=zero -ffp-contract=off -fwrapv -fno-delete-null-pointer-checks
CXXFL  = $(OPT) $(DEFS) $(INC) -std=gnu++14 -fno-rtti -fno-exceptions -include $(O)/gen/cxx/old.h
ASFL   = $(DEFS) $(INC) -fPIC -Wno-everything

list      = $(shell ./sources.py $(A)/$(1)/Android.mk $(2))
objects   = $(patsubst %,$(O)/$(1)/%.o,$(call list,$(1),$(2)))
operators = $(patsubst %.h,$(O)/gen/$(1)/%_operator_out.cc.o,$(call list,$(1),$(2)))

RUNTIME  := $(call objects,runtime,LIBART_TARGET_SRC_FILES LIBART_TARGET_SRC_FILES_arm64) \
  $(call operators,runtime,LIBART_ENUM_OPERATOR_OUT_HEADER_FILES)
COMPILER := $(call objects,compiler,LIBART_COMPILER_SRC_FILES LIBART_COMPILER_SRC_FILES_arm64) \
  $(call operators,compiler,LIBART_COMPILER_ENUM_OPERATOR_OUT_HEADER_FILES LIBART_COMPILER_ENUM_OPERATOR_OUT_HEADER_FILES_arm)
VIXL     := $(patsubst $(SRC)/external/vixl/src/%,$(O)/vixl/%.o,$(filter-out %/debugger-a64.cc %/simulator-a64.cc %/instrument-a64.cc,\
  $(wildcard $(SRC)/external/vixl/src/vixl/*.cc $(SRC)/external/vixl/src/vixl/a64/*.cc)))
BASE     := $(patsubst %,$(O)/core/%.o,base/file.cpp base/logging.cpp base/stringprintf.cpp base/strings.cpp base/errors_unix.cpp \
  libziparchive/zip_archive.cc libziparchive/zip_archive_stream_entry.cc)
GEN      := $(O)/gen/cxx/__config_site $(O)/gen/cxx/old.h
CXXLIB   := $(O)/stubs/locale.cc.o $(O)/libc++.a

all: $(addprefix $(OUT)/,libart.so libart-compiler.so libopenjdkjvm.so dex2oat)

$(RUNTIME): LIBARTDEF := -DBUILDING_LIBART=1

# --- generated files
$(O)/gen/cxx/__config_site: $(SYS)/usr/include/c++/v1/__config_site
	@mkdir -p $(@D) && sed 's/_LIBCPP_ABI_NAMESPACE __ndk1/_LIBCPP_ABI_NAMESPACE __1/' $< > $@
# what the C++ library of 2016 pulled in by itself, or still had
$(O)/gen/cxx/old.h: stubs/old.h
	@mkdir -p $(@D) && cp $< $@
$(O)/gen/%_operator_out.cc: $(A)/%.h
	@mkdir -p $(@D) && python3 $(A)/tools/generate-operator-out.py $(A)/$(firstword $(subst /, ,$*)) $< > $@
# The NDK's C++ library with the names of Android's. The one in Android 7 is too old for today's headers.
$(O)/libc++.a: $(SYS)/usr/lib/aarch64-linux-android/libc++_static.a $(SYS)/usr/lib/aarch64-linux-android/libc++abi.a
	@mkdir -p $(O)/cxx && cp $^ $(O)/cxx/ && $(BIN)/llvm-nm -j $^ 2>/dev/null | grep 6__ndk1 | sort -u | sed 's/.*/& &/; s/ \(.*\)/ \1/' \
	  | awk '{n=$$2; gsub(/6__ndk1/, "3__1", n); print $$1, n}' > $(O)/cxx/names
	@for f in $(notdir $^); do $(BIN)/llvm-objcopy --redefine-syms=$(O)/cxx/names $(O)/cxx/$$f; done
	@cd $(O)/cxx && printf 'create ../libc++.a\naddlib libc++_static.a\naddlib libc++abi.a\nsave\nend\n' | $(BIN)/llvm-ar -M

# --- compile
define cxx
	@mkdir -p $(@D); $(CXX) $(CXXFL) -MMD -MP -c -o $@ $< || { echo "FAILED $(patsubst $(O)/%,%,$@)"; exit 1; }
endef
$(O)/gen/%.cc.o: $(O)/gen/%.cc | $(GEN)
	$(cxx)
$(O)/vixl/%.o: $(SRC)/external/vixl/src/% | $(GEN)
	$(cxx)
$(O)/core/%.o: $(SRC)/system/core/% | $(GEN)
	$(cxx)
$(O)/stubs/%.o: stubs/% | $(GEN)
	$(cxx)
$(O)/%.S.o: $(A)/%.S | $(GEN)
	@mkdir -p $(@D); $(CC) $(ASFL) -MMD -MP -c -o $@ $<
$(O)/%.o: $(A)/% | $(GEN)
	$(cxx)

# --- link, against Android's own libraries
LINK = @mkdir -p $(OUT); echo "  link $(@F)"; $(CXX) -shared -fuse-ld=lld -nostdlib++ -Wl,-soname,$(@F) -Wl,--no-undefined \
  -Wl,--gc-sections -Wl,-z,max-page-size=16384 -Wl,--build-id=sha1 -Wl,--exclude-libs,ALL -Wl,--hash-style=both -Wl,-Bsymbolic -L$(OUT) -L$(LIB)
$(OUT)/libart.so: $(RUNTIME) $(BASE) $(CXXLIB)
	$(LINK) -Wl,--keep-unique,__jit_debug_register_code -o $@ $^ -lnativehelper -lnativebridge -lnativeloader -lsigchain -lbacktrace \
	  -llz4 -lutils -lcutils -llog -l:libz.so -ldl
$(OUT)/libart-compiler.so: $(COMPILER) $(VIXL) $(CXXLIB) $(OUT)/libart.so
	$(LINK) -o $@ $^ -llz4 -llzma -lcutils -llog -ldl
$(OUT)/libopenjdkjvm.so: $(O)/runtime/openjdkjvm/OpenjdkJvm.cc.o $(CXXLIB) $(OUT)/libart.so
	$(LINK) -o $@ $^ -lnativehelper -llog
$(OUT)/dex2oat: $(O)/dex2oat/dex2oat.cc.o $(CXXLIB) $(OUT)/libart.so $(OUT)/libart-compiler.so
	@echo "  link $(@F)"; $(CXX) -pie -fuse-ld=lld -nostdlib++ -Wl,--gc-sections -Wl,-z,max-page-size=16384 -Wl,--exclude-libs,ALL \
	  -L$(LIB) -o $@ $^ -lsigchain -lcutils -llog

clean:
	rm -rf $(O)
.PHONY: all clean patch
.SECONDARY:
-include $(shell find $(O) -name '*.d' 2>/dev/null)

# what is in the repository, so that using the engine doesn't take the NDK and Google's source
prebuilt: all
	@mkdir -p prebuilt; for f in $(OUT)/lib*.so $(OUT)/dex2oat; do $(BIN)/llvm-strip --strip-unneeded -o prebuilt/$$(basename $$f) $$f; done; ls -l prebuilt
.PHONY: prebuilt

# Our change to ART, as one file. art-src-24/ is a git repository whose commits are Google's version.
patch:
	git -C $(SRC) add -N .
	git -C $(SRC) diff > droidcrate.patch
