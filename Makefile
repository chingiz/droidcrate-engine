# Needs only Apple's command line tools.
CFLAGS ?= -O2 -g
CFLAGS += -std=gnu17 -Wall -Wextra -Wno-unused-parameter -Wno-missing-field-initializers -arch arm64 -mmacosx-version-min=14.4
CFLAGS += -DVERSION='"$(shell cat VERSION)"'
SRC := $(wildcard src/*.c) src/entry.S
OBJ := $(patsubst src/%,build/%.o,$(SRC))

build/droidcrate-engine: $(OBJ)
	$(CC) $(CFLAGS) -o $@ $^ -lcompression -lobjc

build/%.o: src/% $(wildcard src/*.h) Makefile VERSION | build
	$(CC) $(CFLAGS) -c -o $@ $<

build:
	mkdir -p build

clean:
	rm -rf build

.PHONY: clean
