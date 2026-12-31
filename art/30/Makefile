# Development only: rebuild the runtime (ART) of Android 11 or 10 with the Android NDK, so that its heap can live above 4 GB
# (see ../README.md). Needs art-src-30/ (scripts/fetch-art.sh 30) and rootfs-30/ (scripts/setup.sh --api 30).
#   make -C art/30             build the libraries into build/art-30/out
#   make -C art/30 prebuilt    the same, and put them into art/30/prebuilt/
#   make -C art/30 patch       save the changes made in art-src-30/ as droidcrate.patch
# With API=29 all of this is for Android 10.
NDK   ?= /opt/homebrew/share/android-ndk
BIN   := $(NDK)/toolchains/llvm/prebuilt/darwin-x86_64/bin
SYS   := $(NDK)/toolchains/llvm/prebuilt/darwin-x86_64/sysroot
API   ?= 30
SRC   := ../../art-src-$(API)
A     := $(SRC)/art
O     := ../../build/art-$(API)
OUT   := $(O)/out
OWN   := ../$(API)
ROOT  ?= ../../rootfs-$(API)
# Android 10 has its runtime and its C library in one package
ARTFS := $(ROOT)/apex/$(if $(filter 29,$(API)),com.android.runtime,com.android.art)/lib64
DEX2OAT := $(if $(filter 29,$(API)),dex2oat,dex2oat64)
MAKEFLAGS += -j$(shell sysctl -n hw.ncpu)

CC  := $(BIN)/clang --target=aarch64-linux-android$(API)
CXX := $(BIN)/clang++ --target=aarch64-linux-android$(API)

# What Android's build passes to ART (build/art.go, build/Android.bp), for a 64-bit Arm phone.
DEFS = $(LIBARTDEF) -DNDEBUG -DART_TARGET -DART_TARGET_ANDROID -DART_ENABLE_CODEGEN_arm64 -DART_DEFAULT_GC_TYPE_IS_CMS -DIMT_SIZE=43 \
  -DART_USE_READ_BARRIER=1 -DART_READ_BARRIER_TYPE_IS_BAKER=1 -DART_USE_GENERATIONAL_CC=1 -DART_DEFAULT_COMPACT_DEX_LEVEL=fast -DUSE_D8_DESUGAR=1 \
  -DART_STACK_OVERFLOW_GAP_arm=8192 -DART_STACK_OVERFLOW_GAP_arm64=8192 -DART_STACK_OVERFLOW_GAP_x86=8192 -DART_STACK_OVERFLOW_GAP_x86_64=8192 \
  -DART_STACK_OVERFLOW_GAP_mips=16384 -DART_STACK_OVERFLOW_GAP_mips64=16384 -DART_FRAME_SIZE_LIMIT=1736 \
  -DART_BASE_ADDRESS=0x70000000 '-DART_BASE_ADDRESS_MIN_DELTA=(-0x1000000)' -DART_BASE_ADDRESS_MAX_DELTA=0x1000000 \
  -DVIXL_INCLUDE_TARGET_AARCH64 -DVIXL_CODE_BUFFER_MALLOC -DZLIB_CONST -DBIONIC_IOCTL_NO_SIGNEDNESS_OVERLOAD $(EXTRA)

# Android's C++ library calls its namespace std::__1, the NDK's std::__ndk1: same library, other name.
INC := -nostdinc++ -I$(O)/gen/cxx -isystem $(SYS)/usr/include/c++/v1 -I$(O)/gen -Istubs \
  $(addprefix -I$(A)/,runtime compiler compiler/export libartbase libdexfile libdexfile/external/include libprofile libelffile cmdline sigchainlib \
    disassembler dex2oat dex2oat/include dexlayout profman libartpalette/include libnativebridge/include libnativeloader/include \
    tools/cpp-define-generator dt_fd_forward/export adbconnection openjdkjvmti openjdkjvmti/include .) \
  $(addprefix -I$(SRC)/,libnativehelper/include_jni libnativehelper/header_only_include libnativehelper/include libnativehelper/include/nativehelper libnativehelper/platform_include \
    $(addprefix system/core/,base/include include libnativebridge/include libnativeloader/include libziparchive/include libprocinfo/include \
      libbacktrace/include libunwindstack/include liblog/include libcutils/include libutils/include libprocessgroup/include adb/libs/adbconnection/include) \
    external/lz4/lib external/lzma/C external/fmtlib/include external/tinyxml2 external/cpu_features/include external/vixl/src \
    external/vixl/src/aarch64 bionic/libc/platform) $(if $(filter 29,$(API)),-idirafter $(SRC)/bionic/libc/private -idirafter $(SRC)/bionic/libc) -I../stubs

