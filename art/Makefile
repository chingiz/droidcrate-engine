# Development only: rebuild Android's runtime (ART) with the Android NDK, so that its heap can live
# above 4 GB (see art/README.md). Needs art-src/ (scripts/fetch-art.sh) and rootfs-35/ (scripts/setup.sh). All of this
# works for Android 16, too: with API=36, and art-src-36/, rootfs-36/ and art/36/ in place of these folders.
#   make -C art          build the libraries into build/art/out
#   make -C art patch    save the changes made in art-src/ as droidcrate.patch
#   make -C art install  put them into rootfs-35/ (the originals are kept as *.orig)
NDK   ?= /opt/homebrew/share/android-ndk
BIN   := $(NDK)/toolchains/llvm/prebuilt/darwin-x86_64/bin
SYS   := $(NDK)/toolchains/llvm/prebuilt/darwin-x86_64/sysroot
API   ?= 35
ifeq ($(API),35)
  SRC := ../art-src
  O   := ../build/art
  OWN := .
else
  SRC := ../art-src-$(API)
  O   := ../build/art-$(API)
  OWN := $(API)
endif
A     := $(SRC)/art
OUT   := $(O)/out
ROOT  := ../rootfs-$(API)
ARTFS := $(ROOT)/apex/com.android.art/lib64
MAKEFLAGS += -j$(shell sysctl -n hw.ncpu)

CC  := $(BIN)/clang --target=aarch64-linux-android35
CXX := $(BIN)/clang++ --target=aarch64-linux-android35

# What Android's build passes to ART (build/art.go, build/Android.bp), for a 64-bit Arm phone.
# Garbage collector: concurrent copying with read barriers, because macOS has no userfaultfd.
DEFS = $(LIBARTDEF) -DNDEBUG -DART_TARGET -DART_TARGET_ANDROID -DART_ENABLE_CODEGEN_arm64 \
  -DART_DEFAULT_GC_TYPE_IS_CMC -DART_USE_READ_BARRIER=1 -DART_READ_BARRIER_TYPE_IS_BAKER=1 \
  -DART_USE_GENERATIONAL_CC=1 -DART_USE_GENERATIONAL_GC=1 -DART_USE_TLAB=1 -DART_PAGE_SIZE_AGNOSTIC=1 -DUSE_D8_DESUGAR=1 \
  -DART_STACK_OVERFLOW_GAP_arm=8192 -DART_STACK_OVERFLOW_GAP_arm64=8192 -DART_STACK_OVERFLOW_GAP_riscv64=8192 \
  -DART_STACK_OVERFLOW_GAP_x86=8192 -DART_STACK_OVERFLOW_GAP_x86_64=8192 -DART_FRAME_SIZE_LIMIT=1744 \
  -DART_BASE_ADDRESS=0x70000000 '-DART_BASE_ADDRESS_MIN_DELTA=(-0x1000000)' -DART_BASE_ADDRESS_MAX_DELTA=0x1000000 \
  -DVIXL_INCLUDE_TARGET_AARCH64 -DVIXL_CODE_BUFFER_MALLOC -DINCFS_SUPPORT_DISABLED=1 -DZLIB_CONST -DFMT_CONSTEVAL= $(EXTRA)

# Android's C++ library calls its namespace std::__1, the NDK's std::__ndk1: same library, other name.
INC := -nostdinc++ -I$(O)/gen/cxx -isystem $(SYS)/usr/include/c++/v1 -I$(O)/gen -Istubs -Istubs/x/y \
  $(addprefix -I$(A)/,runtime compiler compiler/export compiler/jit libartbase libdexfile libdexfile/external/include libprofile \
    libelffile cmdline sigchainlib disassembler dex2oat dex2oat/include libartpalette/include libnativebridge/include \
    libnativeloader/include tools/cpp-define-generator dt_fd_forward/export adbconnection openjdkjvmti openjdkjvmti/include .) \
  $(addprefix -I$(SRC)/,system/libbase/include libnativehelper/include_jni libnativehelper/header_only_include libnativehelper/include \
    libnativehelper/include_platform libnativehelper/include_platform_header_only \
    system/unwinding/libunwindstack/include system/libziparchive/include system/libziparchive/incfs_support/include \
    system/libprocinfo/include system/logging/liblog/include system/core/libcutils/include system/core/libutils/include \
    system/core/libprocessgroup/include external/lz4/lib external/lzma/C external/dlmalloc external/fmtlib/include \
    external/tinyxml2 packages/modules/adb/libs/adbconnection/include external/cpu_features/include external/vixl/src external/vixl/src/aarch64 bionic/libc/platform)

OPT    := -O2 -g1 -fPIC -ffunction-sections -fdata-sections -fstrict-aliasing -fvisibility=protected \
  -fno-omit-frame-pointer -Wno-everything -Werror=return-type \
  -ftrivial-auto-var-init=zero -ffp-contract=off  # Android builds everything with these two, and ART relies on both
