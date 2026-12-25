// Linux's input events, and our two devices
#pragma once
#include <stdint.h>

struct input_event { int64_t sec, usec; uint16_t type, code; int32_t value; };
enum { EV_SYN = 0, EV_KEY = 1, EV_ABS = 3 };
enum { ABS_MT_SLOT = 0x2f, ABS_MT_POSITION_X = 0x35, ABS_MT_POSITION_Y = 0x36, ABS_MT_TRACKING_ID = 0x39 };
enum { KEY_ESC = 1, KEY_Q = 16, KEY_LEFTSHIFT = 42, KEY_VOLUMEDOWN = 114, KEY_VOLUMEUP = 115, KEY_POWER = 116, KEY_BACK = 158, KEY_HOMEPAGE = 172,
       BTN_TOUCH = 0x14a, KEY_SELECT = 0x161, KEY_APPSELECT = 0x244 };

enum { INPUT_TOUCH, INPUT_KEYS, INPUT_DEVICES };
#define INPUT_FINGERS 10

void input_create(void);                                   // when Android boots
void input_path(int device, char out[1100]);
long input_open(int device, int flags);
long input_ioctl(int fd, uint32_t cmd, uint64_t arg);      // -1000: this isn't an input device
