// How the Mac's camera gets into Android: a file, /dev/droidcrate-camera, that all of these map.
//   - The engine makes it when Android starts (src/camera.c).
//   - droidcrate.app has the Mac's camera (mac-camera/). It waits until somebody asks for pictures, puts them in one
//     slot after the other, and stops the camera when nobody has asked for two seconds.
//   - The camera in Android (droidcrate_camera.cpp) asks while an app uses it, and takes the newest picture.
// Fields that change while others look are read and written with __atomic functions.
#pragma once
#include <stdint.h>

#define DC_FRAMES_MAGIC 0x31464344u /* "DCF1" */
#define DC_FRAMES_HEADER 16384      /* the slots start here, one after the other */
#define DC_FRAMES_SLOTS 3
#define DC_FRAMES_SLOT (1920 * 1080 * 4)
#define DC_FRAMES_SIZE (DC_FRAMES_HEADER + DC_FRAMES_SLOTS * DC_FRAMES_SLOT)

enum {
    DC_CAMERA_OFF,     /* nobody has the Mac's camera */
    DC_CAMERA_ASKING,  /* macOS is asking the user whether droidcrate may use it */
    DC_CAMERA_READY,
    DC_CAMERA_DENIED,  /* the user, or a rule on this Mac, said no */
    DC_CAMERA_MISSING, /* this Mac has none */
};

struct dc_frames {
    uint32_t magic;
    int32_t android;   /* the Mac's process that Android ends with */
    int32_t helper;    /* the process of droidcrate.app */
    uint32_t state;
    uint32_t asked;    /* changed with write(), which wakes droidcrate.app: the file is watched */
    uint32_t front;    /* 1: the front camera is asking. In the same write. */
    uint32_t latest;   /* counts the pictures; the newest is in slot latest % DC_FRAMES_SLOTS. 0: none yet */
    struct {
        uint32_t width, height; /* of the RGBA picture in this slot, turned the way the camera's sensor would see it */
    } slots[DC_FRAMES_SLOTS];
};
