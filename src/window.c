// droidcrate-engine window: Android's screen as a Mac window.
//
// The display driver (drivers/hwcomposer.c) gives every finished picture to a program that connects to its socket: one
// message that describes the buffer, one with the buffer itself (shared memory), and it goes on when three bytes
// come back. While nobody is connected Android doesn't put its picture together at all, so a closed or covered
// window costs nothing. Clicks and keys go the other way, through the input devices of input.c.
//
// What is around the picture is in frame.c.
#include <CoreGraphics/CoreGraphics.h>
#include <IOSurface/IOSurfaceRef.h>
#include <dispatch/dispatch.h>
#include <errno.h>
#include <fcntl.h>
#include <libproc.h>
#include <math.h>
#include <poll.h>
#include <spawn.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/un.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>
#include "input.h"
#include "mac.h"
#include "world.h"

static void *need(void *lib, const char *name) {
    void *p = dlsym(lib, name);
    if (!p) die("this macOS has no %s", name);
    return p;
}

static __typeof__(IOSurfaceCreate) *surface_create;
static __typeof__(IOSurfaceLock) *surface_lock;
static __typeof__(IOSurfaceUnlock) *surface_unlock;
static __typeof__(IOSurfaceGetBaseAddress) *surface_base;
static __typeof__(IOSurfaceGetBytesPerRow) *surface_row;
static __typeof__(IOSurfaceIsInUse) *surface_in_use;
static __typeof__(CGEventGetLocation) *event_location;

static id app, win, view, picture;       // the last: the layer that shows Android's screen
static char folder_[1024], name_[200];

// ---- asking Android ------------------------------------------------------------------------------------

extern char **environ;

// Start a command in Android that writes to `out`
static pid_t start(const char *command, int out) {
    posix_spawn_file_actions_t f;
    posix_spawn_file_actions_init(&f);
    posix_spawn_file_actions_adddup2(&f, out, 1);
    posix_spawn_file_actions_addopen(&f, 0, "/dev/null", O_RDONLY, 0);
    posix_spawn_file_actions_addopen(&f, 2, "/dev/null", O_WRONLY, 0);
    char *argv[] = {opt.engine, "--instance", folder_, "sh", "-c", (char *)command, NULL};
    pid_t pid;
    int e = posix_spawn(&pid, opt.engine, &f, NULL, argv, environ);
    posix_spawn_file_actions_destroy(&f);
    return e ? 0 : pid;
}
static bool done(pid_t pid) {
    int status = 1;
    return pid && waitpid(pid, &status, 0) == pid && !status;
}
// Run a command in Android; its output
static void ask(const char *command, char *out, size_t room) {
    int p[2];
    out[0] = 0;
    if (pipe(p)) return;
    fcntl(p[0], F_SETFD, FD_CLOEXEC);
    fcntl(p[1], F_SETFD, FD_CLOEXEC);
    pid_t pid = start(command, p[1]);
    close(p[1]);
    size_t n = 0;
    char rest[512];
    if (pid) for (ssize_t r; (r = read(p[0], n + 1 < room ? out + n : rest, n + 1 < room ? room - n - 1 : sizeof rest)) > 0;) if (n + 1 < room) n += (size_t)r;
    out[n] = 0;
    close(p[0]);
    done(pid);
}
static void ask_later(void *command) {
    int fd = open("/dev/null", O_WRONLY | O_CLOEXEC);
    done(start(command, fd));
    close(fd);
}
static dispatch_queue_t questions;       // one at a time, away from the window
static void tell(const char *command) { dispatch_async_f(questions, (void *)command, ask_later); }

// How is the phone held? The way it was turned last (the button, or adb). An app that only knows upright is then seen
// lying down, as on a real phone. But if an app wants to lie down, the phone turns for it.
static double turning;                   // until then Android may still answer with how it was before
static double seconds(void) { return (double)clock_gettime_nsec_np(CLOCK_UPTIME_RAW) / 1e9; }
static void turn_to(int quarters);
static void now_turned(void *quarters) { if (seconds() > turning) turn_to((int)(long)quarters); }
static void check_turned(void *unused) {
    char out[128];
    ask(world->api >= 33 ? "dumpsys display | grep -m1 -o 'mCurrentOrientation=.'; cmd window user-rotation"
        : "dumpsys display | grep -m1 -o 'mCurrentOrientation=.'; echo lock $(settings get system user_rotation)", out, sizeof out);
    char *drawn = strchr(out, '='), *held = strstr(out, "lock ");
    if (!drawn || drawn[1] < '0' || drawn[1] > '3') return;
    int now = drawn[1] - '0';
    if (!now && held && held[5] >= '0' && held[5] <= '3') now = held[5] - '0';
    dispatch_async_f(dispatch_get_main_queue(), (void *)(long)now, now_turned);
}

