// The display itself, for both forms of its driver (hwcomposer.c, display.cpp)
#pragma once
#include <stdbool.h>
#include <stdint.h>
#include "buffer.h"

struct screen {
    int width, height, dpi, fps;
    void (*again)(void);           // a window has come: it needs a picture
    void (*tick)(int64_t when);    // the start of a new picture's time, only while ticking
};
#ifdef __cplusplus
extern "C" {
#endif
extern struct screen screen;
void screen_start(void);           // reads the size and starts; `again` and `tick` have to be set
bool screen_seen(void);            // is a window there?
void screen_ticking(bool on);
void screen_show(struct buffer *); // give the window a picture, and wait until it is done with it
#ifdef __cplusplus
}
#endif
