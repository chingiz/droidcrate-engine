// /dev/input: a touchscreen and a set of keys, as Linux's input devices. The window (window.c) is what moves them.
//
// Events travel through a named pipe per device: the window writes them, Android reads them. All that is left to
// do here is to answer what Android asks about a device when it finds it.
#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>
#include "input.h"
#include "world.h"

#define SET(bits, n) ((bits)[(n) / 8] |= (uint8_t)(1 << (n) % 8))

void input_path(int device, char out[1100]) { snprintf(out, 1100, "%s/input%d", opt.run, device); }

void input_create(void) {
    char path[1100];
    for (int i = 0; i < INPUT_DEVICES; i++) {
        input_path(i, path);
        unlink(path);
        if (mkfifo(path, 0600) < 0) die("can't make %s: %s", path, strerror(errno));
    }
}
long input_open(int device, int flags) {
    char path[1100];
    if (device >= INPUT_DEVICES) return -19;
    input_path(device, path);
    // For writing too, whatever Android wants, so that the pipe never ends when the window goes away
    return err(open(path, (flags & ~3) | O_RDWR));
}

static int device_of(int fd) {
    struct stat s;
    char path[1024];
    if (fstat(fd, &s) || !S_ISFIFO(s.st_mode) || fcntl(fd, F_GETPATH, path) < 0) return -1;
    char *name = strrchr(path, '/');
    return name && !strncmp(name, "/input", 6) && name[6] >= '0' && name[6] < '0' + INPUT_DEVICES && !name[7] ? name[6] - '0' : -1;
}

// What the device can send: the list of its events of this type, or of the types if it is 0
static void abilities(int device, int type, uint8_t bits[128]) {
    if (!type) {
        SET(bits, EV_SYN); SET(bits, EV_KEY);
        if (device == INPUT_TOUCH) SET(bits, EV_ABS);
    } else if (type == EV_KEY && device == INPUT_TOUCH) SET(bits, BTN_TOUCH);
    else if (type == EV_KEY) {
        // With a Q it would count as a keyboard to type on. Then Android hides its own, and apps see another
        // configuration than on a phone. The keys work all the same. Without KEY_SELECT, it isn't a TV's remote.
        for (int k = 1; k < 249; k++) if (k != KEY_Q && k != KEY_SELECT) SET(bits, k);
        SET(bits, KEY_APPSELECT);
    } else if (type == EV_ABS && device == INPUT_TOUCH) {
        static const int axes[] = {ABS_MT_SLOT, ABS_MT_POSITION_X, ABS_MT_POSITION_Y, ABS_MT_TRACKING_ID};
        for (int i = 0; i < 4; i++) SET(bits, axes[i]);
    }
}

long input_ioctl(int fd, uint32_t cmd, uint64_t arg) {
    int device = device_of(fd), nr = cmd & 0xff;
    if (device < 0) return -1000;
    uint32_t room = cmd >> 16 & 0x3fff;
    uint8_t out[128] = {0};
    uint32_t len = 0;
    if (cmd >> 30 == 1) return nr == 0x03 || nr == 0x90 || nr == 0xa0 ? 0 : -22;  // repeating, exclusive use, clock: as they are
    if (nr == 0x01) { uint32_t v = 0x10001; memcpy(out, &v, len = 4); }
    else if (nr == 0x02) { uint16_t id[4] = {6, 0x4443, (uint16_t)(device + 1), 1}; memcpy(out, id, len = 8); }  // built in, not USB
    else if (nr == 0x06) len = (uint32_t)strlcpy((char *)out, device == INPUT_TOUCH ? "droidcrate touchscreen" : "droidcrate keys", sizeof out) + 1;
    else if (nr == 0x07 || nr == 0x08) return -2;
    else if (nr == 0x09) { if (device == INPUT_TOUCH) SET(out, 1); len = 4; }  // you touch what you see
    else if (nr == 0x0a) {  // which fingers are down: we don't know, but nobody asks while there are any
        if (room > 4) memset((char *)arg + 4, *(uint32_t *)arg == ABS_MT_TRACKING_ID ? 0xff : 0, room - 4);
        return 0;
    }
    else if (nr >= 0x18 && nr <= 0x1b) len = 96;  // nothing is pressed
    else if (nr >= 0x20 && nr < 0x40) { abilities(device, nr - 0x20, out); len = nr == 0x20 + EV_KEY ? 96 : 8; }
    else if (nr >= 0x40 && nr < 0x80) {
        int32_t info[6] = {0};  // value, smallest, largest, noise, flatness, units per mm
        int axis = nr - 0x40;
        if (axis == ABS_MT_SLOT) info[2] = INPUT_FINGERS - 1;
        else if (axis == ABS_MT_TRACKING_ID) info[2] = 65535;
        else if (axis == ABS_MT_POSITION_X) info[2] = world->width - 1;
        else if (axis == ABS_MT_POSITION_Y) info[2] = world->height - 1;
        memcpy(out, info, len = 24);
    } else return -22;
    if (len > room) len = room;
    memcpy((void *)arg, out, len);
    return nr >= 0x40 || nr < 0x03 ? 0 : (long)len;
}