// ---- the picture -----------------------------------------------------------------------------------------

static IOSurfaceRef surfaces[3];
static _Atomic bool wanted = true;       // can somebody see the window?

static void surfaces_make(void) {
    void *lib = dlopen("/System/Library/Frameworks/IOSurface.framework/IOSurface", RTLD_NOW);
    surface_create = need(lib, "IOSurfaceCreate");
    surface_lock = need(lib, "IOSurfaceLock");
    surface_unlock = need(lib, "IOSurfaceUnlock");
    surface_base = need(lib, "IOSurfaceGetBaseAddress");
    surface_row = need(lib, "IOSurfaceGetBytesPerRow");
    surface_in_use = need(lib, "IOSurfaceIsInUse");
    __typeof__(IOSurfaceSetValue) *set = need(lib, "IOSurfaceSetValue");
    void *graphics = dlopen("/System/Library/Frameworks/CoreGraphics.framework/CoreGraphics", RTLD_NOW);
    __typeof__(CGColorSpaceCreateWithName) *space = need(graphics, "CGColorSpaceCreateWithName");
    __typeof__(CGColorSpaceCopyPropertyList) *describe = need(graphics, "CGColorSpaceCopyPropertyList");
    event_location = need(graphics, "CGEventGetLocation");
    CFTypeRef colors = describe(space(*(CFStringRef *)need(graphics, "kCGColorSpaceSRGB")));
    id d = GET(class_("NSMutableDictionary"), "dictionary");
    const struct { const char *key; long value; } facts[] = {{"kIOSurfaceWidth", phone.width}, {"kIOSurfaceHeight", phone.height}, {"kIOSurfaceBytesPerElement", 4}, {"kIOSurfacePixelFormat", 'BGRA'}};
    for (int i = 0; i < 4; i++)
        SEND(void, d, "setObject:forKey:", (id, SEL, id, id), SEND(id, class_("NSNumber"), "numberWithLong:", (id, SEL, long), facts[i].value), *(id *)need(lib, facts[i].key));
    for (int i = 0; i < 3; i++) {
        surfaces[i] = surface_create((CFDictionaryRef)d);
        if (!surfaces[i]) die("no memory for the picture");
        set(surfaces[i], *(CFStringRef *)need(lib, "kIOSurfaceColorSpace"), colors);
    }
}
static void show(void *surface) {
    id t = class_("CATransaction");
    DO(t, "begin");
    FLAG(t, "setDisableActions:", YES);
    GIVE(picture, "setContents:", surface);
    DO(t, "commit");
}
// Red and blue change places on the way
static void copy(const uint32_t *from, IOSurfaceRef to) {
    surface_lock(to, 0, NULL);
    char *out = surface_base(to);
    size_t row = surface_row(to);
    const int width = phone.width, height = phone.height;
    for (int y = 0; y < height; y++, out += row, from += width)
        for (int x = 0; x < width; x++) ((uint32_t *)out)[x] = (from[x] & 0xff00ff00) | (from[x] & 0xff) << 16 | (from[x] >> 16 & 0xff);
    surface_unlock(to, 0, NULL);
}

static bool all_of(int s, void *to, size_t n) {
    for (size_t got = 0; got < n;) {
        ssize_t r = read(s, (char *)to + got, n - got);
        if (r <= 0) return false;
        got += (size_t)r;
    }
    return true;
}
static int file_from(int s) {
    char byte, control[CMSG_SPACE(4 * 16)];
    struct iovec v = {&byte, 1};
    struct msghdr m = {.msg_iov = &v, .msg_iovlen = 1, .msg_control = control, .msg_controllen = sizeof control};
    if (recvmsg(s, &m, 0) <= 0) return -1;
    int first = -1;
    for (struct cmsghdr *h = CMSG_FIRSTHDR(&m); h; h = CMSG_NXTHDR(&m, h)) {
        if (h->cmsg_type != SCM_RIGHTS) continue;
        for (int i = 0; i < (int)((h->cmsg_len - CMSG_LEN(0)) / 4); i++) {
            int fd;
            memcpy(&fd, CMSG_DATA(h) + 4 * i, 4);
            if (first < 0) first = fd; else close(fd);
        }
    }
    return first;
}

static int driver_connect(void) {
    struct sockaddr_un a = {.sun_family = AF_UNIX, .sun_path = "dev/droidcrate/screen"};  // from this folder, because names can only have 104 letters
    int s = socket(AF_UNIX, SOCK_STREAM, 0);
    if (!connect(s, (void *)&a, sizeof a)) return s;
    close(s);
    return -1;
}

