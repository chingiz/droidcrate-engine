# Development only: SwiftShader's Vulkan, which draws with the processor, as Android's Vulkan driver.
# Its source is that of ../gles; get it with ../gles/fetch.sh. LLVM, which both use, is built there.
NDK   ?= $(or $(ANDROID_NDK_HOME),$(ANDROID_NDK_ROOT),/opt/homebrew/share/android-ndk)
TOOLS := $(NDK)/toolchains/llvm/prebuilt/darwin-x86_64/bin
CXX   := $(TOOLS)/aarch64-linux-android29-clang++
CC    := $(TOOLS)/aarch64-linux-android29-clang
SRC   := ../../swiftshader-src
OUT   := ../../build/vulkan
LLVM  := $(SRC)/third_party/llvm-10.0
SPV   := $(SRC)/third_party/SPIRV-Tools
SPVH  := $(SRC)/third_party/SPIRV-Headers/include
MARL  := $(SRC)/third_party/marl
ASTC  := $(SRC)/third_party/astc-encoder/Source

llvm  := $(shell awk -f ../gles/llvm-files.awk $(LLVM)/CMakeLists.txt)
wild   = $(patsubst $(SRC)/%,%,$(wildcard $(addprefix $(SRC)/,$(1))))
ours  := $(addprefix src/System/,Build.cpp Configurator.cpp CPUID.cpp Debug.cpp Half.cpp Linux/MemFd.cpp Math.cpp Memory.cpp Socket.cpp SwiftConfig.cpp Timer.cpp) \
         $(call wild,src/Device/*.cpp src/Pipeline/*.cpp src/Vulkan/*.cpp) src/WSI/HeadlessSurfaceKHR.cpp src/WSI/VkSurfaceKHR.cpp \
         $(addprefix src/Reactor/,Assert.cpp CPUID.cpp Debug.cpp ExecutableMemory.cpp LLVMJIT.cpp LLVMReactor.cpp Pragma.cpp Reactor.cpp) \
         $(call wild,third_party/astc-encoder/Source/*.cpp) \
         $(addprefix third_party/marl/src/,debug.cpp memory.cpp scheduler.cpp thread.cpp trace.cpp)
spv   := $(call wild,$(addprefix third_party/SPIRV-Tools/source/,*.cpp util/*.cpp val/*.cpp opt/*.cpp))
objs  := $(patsubst %,../../build/gles/llvm/%.o,$(basename $(llvm))) $(ours:%.cpp=$(OUT)/%.o) $(spv:%.cpp=$(OUT)/%.o) \
         $(OUT)/osfiber.o $(OUT)/osfiber_asm.o $(OUT)/android.o $(OUT)/memory.o $(OUT)/buffer.o

FLAGS := -std=c++17 -O2 -fPIC -fvisibility=hidden -fvisibility-inlines-hidden -ffunction-sections -fdata-sections -fno-exceptions -fno-rtti -DNDEBUG \
         -D_GNU_SOURCE -D__STDC_LIMIT_MACROS -D__STDC_CONSTANT_MACROS -D__STDC_FORMAT_MACROS -w -MMD -MP
INC   := -I$(LLVM)/configs/android/include -I$(LLVM)/llvm/include -I$(LLVM)/configs/common/include
SW    := -DLOG_TAG='"swiftshader"' -DANDROID_PLATFORM_SDK_VERSION=10000 -DNO_SANITIZE_FUNCTION= -DREACTOR_ANONYMOUS_MMAP_NAME=swiftshader_jit \
         -DSWIFTSHADER_EXTERNAL_MEMORY_ANDROID_HARDWARE_BUFFER -DSWIFTSHADER_ENABLE_ASTC -DVK_USE_PLATFORM_ANDROID_KHR '-DVK_EXPORT=__attribute__((visibility("default")))' \
         -Iinclude -I../gles/include -idirafter $(SRC)/include/Android -I$(SRC)/include -I$(SRC)/src -I$(SRC)/src/Vulkan -I$(MARL)/include -I$(SPV)/include -I$(SPVH) -I$(ASTC)
gen   := $(OUT)/spv/done

../vulkan.droidcrate.so: $(objs)
	$(CXX) -shared -static-libstdc++ -o $@ $(objs) -Wl,--gc-sections -Wl,--icf=all -Wl,-Bsymbolic -Wl,--version-script=$(SRC)/src/Vulkan/android_vk_swiftshader.lds \
	  -Wl,-soname,$(@F) -Wl,-z,max-page-size=16384 -Wl,--build-id=none -Wl,--no-undefined -s -llog -ldl -lnativewindow
../../build/gles/llvm/%.o: ; $(MAKE) -C ../gles $@
$(OUT)/third_party/SPIRV-Tools/%.o: $(SPV)/%.cpp $(gen) ; @mkdir -p $(@D); $(CXX) $(FLAGS) -I$(OUT)/spv -I$(SPV) -I$(SPV)/source -I$(SPV)/include -I$(SPVH) -I$(SPVH)/spirv/unified1 -c -o $@ $<
$(OUT)/%.o: $(SRC)/%.cpp $(gen) ; @mkdir -p $(@D); $(CXX) $(FLAGS) $(SW) $(INC) -c -o $@ $<
$(OUT)/android.o: android.cpp ; @mkdir -p $(@D); $(CXX) $(FLAGS) $(SW) -c -o $@ $<
$(OUT)/buffer.o: ../buffer.c ../buffer.h ; @mkdir -p $(@D); $(CC) -O2 -fPIC -fvisibility=hidden -c -o $@ $<
$(OUT)/memory.o: memory.c ../buffer.h ; @mkdir -p $(@D); $(CC) -O2 -fPIC -fvisibility=hidden -c -o $@ $<
$(OUT)/osfiber.o: $(MARL)/src/osfiber_aarch64.c ; @mkdir -p $(@D); $(CC) -O2 -fPIC -fvisibility=hidden -I$(MARL)/include -c -o $@ $<
$(OUT)/osfiber_asm.o: $(MARL)/src/osfiber_asm_aarch64.S ; @mkdir -p $(@D); $(CC) -fPIC -c -o $@ $<

# The tables of SPIR-V's words, which its tools make from their description
G := $(SPVH)/spirv/unified1
TAB := python3 $(SPV)/utils/generate_grammar_tables.py
vendor = $(TAB) --extinst-vendor-grammar=$(G)/extinst.$(1).grammar.json --vendor-insts-output=$(@D)/$(1).insts.inc --vendor-operand-kind-prefix=$(2)
core := --spirv-core-grammar=$(G)/spirv.core.grammar.json --extinst-debuginfo-grammar=$(G)/extinst.debuginfo.grammar.json --extinst-cldebuginfo100-grammar=$(G)/extinst.opencl.debuginfo.100.grammar.json
$(gen): $(wildcard $(SPV)/utils/*.py)
	@mkdir -p $(@D)
	$(call vendor,spv-amd-gcn-shader,)
	$(call vendor,debuginfo,)
	$(call vendor,spv-amd-shader-ballot,)
	$(call vendor,spv-amd-shader-explicit-vertex-parameter,)
	$(call vendor,spv-amd-shader-trinary-minmax,)
	$(call vendor,opencl.debuginfo.100,CLDEBUG100_)
	$(call vendor,nonsemantic.clspvreflection,)
	$(call vendor,nonsemantic.shader.debuginfo.100,SHDEBUG100_)
	$(TAB) $(core) --core-insts-output=$(@D)/core.insts-unified1.inc --operand-kinds-output=$(@D)/operand.kinds-unified1.inc
	$(TAB) $(core) --extension-enum-output=$(@D)/extension_enum.inc --enum-string-mapping-output=$(@D)/enum_string_mapping.inc
	$(TAB) --extinst-opencl-grammar=$(G)/extinst.opencl.std.100.grammar.json --opencl-insts-output=$(@D)/opencl.std.insts.inc
	$(TAB) --extinst-glsl-grammar=$(G)/extinst.glsl.std.450.grammar.json --glsl-insts-output=$(@D)/glsl.std.450.insts.inc
	python3 $(SPV)/utils/generate_registry_tables.py --xml=$(SPVH)/spirv/spir-v.xml --generator-output=$(@D)/generators.inc
	echo '"SwiftShader", "SPIRV-Tools of SwiftShader"' > $(@D)/build-version.inc
	touch $@
.PHONY: objects
objects: $(objs)
-include $(filter $(OUT)/%,$(objs:.o=.d))