OPT    := -O2 -g1 -fPIC -ffunction-sections -fdata-sections -fno-strict-aliasing -fvisibility=protected -fno-omit-frame-pointer \
  -Wno-everything -Werror=return-type -ftrivial-auto-var-init=zero -ffp-contract=off
CXXFL  = $(OPT) $(DEFS) $(INC) -std=gnu++17 -fno-rtti -fno-exceptions -include $(O)/gen/cxx/old.h
ASFL   = $(DEFS) $(INC) -fPIC -Wno-everything

list      = $(shell ../sources.py $(A)/$(1)/Android.bp $(2))
objects   = $(patsubst %,$(O)/$(1)/%.o,$(call list,$(1),$(2)))
operators = $(patsubst %,$(O)/gen/$(1)/%.operator_out.cc.o,$(call list,$(1),$(2)))

LZMA     := 7zAlloc 7zArcIn 7zBuf2 7zBuf 7zCrc 7zCrcOpt 7zDec 7zFile 7zStream Aes AesOpt Alloc Bcj2 Bra86 Bra BraIA64 CpuArch Delta LzFind Lzma2Dec \
  Lzma2Enc Lzma86Dec Lzma86Enc LzmaDec LzmaEnc LzmaLib Ppmd7 Ppmd7Dec Ppmd7Enc Sha256 Sort Xz XzCrc64 XzCrc64Opt XzDec XzEnc XzIn
BASE     := $(call objects,libartbase,libartbase_defaults) $(call operators,libartbase,art_libartbase_operator_srcs) \
  $(patsubst %,$(O)/lz4/%.c.o,lz4 lz4hc) $(patsubst %,$(O)/lzma/%.c.o,$(LZMA))