// Android restarts within the process that started it, so the window can wait for it. If it ends, the window does, too.
static int keeper;                       // that process
static bool here(void) { return world->init && !kill(world->init, 0); }
static bool comes_back(void) {
    char name[64];
    return world->ending == 1 && keeper && proc_name(keeper, name, sizeof name) > 0;
}
static void is_away(void *unused) { show(NULL); frame_say("Restarting\xe2\x80\xa6"); }
static void is_back(void *unused);
static void meet(void) {                 // the Android that runs now; what all its processes share is in a new file each time
    world_open(opt.run, NULL);
    struct proc *init = proc_find(world->init);
    keeper = init ? init->parent : 0;
    proc_gone(getpid());                 // Android has no business with this process
}

static void *pictures(void *unused) {
    struct { ino_t ino; dev_t dev; void *at; size_t size; } known[8] = {0};  // Android uses the same few buffers again and again
    int s = -1, next = 0, old = 0;
    double asked = 0;
    bool news = false, away = false;
    for (;;) {
        if (!wanted || s < 0) {
            if (s >= 0) close(s);
            s = -1;
            if (wanted) s = driver_connect();
            if (s < 0) {
                if (!here()) {
                    if (!comes_back()) exit(0);
                    if (!away) dispatch_async_f(dispatch_get_main_queue(), NULL, is_away);
                    away = true;
                }
                usleep(100000);
                continue;
            }
            if (!here()) {
                meet();
                dispatch_async_f(dispatch_get_main_queue(), NULL, is_back);
                away = false;
            }
            tell("service call SurfaceFlinger 1004");  // draw everything again: otherwise it waits for something to change
            news = true;
        }
        struct pollfd p = {.fd = s, .events = POLLIN};
        int r = poll(&p, 1, 150);
        // Has Android turned its picture? Look once a second while things move, and when they come to rest.
        if (news && (!r || seconds() - asked > 1)) {
            dispatch_async_f(questions, NULL, check_turned);
            asked = seconds();
            news = r > 0;
        }
        if (!r) continue;
        uint32_t about[16];
        int fd = -1;
        struct stat st;
        if (r < 0 || !all_of(s, about, sizeof about) || (fd = file_from(s)) < 0 || fstat(fd, &st)) {
            if (fd >= 0) close(fd);
            close(s);
            s = -1;
            usleep(50000);
            continue;
        }
        int k = 0;
        while (k < 8 && !(known[k].at && known[k].ino == st.st_ino && known[k].dev == st.st_dev)) k++;
        if (k == 8) {
            k = old++ & 7;
            if (known[k].at) munmap(known[k].at, known[k].size);
            known[k].size = (size_t)st.st_size;
            known[k].ino = st.st_ino;
            known[k].dev = st.st_dev;
            known[k].at = mmap(NULL, known[k].size, PROT_READ, MAP_SHARED, fd, 0);
            if (known[k].at == MAP_FAILED) known[k].at = NULL;
        }
        close(fd);
        IOSurfaceRef to = NULL;
        for (int i = 0; i < 3 && !to; i++) { next = (next + 1) % 3; if (!surface_in_use(surfaces[next])) to = surfaces[next]; }
        if (!to) to = surfaces[next = (next + 1) % 3];
        bool fits = known[k].at && known[k].size >= (size_t)phone.width * (size_t)phone.height * 4;
        if (fits) copy(known[k].at, to);
        write(s, "ACK", 3);
        if (fits) dispatch_async_f(dispatch_get_main_queue(), to, show);
        news = true;
    }
}

// ---- fingers and keys ----------------------------------------------------------------------------------------

