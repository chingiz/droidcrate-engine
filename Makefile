# Needs only Apple's command line tools.
CFLAGS ?= -O2 -g
CFLAGS += -std=gnu17 -Wall -Wextra -Wno-unused-parameter -Wno-missing-field-initializers -arch arm64 -mmacosx-version-min=14.4
CFLAGS += -DVERSION='"$(shell cat VERSION)"'
SRC := $(wildcard src/*.c) src/entry.S
OBJ := $(patsubst src/%,build/%.o,$(SRC))

all: build/droidcrate-engine build/droidcrate-engine-old build/droidcrate.app/Contents/MacOS/droidcrate

build/droidcrate-engine: $(OBJ)
	$(CC) $(CFLAGS) -o $@ $^ -lcompression -lobjc

# For Android 7 to 9, see src/fork.c. macOS treats it like a program from before macOS 13: it keeps register x18.
build/droidcrate-engine-old: $(filter-out build/fork.c.o,$(OBJ)) build/fork-old.o
	$(CC) -arch arm64 -mmacosx-version-min=14.4 -g -Wl,-platform_version,macos,14.4,12.3 -o $@ $^ -lcompression -lobjc

build/fork-old.o: src/fork.c $(wildcard src/*.h) Makefile VERSION | build
	$(CC) $(CFLAGS) -DKEEP_X18 -c -o $@ $<

# The Mac's camera for Android's apps. An app, because macOS gives the camera to apps.
build/droidcrate.app/Contents/MacOS/droidcrate: mac-camera/main.m mac-camera/Info.plist mac-camera/entitlements.plist camera/dc_frames.h Makefile
	mkdir -p $(@D)
	cp mac-camera/Info.plist build/droidcrate.app/Contents/
	$(CC) -O2 -Wall -Wextra -Wno-unused-parameter -arch arm64 -mmacosx-version-min=14.4 -fobjc-arc -o $@ $< -framework AVFoundation -framework CoreMedia -framework CoreVideo -framework AppKit
	codesign --force --sign - --entitlements mac-camera/entitlements.plist build/droidcrate.app 2>/dev/null

build/%.o: src/% $(wildcard src/*.h) Makefile VERSION | build
	$(CC) $(CFLAGS) -c -o $@ $<

build:
	mkdir -p build

clean:
	rm -rf build

.PHONY: all clean