DEX      := $(call objects,libdexfile,libdexfile_defaults) $(call operators,libdexfile,dexfile_operator_srcs)
PROFILE  := $(call objects,libprofile,libprofile_defaults)
ELFFILE  := $(call objects,libelffile,libelffile-defaults)
VIXL     := $(patsubst $(SRC)/external/vixl/src/%,$(O)/vixl/%.o,$(wildcard $(SRC)/external/vixl/src/*.cc $(SRC)/external/vixl/src/aarch64/*.cc))
RUNTIME  := $(call objects,runtime,libart_defaults) $(call operators,runtime,art_operator_srcs) $(O)/gen/mterp_arm64.S.o
# (two files that both Arm sizes share are only listed for the 32-bit one)
JIT      := $(call objects,compiler,libart-compiler-defaults) $(patsubst %,$(O)/compiler/optimizing/%.cc.o,instruction_simplifier_shared nodes_shared) \
  $(call operators,compiler,art_compiler_operator_srcs) $(VIXL)
COMPILER := $(call objects,dex2oat,libart-dex2oat-defaults) $(patsubst %,$(O)/dex2oat/linker/%.cc.o,arm64/relative_patcher_arm64 arm/relative_patcher_arm_base) \
  $(call operators,dex2oat,art_dex2oat_operator_srcs) $(call objects,dex2oat,dex2oat-defaults) $(O)/dex2oat/dex2oat.cc.o $(O)/stubs/sha1.cc.o
CXXLIB   := $(O)/libc++.a
GEN      := $(O)/gen/cxx/__config_site $(O)/gen/cxx/old.h $(O)/gen/asm_defines.h

all: $(addprefix $(OUT)/,libartbase.so libdexfile.so libprofile.so libart.so libart-compiler.so libopenjdkjvm.so libadbconnection.so libopenjdkjvmti.so $(DEX2OAT))

$(RUNTIME) $(O)/gen/asm_defines.h: LIBARTDEF := -DBUILDING_LIBART

# --- generated files
$(O)/gen/cxx/__config_site: $(SYS)/usr/include/c++/v1/__config_site
	@mkdir -p $(@D) && sed 's/_LIBCPP_ABI_NAMESPACE __ndk1/_LIBCPP_ABI_NAMESPACE __1/' $< > $@
# what the C++ library of those years pulled in by itself
$(O)/gen/cxx/old.h: stubs/old.h
	@mkdir -p $(@D) && cp $< $@
$(O)/gen/asm_defines.h: $(A)/tools/cpp-define-generator/asm_defines.cc $(O)/gen/cxx/__config_site $(O)/gen/cxx/old.h
	$(CXX) $(CXXFL) -MMD -MT $@ -MF $(O)/gen/asm_defines.d -S -o $(O)/gen/asm_defines.s $<
	python3 $(A)/tools/cpp-define-generator/make_header.py $(O)/gen/asm_defines.s > $@.tmp && mv $@.tmp $@
$(O)/gen/mterp_arm64.S: $(wildcard $(A)/runtime/interpreter/mterp/arm64/*.S)
	python3 $(A)/runtime/interpreter/mterp/gen_mterp.py $@ $^
$(O)/gen/%.operator_out.cc: $(A)/%
	@mkdir -p $(@D) && python3 $(A)/tools/generate_operator_out.py $(A)/$(firstword $(subst /, ,$*)) $< > $@
# The NDK's C++ library with the names of Android's. The one in these Androids is too old for today's headers.
$(CXXLIB): $(SYS)/usr/lib/aarch64-linux-android/libc++_static.a $(SYS)/usr/lib/aarch64-linux-android/libc++abi.a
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
$(O)/lz4/%.c.o: $(SRC)/external/lz4/lib/%.c
	@mkdir -p $(@D); $(CC) -O2 -fPIC -Wno-everything -c -o $@ $<
$(O)/lzma/%.c.o: $(SRC)/external/lzma/C/%.c
	@mkdir -p $(@D); $(CC) -O2 -fPIC -Wno-everything -D_7ZIP_ST -c -o $@ $<
$(O)/stubs/%.o: ../stubs/% | $(GEN)
	$(cxx)
$(O)/gen/%.S.o: $(O)/gen/%.S | $(GEN)
	@mkdir -p $(@D); $(CC) $(ASFL) -MMD -MP -c -o $@ $<
$(O)/%.S.o: $(A)/%.S | $(GEN)
	@mkdir -p $(@D); $(CC) $(ASFL) -MMD -MP -c -o $@ $<
$(O)/%.o: $(A)/% | $(GEN)
	$(cxx)

# --- link, against Android's own libraries
# (Android 10's crash reports and stack traces need code at the same place in the file as in memory, as in Google's libraries)
, := ,
FLAGS := -fuse-ld=lld -nostdlib++ -Wl,--gc-sections -Wl,-z,max-page-size=16384 -Wl,--exclude-libs,ALL -Wl,--allow-shlib-undefined $(if $(filter 29,$(API)),-Wl$(,)-z$(,)separate-loadable-segments) \
  -L$(OUT) -L$(ARTFS) -L$(ROOT)/apex/com.android.adbd/lib64 -L$(ROOT)/system/lib64 -L$(ROOT)/apex/com.android.runtime/lib64/bionic
LINK = @mkdir -p $(OUT); echo "  link $(@F)"; $(CXX) -shared -Wl,-soname,$(@F) -Wl,--no-undefined -Wl,--build-id=sha1 $(FLAGS)
$(addprefix $(OUT)/,libartbase.so libdexfile.so libprofile.so libart.so libart-compiler.so libopenjdkjvm.so libadbconnection.so libopenjdkjvmti.so $(DEX2OAT)): | $(CXXLIB)
$(OUT)/libartbase.so: $(BASE)
	$(LINK) -o $@ $^ -lartpalette -lbase -llog -lziparchive -l:libz.so -l:libc++.so $(CXXLIB)
$(OUT)/libdexfile.so: $(DEX) $(OUT)/libartbase.so
	$(LINK) -o $@ $^ -lartpalette -lbase -llog -lziparchive -l:libz.so -l:libc++.so $(CXXLIB)
$(OUT)/libprofile.so: $(PROFILE) $(OUT)/libartbase.so $(OUT)/libdexfile.so
	$(LINK) -o $@ $^ -lartpalette -lbase -llog -lziparchive -l:libz.so -l:libc++.so $(CXXLIB)
$(OUT)/libart.so: $(RUNTIME) $(ELFFILE) $(OUT)/libartbase.so $(OUT)/libdexfile.so $(OUT)/libprofile.so
	$(LINK) -Wl,--keep-unique,__jit_debug_register_code -Wl,--keep-unique,__dex_debug_register_code -o $@ $^ \
	  -lartpalette -lbase -llog -lbacktrace -ldexfile_external -lnativebridge -lnativeloader -lsigchain -lunwindstack -ldl_android -l:libz.so -l:libc++.so $(CXXLIB)
$(OUT)/libart-compiler.so: $(JIT) $(ELFFILE) $(OUT)/libart.so $(OUT)/libartbase.so $(OUT)/libdexfile.so $(OUT)/libprofile.so
	$(LINK) -o $@ $^ -lartpalette -lbase -llog -l:libc++.so $(CXXLIB)
$(OUT)/libopenjdkjvm.so: $(O)/openjdkjvm/OpenjdkJvm.cc.o $(OUT)/libart.so $(OUT)/libartbase.so
	$(LINK) -o $@ $^ -lbase -llog -lnativehelper -l:libc++.so $(CXXLIB)

# the two that debuggers use look into the runtime's objects as well
$(OUT)/libadbconnection.so: $(call objects,adbconnection,adbconnection-defaults) $(OUT)/libart.so $(OUT)/libartbase.so
	$(LINK) -o $@ $^ -lbase -llog $(if $(filter 30,$(API)),-ladbconnection_client) -l:libc++.so $(CXXLIB)
$(OUT)/libopenjdkjvmti.so: $(call objects,openjdkjvmti,libopenjdkjvmti_defaults) $(OUT)/libart.so $(OUT)/libart-compiler.so $(OUT)/libartbase.so $(OUT)/libdexfile.so
	$(LINK) -o $@ $^ -lart-dexlayout -lbase -llog -l:libc++.so $(CXXLIB)

# the compiler that works ahead of time, a program
$(OUT)/$(DEX2OAT): $(COMPILER) $(ELFFILE) $(OUT)/libart.so $(OUT)/libart-compiler.so $(OUT)/libartbase.so $(OUT)/libdexfile.so $(OUT)/libprofile.so
	@echo "  link $(@F)"; $(CXX) -pie $(FLAGS) -o $@ $^ -lart-dexlayout -lartpalette -lbase -llog -lsigchain -lziparchive -l:libz.so -l:libc++.so $(CXXLIB)

# what is in the repository, so that using the engine doesn't take the NDK and Google's source
prebuilt: all
	@mkdir -p $(OWN)/prebuilt; for f in $(OUT)/lib*.so $(OUT)/$(DEX2OAT); do $(BIN)/llvm-strip --strip-unneeded -o $(OWN)/prebuilt/$$(basename $$f) $$f; done; ls -l $(OWN)/prebuilt
clean:
	rm -rf $(O)
.PHONY: all prebuilt clean patch
.SECONDARY:
-include $(shell find $(O) -name '*.d' 2>/dev/null)

# Our change to ART, as one file. The source is a git repository whose commits are Google's version.
patch:
	git -C $(SRC) add -N .
	git -C $(SRC) diff > $(OWN)/droidcrate.patch