static int devices[INPUT_DEVICES] = {-1, -1};
static void is_back(void *unused) {
    for (int i = 0; i < INPUT_DEVICES; i++) { if (devices[i] >= 0) close(devices[i]); devices[i] = -1; }
    frame_say(NULL);
}
static void events(int device, const int (*list)[3], int n) {
    struct input_event e[16];
    uint64_t now = clock_gettime_nsec_np(CLOCK_UPTIME_RAW);  // what Android calls CLOCK_MONOTONIC
    for (int i = 0; i <= n; i++)
        e[i] = (struct input_event){(int64_t)(now / 1000000000), (int64_t)(now % 1000000000 / 1000), i < n ? (uint16_t)list[i][0] : EV_SYN, i < n ? (uint16_t)list[i][1] : 0, i < n ? list[i][2] : 0};
    char path[1100];
    input_path(device, path);
    if (devices[device] < 0) devices[device] = open(path, O_WRONLY | O_NONBLOCK | O_CLOEXEC);
    for (int tries = 0; tries < 200; tries++) {
        if (write(devices[device], e, (size_t)(n + 1) * sizeof *e) > 0 || errno != EAGAIN) break;
        usleep(1000);  // a long text; Android will catch up
    }
}
static int fingers, tracking;
static bool down[INPUT_FINGERS];
static int limit(double v, int max) { return v < 0 ? 0 : v > max - 1 ? max - 1 : (int)v; }
// `at`: 0 to 1 across the screen. Android expects the unturned screen.
static void finger(int f, CGPoint at, bool touches) {
    if (!touches && !down[f]) return;
    double x = at.x, y = at.y;
    if (phone.turned == 1) { x = 1 - at.y; y = at.x; }
    if (phone.turned == 2) { x = 1 - at.x; y = 1 - at.y; }
    if (phone.turned == 3) { x = at.y; y = 1 - at.x; }
    int e[6][3], n = 0;
#define ADD(t, c, v) (e[n][0] = t, e[n][1] = c, e[n][2] = v, n++)
    ADD(EV_ABS, ABS_MT_SLOT, f);
    if (touches != down[f]) ADD(EV_ABS, ABS_MT_TRACKING_ID, touches ? tracking = (tracking + 1) & 0xffff : -1);
    if (touches) { ADD(EV_ABS, ABS_MT_POSITION_X, limit(x * phone.width, phone.width)); ADD(EV_ABS, ABS_MT_POSITION_Y, limit(y * phone.height, phone.height)); }
    if (touches != down[f] && fingers == !touches) ADD(EV_KEY, BTN_TOUCH, touches);
    if (touches != down[f]) fingers += touches ? 1 : -1;
    down[f] = touches;
    events(INPUT_TOUCH, e, n);
}
static void press(int code, bool on) { events(INPUT_KEYS, (int[][3]){{EV_KEY, code, on}}, 1); }
static void key(int code, bool shift) {
    if (shift) press(KEY_LEFTSHIFT, true);
    press(code, true);
    press(code, false);
    if (shift) press(KEY_LEFTSHIFT, false);
}
// Android assumes an American keyboard: find the key that has this letter there, whatever keyboard it came from
static void type_text(const char *s) {
    static const char plain[] = "\0\0331234567890-=\b\tqwertyuiop[]\n\0asdfghjkl;'`\0\\zxcvbnm,./\0\0\0 ";
    static const char shifted[] = "\0\0!@#$%^&*()_+\0\0QWERTYUIOP{}\0\0ASDFGHJKL:\"~\0|ZXCVBNM<>?";
    for (; *s; s++) {
        char c = *s == '\r' ? '\n' : *s;
        const char *at = memchr(plain + 1, c, sizeof plain - 2);
        if (at) key((int)(at - plain), false);
        else if ((at = memchr(shifted + 1, c, sizeof shifted - 2))) key((int)(at - shifted), true);
    }
}

// ---- the mouse ---------------------------------------------------------------------------------------------------

static const int codes[] = {[BACK] = KEY_BACK, [HOME] = KEY_HOMEPAGE, [RECENT] = KEY_APPSELECT, [POWER] = KEY_POWER, [LOUDER] = KEY_VOLUMEUP, [QUIETER] = KEY_VOLUMEDOWN};
static double wished;                    // the scale that somebody chose; a turned phone may need a smaller one
static struct { enum part part; int what; CGPoint from, at, fixed; double scale; } hold;  // what the mouse has taken

static CGPoint place_on_screen(CGPoint at);
static double largest(double wide, double high);
static void resize(double scale, CGPoint at, CGPoint where, bool inside);