CXXFL  = $(OPT) $(DEFS) $(INC) -std=gnu++20 -fno-rtti -fno-exceptions
ASFL   = $(DEFS) $(INC) -fPIC -Wno-everything

list    = $(shell ./sources.py $(A)/$(1)/Android.bp $(2))
objects = $(patsubst %,$(O)/$(1)/%.o,$(call list,$(1),$(2)))
operators = $(patsubst %,$(O)/gen/$(1)/%.operator_out.cc.o,$(call list,$(1),$(2)))

BASE    := $(call objects,libartbase,libartbase_defaults) $(call operators,libartbase,art_libartbase_operator_srcs) \
  $(patsubst %,$(O)/zip/%.o,zip_archive.cc zip_archive_stream_entry.cc zip_cd_entry_map.cc zip_error.cpp zip_writer.cc) $(O)/xml/tinyxml2.cpp.o
DEX     := $(call objects,libdexfile,libdexfile_defaults) $(call operators,libdexfile,dexfile_operator_srcs)
PROFILE := $(call objects,libprofile,libprofile_defaults)
ELFFILE := $(call objects,libelffile,libelffile-defaults)
VIXL    := $(patsubst $(SRC)/external/vixl/src/%,$(O)/vixl/%.o,$(wildcard $(SRC)/external/vixl/src/*.cc $(SRC)/external/vixl/src/aarch64/*.cc))
RUNTIME := $(filter-out %/metrics/statsd.cc.o,$(call objects,runtime,libart-runtime_common_defaults)) \
  $(call operators,runtime,art_operator_srcs) $(O)/gen/mterp_arm64ng.S.o $(O)/stubs/statsd_none.cc.o
# (two files that both Arm sizes share are only listed for the 32-bit one)
JIT     := $(call objects,compiler,libart-compiler-defaults) $(patsubst %,$(O)/compiler/optimizing/%.cc.o,instruction_simplifier_shared nodes_shared) \
  $(call operators,compiler,art_compiler_operator_srcs) $(VIXL)
CXXCFG  := $(O)/gen/cxx/__config_site $(O)/gen/cxx/__configuration/availability.h
GEN     := $(CXXCFG) $(O)/gen/asm_defines.h
LIBS    := $(addprefix $(OUT)/,libartbase.so libdexfile.so libprofile.so libart.so libopenjdkjvm.so libadbconnection.so libopenjdkjvmti.so)
COMPILER := $(call objects,dex2oat,libart-dex2oat-defaults) $(patsubst %,$(O)/dex2oat/linker/%.cc.o,arm64/relative_patcher_arm64 arm/relative_patcher_arm_base) \
  $(call operators,dex2oat,art_dex2oat_operator_srcs) $(call objects,dex2oat,dex2oat-defaults) $(O)/stubs/sha1.cc.o

all: $(LIBS) $(OUT)/dex2oat64

# only the runtime itself is "inside" libart
$(RUNTIME) $(O)/gen/asm_defines.h: LIBARTDEF := -DBUILDING_LIBART

# --- generated files
$(O)/gen/cxx/__config_site: $(SYS)/usr/include/c++/v1/__config_site
	@mkdir -p $(@D) && sed 's/_LIBCPP_ABI_NAMESPACE __ndk1/_LIBCPP_ABI_NAMESPACE __1/' $< > $@
# Android's C++ library is a little older than the NDK's: keep the one function it lacks inline
$(O)/gen/cxx/__configuration/availability.h: $(SYS)/usr/include/c++/v1/__configuration/availability.h
	@mkdir -p $(@D) && sed 's/\(_LIBCPP_AVAILABILITY_HAS_HASH_MEMORY\) .*/\1 0/' $< > $@
$(O)/gen/asm_defines.h: $(A)/tools/cpp-define-generator/asm_defines.cc $(CXXCFG)
	$(CXX) $(CXXFL) -MMD -MT $@ -MF $(O)/gen/asm_defines.d -S -o $(O)/gen/asm_defines.s $<
	python3 $(A)/tools/cpp-define-generator/make_header.py $(O)/gen/asm_defines.s > $@.tmp && mv $@.tmp $@
$(O)/gen/mterp_arm64ng.S: $(wildcard $(A)/runtime/interpreter/mterp/arm64ng/*.S)
	python3 $(A)/runtime/interpreter/mterp/gen_mterp.py $@ $^
$(O)/gen/%.operator_out.cc: $(A)/%
	@mkdir -p $(@D) && python3 $(A)/tools/generate_operator_out.py $(A)/$(firstword $(subst /, ,$*)) $< > $@

# --- compile
define cxx
	@mkdir -p $(@D); echo "  $(patsubst $(O)/%,%,$@)"; $(CXX) $(CXXFL) -MMD -MP -c -o $@ $<
endef
$(O)/gen/%.cc.o: $(O)/gen/%.cc | $(GEN)
	$(cxx)
$(O)/zip/%.o: $(SRC)/system/libziparchive/% | $(GEN)
	$(cxx)
$(O)/xml/%.o: $(SRC)/external/tinyxml2/% | $(GEN)
	$(cxx)
$(O)/vixl/%.o: $(SRC)/external/vixl/src/% | $(GEN)
	$(cxx)
$(O)/stubs/%.o: stubs/% | $(GEN)
	$(cxx)
$(O)/%.S.o: $(A)/%.S | $(GEN)
	@mkdir -p $(@D); echo "  $*.S"; $(CC) $(ASFL) -MMD -MP -c -o $@ $<
$(O)/gen/%.S.o: $(O)/gen/%.S | $(GEN)
	@mkdir -p $(@D); echo "  gen/$*.S"; $(CC) $(ASFL) -I$(A)/runtime -MMD -MP -c -o $@ $<
$(O)/%.o: $(A)/% | $(GEN)
	$(cxx)

# --- link, against Android's own libraries
LINK = @mkdir -p $(OUT); echo "  link $(@F)"; $(CXX) -shared -fuse-ld=lld -nostdlib++ -Wl,-soname,$(@F) -Wl,--no-undefined \
  -Wl,--gc-sections -Wl,-z,max-page-size=16384 -Wl,--build-id=sha1 -Wl,--exclude-libs,ALL -L$(OUT) -L$(ARTFS) -L$(ROOT)/apex/com.android.adbd/lib64 -L$(ROOT)/system/lib64 -L$(ROOT)/apex/com.android.runtime/lib64/bionic
$(OUT)/libartbase.so: $(BASE)
	$(LINK) -o $@ $^ -lartpalette -lbase -llog -l:libz.so -l:libc++.so
$(OUT)/libdexfile.so: $(DEX) $(OUT)/libartbase.so
	$(LINK) -o $@ $^ -lartpalette -lbase -llog -l:libz.so -l:libc++.so
$(OUT)/libprofile.so: $(PROFILE) $(OUT)/libartbase.so $(OUT)/libdexfile.so
	$(LINK) -o $@ $^ -lartpalette -lbase -llog -l:libz.so -l:libc++.so
$(OUT)/libart.so: $(RUNTIME) $(JIT) $(ELFFILE) $(OUT)/libartbase.so $(OUT)/libdexfile.so $(OUT)/libprofile.so
	$(LINK) -Wl,--keep-unique,__jit_debug_register_code -Wl,--keep-unique,__dex_debug_register_code -o $@ $^ \
	  -lartpalette -lbase -llog -llz4 -llzma -lnativebridge -lnativeloader -lsigchain -lunwindstack -ldl_android -l:libz.so -l:libc++.so
$(OUT)/libopenjdkjvm.so: $(O)/openjdkjvm/OpenjdkJvm.cc.o $(OUT)/libart.so $(OUT)/libartbase.so
	$(LINK) -o $@ $^ -lbase -llog -lnativehelper -l:libc++.so

# the two that debuggers use look into the runtime's objects as well
$(OUT)/libadbconnection.so: $(call objects,adbconnection,adbconnection-defaults) $(OUT)/libart.so $(OUT)/libartbase.so
	$(LINK) -o $@ $^ -lbase -llog -ladbconnection_client -l:libc++.so
$(OUT)/libopenjdkjvmti.so: $(call objects,openjdkjvmti,libopenjdkjvmti_defaults) $(OUT)/libart.so $(OUT)/libartbase.so $(OUT)/libdexfile.so
	$(LINK) -o $@ $^ -lbase -llog -l:libc++.so

# the compiler that works ahead of time, a program
$(OUT)/dex2oat64: $(COMPILER) $(ELFFILE) $(OUT)/libart.so $(OUT)/libartbase.so $(OUT)/libdexfile.so $(OUT)/libprofile.so
	@echo "  link $(@F)"; $(CXX) -pie -fuse-ld=lld -nostdlib++ -Wl,--gc-sections -Wl,-z,max-page-size=16384 -Wl,--exclude-libs,ALL \
	  -L$(ARTFS) -L$(ROOT)/system/lib64 -L$(ROOT)/apex/com.android.runtime/lib64/bionic -o $@ $^ -lartpalette -lbase -llog -llz4 -llzma -lsigchain -l:libz.so -l:libc++.so

install: all
	API=$(API) ../scripts/install-parts.sh $(OUT)
# what is in the repository, so that using the engine doesn't take the NDK and Google's source
prebuilt: all
	@mkdir -p $(OWN)/prebuilt; for f in $(OUT)/lib*.so $(OUT)/dex2oat64; do $(BIN)/llvm-strip --strip-unneeded -o $(OWN)/prebuilt/$$(basename $$f) $$f; done; ls -l $(OWN)/prebuilt
clean:
	rm -rf $(O)
.PHONY: all install prebuilt clean
# the generated sources are kept, so that errors point at a real file
.SECONDARY:
-include $(shell find $(O) -name '*.d' 2>/dev/null)

# Our change to ART, as one file. art-src/ is a git repository whose commits are Google's version.
patch:
	git -C $(SRC) add -N .
	git -C $(SRC) diff > $(OWN)/droidcrate.patch
.PHONY: patch
