// For the window (window.c, frame.c): Objective-C from C, and what the two files share.
// AppKit is only loaded there. Android's processes are the same program, and they'd have to carry it too.
#pragma once
#include <CoreGraphics/CoreGraphics.h>
#include <dlfcn.h>
#include <objc/message.h>
#include <objc/runtime.h>
#include <stdbool.h>

#define SEND(type, object, name, types, ...) ((type (*)types)objc_msgSend)((id)(object), sel_registerName(name) __VA_OPT__(,) __VA_ARGS__)
#define GET(object, name) SEND(id, object, name, (id, SEL))
#define DO(object, name) SEND(void, object, name, (id, SEL))
#define GIVE(object, name, value) SEND(void, object, name, (id, SEL, id), (id)(value))
#define FLAG(object, name, value) SEND(void, object, name, (id, SEL, BOOL), value)
#define SET(object, name, value) SEND(void, object, name, (id, SEL, double), value)
#define CHOOSE(object, name, value) SEND(void, object, name, (id, SEL, long), value)
#define PUT(object, name, rect) SEND(void, object, name, (id, SEL, CGRect), rect)
#define NUMBER(object, name) SEND(long, object, name, (id, SEL))
#define REAL(object, name) SEND(double, object, name, (id, SEL))
#define RECT(object, name) SEND(CGRect, object, name, (id, SEL))
#define CAN(object, name) SEND(BOOL, object, "respondsToSelector:", (id, SEL, SEL), sel_registerName(name))
static inline id class_(const char *name) { return (id)objc_getClass(name); }
static inline id text(const char *s) { return SEND(id, class_("NSString"), "stringWithUTF8String:", (id, SEL, const char *), s); }

// CoreGraphics isn't linked either
static inline double mid_x(CGRect r) { return r.origin.x + r.size.width / 2; }
static inline double mid_y(CGRect r) { return r.origin.y + r.size.height / 2; }
static inline CGRect inset(CGRect r, double by) { return (CGRect){{r.origin.x + by, r.origin.y + by}, {r.size.width - 2 * by, r.size.height - 2 * by}}; }
static inline bool in_rect(CGRect r, CGPoint p) { return p.x >= r.origin.x && p.x < r.origin.x + r.size.width && p.y >= r.origin.y && p.y < r.origin.y + r.size.height; }

struct method { const char *name; void *code; const char *types; };
id class_new(const char *name, const char *parent, const struct method *methods, int n);

// What the menu, the bar and the phone's buttons can do; also their tags
enum act { BACK = 1, HOME, RECENT, POWER, LOUDER, QUIETER, TURN, PASTE, SHOT, FIT, FRAME, CLOSE, HIDE };

// ---- frame.c: the phone around Android's screen, and the bar above it ----

struct phone {
    int width, height, dpi;      // Android's screen, not turned
    int turned;                  // 0-3: the phone is held turned by this many quarters
    double scale;                // points on the Mac for a pixel of Android's
    bool bare;                   // without its frame
    CGRect body, screen;         // where the phone and its screen are in the view
};
extern struct phone phone;

enum part { NOTHING, SCREEN, BODY, CORNER, BUTTON };
void frame_make(id view, id picture, const char *title);
CGSize frame_size(double scale);           // of the window, for that scale
void frame_layout(CGSize window);          // after a change to `phone`
enum part frame_part(CGPoint p, int *what);  // what: which corner (NSCursorFrameResizePosition), or which button (enum act)
void frame_button(int act, double out);    // how far a button of the phone stands out: 1 normally, 0 pressed
void frame_flash(void);
void frame_say(const char *s);             // in the bar's second line; NULL: the usual again