static CGPoint place_of(id event) {
    CGPoint p = SEND(CGPoint, event, "locationInWindow", (id, SEL));
    CGRect r = phone.screen;
    return (CGPoint){(p.x - r.origin.x) / r.size.width, 1 - (p.y - r.origin.y) / r.size.height};
}
static bool off(CGPoint p) { return p.x < 0 || p.x > 1 || p.y < 0 || p.y > 1; }
// On the Mac's screen. The place in the window is no help while the window changes its size.
static CGPoint pointer(id event) {
    CGPoint p = event_location((CGEventRef)GET(event, "CGEvent"));
    id first = SEND(id, GET(class_("NSScreen"), "screens"), "objectAtIndex:", (id, SEL, long), 0);
    return (CGPoint){p.x, RECT(first, "frame").size.height - p.y};  // events count from the top, windows from the bottom
}
static void on_down(id self, SEL s, id e) {
    hold.part = frame_part(SEND(CGPoint, e, "locationInWindow", (id, SEL)), &hold.what);
    if (hold.part == SCREEN) finger(0, place_of(e), true);
    if (hold.part == BUTTON) { frame_button(hold.what, 0); press(codes[hold.what], true); }
    if (hold.part == BODY) GIVE(win, "performWindowDragWithEvent:", e);
    if (hold.part == CORNER) {           // the opposite one stays where it is
        hold.at = (CGPoint){hold.what & 2 ? 1 : 0, hold.what & 1 ? 0 : 1};
        hold.fixed = place_on_screen(hold.at);
        hold.from = pointer(e);
        hold.scale = phone.scale;
    }
}
static void on_drag(id self, SEL s, id e) {
    if (down[0]) finger(0, place_of(e), true);
    if (hold.part != CORNER) return;
    CGPoint now = pointer(e);
    double x = hold.from.x - hold.fixed.x, y = hold.from.y - hold.fixed.y;
    double scale = hold.scale * ((now.x - hold.fixed.x) * x + (now.y - hold.fixed.y) * y) / (x * x + y * y), most = largest(1, 1);
    double least = 320. / (phone.width > phone.height ? phone.width : phone.height);
    wished = scale < least ? least : scale > most ? most : scale;
    resize(wished, hold.at, hold.fixed, false);
}
static void on_up(id self, SEL s, id e) {
    finger(0, place_of(e), false);
    if (hold.part == BUTTON) { press(codes[hold.what], false); frame_button(hold.what, 1); }
    hold.part = NOTHING;
}
static void on_right(id self, SEL s, id e) { if (!off(place_of(e))) key(KEY_BACK, false); }
// Show what can be taken: the buttons come out a little, the corners have the pointer for resizing
static void on_move(id self, SEL s, id e) {
    static int over;
    int what = 0;
    enum part part = frame_part(SEND(CGPoint, e, "locationInWindow", (id, SEL)), &what);
    int button = part == BUTTON ? what : 0;
    if (button != over) {
        if (over) frame_button(over, 1);
        if (button) frame_button(button, 1.6);
        over = button;
    }
    id cursors = class_("NSCursor");
    bool can = part == CORNER && CAN(cursors, "frameResizeCursorFromPosition:inDirections:");
    DO(can ? SEND(id, cursors, "frameResizeCursorFromPosition:inDirections:", (id, SEL, long, long), what, 3) : GET(cursors, "arrowCursor"), "set");
}
// Scrolling is a finger that drags. Android lets it glide on by itself, so what macOS sends for that is left out.
static CGPoint drag;
static int wheel_turn;
static void wheel_rest(void *turn) { if ((int)(long)turn == wheel_turn) finger(1, drag, false); }
static void on_scroll(id self, SEL s, id e) {
    long phase = NUMBER(e, "phase");
    if (NUMBER(e, "momentumPhase")) return;
    double dx = REAL(e, "scrollingDeltaX"), dy = REAL(e, "scrollingDeltaY");
    if (!SEND(BOOL, e, "hasPreciseScrollingDeltas", (id, SEL))) { dx *= 20; dy *= 20; }  // the steps of a mouse wheel
    if (phase & (8 | 16)) { finger(1, drag, false); return; }  // ended, cancelled
    if (!down[1]) {
        if (!dx && !dy) return;
        drag = place_of(e);
        if (off(drag)) return;
        finger(1, drag, true);
    }
    drag.x += dx / phone.screen.size.width;
    drag.y += dy / phone.screen.size.height;
    if (off(drag)) { finger(1, drag, false); return; }  // over the edge: the next one starts anew
    finger(1, drag, true);
    if (!phase) dispatch_after_f(dispatch_time(DISPATCH_TIME_NOW, 120000000), dispatch_get_main_queue(), (void *)(long)++wheel_turn, wheel_rest);
}
// Two fingers around the pointer
static void on_pinch(id self, SEL s, id e) {
    static CGPoint middle;
    static double apart;
    long phase = NUMBER(e, "phase");
    if (phase & 1) { middle = place_of(e); apart = 0.15; }
    apart *= 1 + REAL(e, "magnification");
    if (apart < 0.02) apart = 0.02;
    if (apart > 0.45) apart = 0.45;
    bool on = !(phase & (8 | 16));
    finger(2, (CGPoint){middle.x, middle.y - apart}, on);
    finger(3, (CGPoint){middle.x, middle.y + apart}, on);
}
static void on_key(id self, SEL s, id e) {
    static const struct { int mac, code; } special[] = {{36, 28}, {76, 28}, {48, 15}, {51, 14}, {53, KEY_BACK}, {117, 111}, {123, 105}, {124, 106}, {125, 108}, {126, 103}, {115, 102}, {119, 107}, {116, 104}, {121, 109}};
    int code = SEND(unsigned short, e, "keyCode", (id, SEL));
    bool shift = NUMBER(e, "modifierFlags") & 1 << 17;
    for (size_t i = 0; i < sizeof special / sizeof *special; i++) if (special[i].mac == code) { key(special[i].code, shift && code != 53); return; }
    const char *t = SEND(const char *, GET(e, "characters"), "UTF8String", (id, SEL));
    if (t) type_text(t);
}
static BOOL yes(id self, SEL s) { return YES; }
static BOOL yes_to(id self, SEL s, id e) { return YES; }

