# Development only: SwiftShader, which draws with the processor, as Android's OpenGL ES library.
# Source: github.com/google/swiftshader at 103a69bd6c82, the last commit that speaks OpenGL ES itself; get it with ./fetch.sh.
NDK   ?= $(or $(ANDROID_NDK_HOME),$(ANDROID_NDK_ROOT),/opt/homebrew/share/android-ndk)
TOOLS := $(NDK)/toolchains/llvm/prebuilt/darwin-x86_64/bin
CXX   := $(TOOLS)/aarch64-linux-android24-clang++
SRC   := ../../swiftshader-src
OUT   := ../../build/gles
LLVM  := $(SRC)/third_party/llvm-10.0

llvm  := $(shell awk -f llvm-files.awk $(LLVM)/CMakeLists.txt)
wild   = $(patsubst $(SRC)/src/%,%,$(wildcard $(addprefix $(SRC)/src/,$(1))))
ours  := $(call wild,Renderer/*.cpp Shader/*.cpp OpenGL/common/*.cpp OpenGL/compiler/*.cpp OpenGL/compiler/preprocessor/*.cpp OpenGL/libEGL/*.cpp OpenGL/libGLESv2/*.cpp) \
         $(addprefix Common/,CPUID.cpp Configurator.cpp Debug.cpp DebugAndroid.cpp GrallocAndroid.cpp Half.cpp Math.cpp Memory.cpp Resource.cpp SharedLibrary.cpp Socket.cpp Thread.cpp Timer.cpp) \
         $(addprefix Main/,Config.cpp FrameBuffer.cpp FrameBufferAndroid.cpp SwiftConfig.cpp) \
         $(addprefix Reactor/,Assert.cpp CPUID.cpp Debug.cpp ExecutableMemory.cpp LLVMAsm.cpp LLVMJIT.cpp LLVMReactor.cpp Pragma.cpp Reactor.cpp)
ours  := $(filter-out OpenGL/compiler/ossource_win.cpp,$(ours))
objs  := $(patsubst %,$(OUT)/llvm/%.o,$(basename $(llvm))) $(ours:%.cpp=$(OUT)/src/%.o) $(OUT)/window.o

FLAGS := -std=c++17 -O2 -fPIC -fvisibility=hidden -fvisibility-inlines-hidden -ffunction-sections -fdata-sections -fno-exceptions -fno-rtti -DNDEBUG \
         -D_GNU_SOURCE -D__STDC_LIMIT_MACROS -D__STDC_CONSTANT_MACROS -D__STDC_FORMAT_MACROS -w -MMD -MP
INC   := -I$(LLVM)/configs/android/include -I$(LLVM)/llvm/include $(foreach d,lib/Target/AArch64,-I$(LLVM)/llvm/$(d) -I$(LLVM)/configs/common/$(d)) \
         $(foreach d,include lib/IR lib/Transforms/InstCombine,-I$(LLVM)/configs/common/$(d))
SW    := -DLOG_TAG='"swiftshader"' -DANDROID_PLATFORM_SDK_VERSION=24 -DGL_GLEXT_PROTOTYPES -DEGL_EGLEXT_PROTOTYPES -DNO_SANITIZE_FUNCTION= -DREACTOR_ANONYMOUS_MMAP_NAME=swiftshader_jit -DDROIDCRATE_ONE_LIBRARY \
         -Iinclude -idirafter $(SRC)/include/Android -I$(SRC)/include -I$(SRC)/src -I$(SRC)/src/OpenGL

../libGLES_swiftshader.so: $(objs) exports.lds $(OUT)/libhardware.so
	$(CXX) -shared -static-libstdc++ -o $@ $(objs) -Wl,--gc-sections -Wl,--icf=all -Wl,-Bsymbolic -Wl,--version-script=exports.lds -Wl,-soname,$(@F) \
	  -Wl,-z,max-page-size=16384 -Wl,--build-id=none -Wl,--no-undefined -s -L$(OUT) -llog -ldl -lhardware
$(OUT)/llvm/%.o: $(LLVM)/%.cpp ; @mkdir -p $(@D); $(CXX) $(FLAGS) $(INC) -c -o $@ $<
$(OUT)/llvm/%.o: $(LLVM)/%.c ; @mkdir -p $(@D); $(TOOLS)/aarch64-linux-android24-clang -O2 -fPIC -fvisibility=hidden -D_GNU_SOURCE -w $(INC) -c -o $@ $<
$(OUT)/src/%.o: $(SRC)/src/%.cpp ; @mkdir -p $(@D); $(CXX) $(FLAGS) $(SW) $(INC) -c -o $@ $<
$(OUT)/window.o: window.cpp ; @mkdir -p $(@D); $(CXX) $(FLAGS) $(SW) -c -o $@ $<
# Stands in for Android's own library, only to build
$(OUT)/libhardware.so: ; @mkdir -p $(@D); echo 'int hw_get_module(void) { return 0; }' | $(TOOLS)/aarch64-linux-android24-clang -x c -shared -Wl,-soname,libhardware.so -o $@ -
patch: ; git -C $(SRC) diff > droidcrate.patch
objects: $(objs)
.PHONY: objects patch
-include $(objs:.o=.d)