// ---- the window ---------------------------------------------------------------------------------------------------

static CGRect room(void) { return RECT(GET(win, "screen") ?: GET(class_("NSScreen"), "mainScreen"), "visibleFrame"); }
// The scale with which the window takes these parts of the Mac's screen at most
static double largest(double wide, double high) {
    CGRect r = room();
    CGSize one = frame_size(1), none = frame_size(0);
    return fmin(wide * r.size.width / one.width, (high * r.size.height - none.height) / (one.height - none.height));
}
// Where a point of the phone is on the Mac's screen. The points go from 0 to 1, and from the bottom left.
static CGPoint place_on_screen(CGPoint at) {
    CGRect f = RECT(win, "frame"), b = phone.body;
    return (CGPoint){f.origin.x + b.origin.x + at.x * b.size.width, f.origin.y + b.origin.y + at.y * b.size.height};
}
static void cast_shadow(void *unused) { DO(win, "invalidateShadow"); }
// Give the window another size, and have that point of the phone at `where`
static void resize(double scale, CGPoint at, CGPoint where, bool inside) {
    phone.scale = scale;
    CGSize size = frame_size(scale);
    frame_layout(size);
    CGRect b = phone.body, r = room(), f = {{round(where.x - b.origin.x - at.x * b.size.width), round(where.y - b.origin.y - at.y * b.size.height)}, size};
    if (inside) {
        f.origin.x = fmax(fmin(f.origin.x, r.origin.x + r.size.width - size.width), r.origin.x);
        f.origin.y = fmax(fmin(f.origin.y, r.origin.y + r.size.height - size.height), r.origin.y);
    }
    SEND(void, win, "setFrame:display:", (id, SEL, CGRect, BOOL), f, YES);
    dispatch_async_f(dispatch_get_main_queue(), NULL, cast_shadow);  // macOS makes it from what the window shows
}
static const CGPoint top = {0.5, 1}, middle_ = {0.5, 0.5};
static void turn_to(int quarters) {
    if (phone.turned == quarters) return;
    CGPoint p = place_on_screen(top);
    phone.turned = quarters;
    resize(fmin(wished, largest(1, 1)), top, p, true);
}
static void ask_turned(void *unused) { dispatch_async_f(questions, NULL, check_turned); }

// Size and place are kept in the instance's folder
static int moves;
static void keep(void *move) {
    if ((int)(long)move != moves) return;
    char path[1100];
    snprintf(path, sizeof path, "%s/window", folder_);
    FILE *f = fopen(path, "w");
    if (!f) return;
    CGPoint p = place_on_screen(top);
    fprintf(f, "%.0f %.0f %.5f %d\n", p.x, p.y, wished, phone.bare);
    fclose(f);
}
static void on_moved(id self, SEL s, id n) { dispatch_after_f(dispatch_time(DISPATCH_TIME_NOW, 500000000), dispatch_get_main_queue(), (void *)(long)++moves, keep); }
static void place_first(void) {
    CGRect r = room();
    char path[1100];
    snprintf(path, sizeof path, "%s/window", folder_);
    FILE *f = fopen(path, "r");
    CGPoint p;
    int bare = 0;
    bool known = false;
    if (f && fscanf(f, "%lf %lf %lf %d", &p.x, &p.y, &wished, &bare) == 4 && wished > 0.05 && wished < 5) {
        id screens = GET(class_("NSScreen"), "screens");  // that screen may be gone
        for (long i = 0; i < NUMBER(screens, "count"); i++) known |= in_rect(RECT(SEND(id, screens, "objectAtIndex:", (id, SEL, long), i), "frame"), p);
    }
    if (f) fclose(f);
    phone.bare = known && bare;
    if (!known) {
        wished = largest(0.7, 0.92);
        p = (CGPoint){mid_x(r), mid_y(r) + frame_size(wished).height / 2 - frame_size(0).height};
    }
    resize(fmin(wished, largest(1, 1)), top, p, !known);
}
static void on_seen(id self, SEL s, id n) { wanted = NUMBER(win, "occlusionState") & 2; }

// ---- screenshots ----

static int saying;
static void said(void *n) { if ((int)(long)n == saying) frame_say(NULL); }
static void say(void *s) {
    frame_say(s);
    dispatch_after_f(dispatch_time(DISPATCH_TIME_NOW, 3000000000), dispatch_get_main_queue(), (void *)(long)++saying, said);
}
static void take_screenshot(void *unused) {
    char path[1400], when[40];
    time_t now = time(NULL);
    strftime(when, sizeof when, "%Y-%m-%d at %H.%M.%S", localtime(&now));
    snprintf(path, sizeof path, "%s/Desktop/Screenshot - %s - %s.png", getenv("HOME") ?: "", name_, when);
    int fd = open(path, O_WRONLY | O_CREAT | O_EXCL | O_CLOEXEC, 0644);
    bool ok = fd >= 0 && done(start("screencap -p", fd)) && lseek(fd, 0, SEEK_END) > 0;
    bool refused = fd >= 0 && !ok;  // before Android 15, for screens that forbid it
    if (fd >= 0) close(fd);
    if (fd >= 0 && !ok) unlink(path);
    dispatch_async_f(dispatch_get_main_queue(), ok ? "Saved to the Desktop" : refused ? "The app forbids it" : "Can't save to the Desktop", say);
}

// ---- the menu ----

static id framed;                        // its menu item
static void on_act(id self, SEL s, id item) {
    long what = NUMBER(item, "tag");
    if (what <= QUIETER) key(codes[what], false);
    if (what == TURN) {
        static const char *const turn[2][2] = {  // older versions have no command for it
            {"settings put system accelerometer_rotation 0; settings put system user_rotation 1", "settings put system accelerometer_rotation 0; settings put system user_rotation 0"},
            {"cmd window user-rotation lock 1", "cmd window user-rotation lock 0"}};
        tell(turn[world->api >= 33][phone.turned ? 1 : 0]);
        turn_to(phone.turned ? 0 : 1);
        turning = seconds() + 1;
        dispatch_after_f(dispatch_time(DISPATCH_TIME_NOW, 1100000000), dispatch_get_main_queue(), NULL, ask_turned);
    }
    if (what == PASTE) {
        id t = SEND(id, GET(class_("NSPasteboard"), "generalPasteboard"), "stringForType:", (id, SEL, id), text("public.utf8-plain-text"));
        const char *c = t ? SEND(const char *, t, "UTF8String", (id, SEL)) : NULL;
        if (c) type_text(c);
    }
    if (what == SHOT) { frame_flash(); dispatch_async_f(questions, NULL, take_screenshot); }
    if (what == FIT) resize(wished = largest(1, 1), top, place_on_screen(top), true);
    if (what == FRAME) {
        CGPoint p = place_on_screen(middle_);
        phone.bare = !phone.bare;
        CHOOSE(framed, "setState:", !phone.bare);
        resize(fmin(wished, largest(1, 1)), middle_, p, true);
        on_moved(NULL, NULL, NULL);
    }
    if (what == HIDE) GIVE(win, "miniaturize:", NULL);
    if (what == CLOSE) GIVE(app, "terminate:", NULL);
}
static id menu_new(id bar, const char *title) {
    id item = GET(class_("NSMenuItem"), "new"), m = SEND(id, GET(class_("NSMenu"), "alloc"), "initWithTitle:", (id, SEL, id), text(title));
    GIVE(item, "setSubmenu:", m);
    GIVE(bar, "addItem:", item);
    return m;
}
static id menu_add(id menu, const char *title, const char *letter, int tag) {
    id i = SEND(id, menu, "addItemWithTitle:action:keyEquivalent:", (id, SEL, id, SEL, id), text(title), sel_registerName("act:"), text(letter));
    CHOOSE(i, "setTag:", tag);
    GIVE(i, "setTarget:", view);
    return i;
}

int window(const char *dir, const char *title) {
    instance_use(dir);
    if (!instance_running()) die("%s isn't running; start it with: droidcrate-engine boot --instance %s", dir, dir);
    strlcpy(folder_, dir, sizeof folder_);
    if (!realpath(dir, folder_)) die("no instance at %s", dir);
    if (!title) title = strrchr(folder_, '/') + 1;
    strlcpy(name_, title, sizeof name_);
    for (char *c = name_; (c = strpbrk(c, ":/"));) *c = ' ';  // for file names
    meet();
    phone.width = world->width;
    phone.height = world->height;
    phone.dpi = world->dpi;
    char path[1100];
    strlcpy(path, opt.run, sizeof path);
    if (chdir(path)) die("no display driver at %s", path);
    signal(SIGPIPE, SIG_IGN);
    questions = dispatch_queue_create("questions", NULL);

    if (!dlopen("/System/Library/Frameworks/AppKit.framework/AppKit", RTLD_NOW)) die("%s", dlerror());
    GET(class_("NSAutoreleasePool"), "new");
    app = GET(class_("NSApplication"), "sharedApplication");
    SEND(BOOL, app, "setActivationPolicy:", (id, SEL, long), 0);

    const struct method methods[] = {
        {"mouseDown:", on_down, "v@:@"}, {"mouseDragged:", on_drag, "v@:@"}, {"mouseUp:", on_up, "v@:@"}, {"rightMouseDown:", on_right, "v@:@"}, {"scrollWheel:", on_scroll, "v@:@"},
        {"mouseMoved:", on_move, "v@:@"}, {"mouseExited:", on_move, "v@:@"}, {"magnifyWithEvent:", on_pinch, "v@:@"}, {"keyDown:", on_key, "v@:@"}, {"acceptsFirstResponder", yes, "B@:"},
        {"acceptsFirstMouse:", yes_to, "B@:@"}, {"windowDidMove:", on_moved, "v@:@"}, {"windowDidResize:", on_moved, "v@:@"}, {"windowDidChangeOcclusionState:", on_seen, "v@:@"},
        {"act:", on_act, "v@:@"}, {"applicationShouldTerminateAfterLastWindowClosed:", yes_to, "B@:@"},
    };
    id views = class_new("DroidcrateScreen", "NSView", methods, sizeof methods / sizeof *methods);
    // A window without a title gets no keys unless it says that it wants them
    id windows = class_new("DroidcrateWindow", "NSWindow", (struct method[]){{"canBecomeKeyWindow", yes, "B@:"}, {"canBecomeMainWindow", yes, "B@:"}}, 2);
    CGRect frame = {{0, 0}, {400, 800}};
    win = SEND(id, GET(windows, "alloc"), "initWithContentRect:styleMask:backing:defer:", (id, SEL, CGRect, unsigned long, unsigned long, BOOL), frame, 2 | 4, 2, NO);  // can be closed and minimized
    view = SEND(id, GET(views, "alloc"), "initWithFrame:", (id, SEL, CGRect), frame);
    FLAG(view, "setWantsLayer:", YES);
    picture = GET(class_("CALayer"), "layer");
    frame_make(view, picture, title);
    GIVE(view, "addTrackingArea:", SEND(id, GET(class_("NSTrackingArea"), "alloc"), "initWithRect:options:owner:userInfo:", (id, SEL, CGRect, long, id, id), frame, 1 | 2 | 0x40 | 0x200, view, NULL));  // all of it, while the app is active
    FLAG(win, "setOpaque:", NO);
    GIVE(win, "setBackgroundColor:", GET(class_("NSColor"), "clearColor"));
    FLAG(win, "setHasShadow:", YES);
    CHOOSE(win, "setCollectionBehavior:", 1 << 9 | 1 << 12);  // no full screen, and no half of it either
    GIVE(win, "setContentView:", view);
    GIVE(win, "setTitle:", text(title));
    GIVE(win, "setDelegate:", view);
    GIVE(app, "setDelegate:", view);
    GIVE(win, "makeFirstResponder:", view);
    surfaces_make();
    place_first();

    id bar = GET(class_("NSMenu"), "new"), menu = menu_new(bar, "Droidcrate");
    menu_add(menu, "Close", "q", CLOSE);
    menu_add(menu, "Minimize", "m", HIDE);
    const struct { const char *title, *letter; int tag; } items[] = {{"Back", "b", BACK}, {"Home", "h", HOME}, {"Recent Apps", "s", RECENT}, {"Power", "p", POWER},
        {"Volume Up", "\uf700", LOUDER}, {"Volume Down", "\uf701", QUIETER}, {"Rotate", "r", TURN}, {"Paste", "v", PASTE}, {"Save Screenshot", "S", SHOT}};
    menu = menu_new(bar, "Android");
    for (size_t i = 0; i < sizeof items / sizeof *items; i++) menu_add(menu, items[i].title, items[i].letter, items[i].tag);
    menu = menu_new(bar, "Window");
    menu_add(menu, "Fit Screen", "4", FIT);
    framed = menu_add(menu, "Show Frame", "", FRAME);
    CHOOSE(framed, "setState:", !phone.bare);
    GIVE(app, "setMainMenu:", bar);

    GIVE(win, "makeKeyAndOrderFront:", NULL);
    FLAG(app, "activateIgnoringOtherApps:", YES);
    pthread_t t;
    pthread_create(&t, NULL, pictures, NULL);
    DO(app, "run");
    return 0;
}
