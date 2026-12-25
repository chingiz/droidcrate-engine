// droidcrate-engine window: Android's screen as a Mac window.
//
// The display driver gives every finished picture to a program that connects to /ipc/hwcomposer.sock: one
// message that describes the buffer, one with the buffer itself (shared memory), and it goes on when three bytes
// come back. While nobody is connected Android doesn't put its picture together at all, so a closed or covered
// window costs nothing. Clicks and keys go the other way, through the input devices of input.c.
//
// AppKit is only loaded here. Android's processes are the same program, and they'd have to carry it too.
#include <CoreGraphics/CoreGraphics.h>
#include <IOSurface/IOSurfaceRef.h>
#include <dispatch/dispatch.h>
#include <dlfcn.h>
#include <errno.h>
#include <fcntl.h>
#include <objc/message.h>
#include <objc/runtime.h>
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
#include "world.h"

// ---- Objective-C from C -------------------------------------------------------------------------------

#define SEND(type, object, name, types, ...) ((type (*)types)objc_msgSend)((id)(object), sel_registerName(name) __VA_OPT__(,) __VA_ARGS__)
#define GET(object, name) SEND(id, object, name, (id, SEL))
#define DO(object, name) SEND(void, object, name, (id, SEL))
#define GIVE(object, name, value) SEND(void, object, name, (id, SEL, id), (id)(value))
#define FLAG(object, name, value) SEND(void, object, name, (id, SEL, BOOL), value)
#define NUMBER(object, name) SEND(long, object, name, (id, SEL))
#define REAL(object, name) SEND(double, object, name, (id, SEL))
static id class_(const char *name) { return (id)objc_getClass(name); }
static id text(const char *s) { return SEND(id, class_("NSString"), "stringWithUTF8String:", (id, SEL, const char *), s); }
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

static id app, win, view, picture;       // the last: the layer that shows Android's screen
static int width, height;                // of that screen, as the driver sends it
static int turned;                       // 0-3: Android draws for a phone that is turned by this many quarters
static char folder_[1024];

// ---- asking Android ------------------------------------------------------------------------------------

extern char **environ;

// Run a command in Android; its output, or nothing
static void ask(const char *command, char *out, size_t room) {
    int p[2];
    if (out) out[0] = 0;
    if (pipe(p)) return;
    fcntl(p[0], F_SETFD, FD_CLOEXEC);
    posix_spawn_file_actions_t f;
    posix_spawn_file_actions_init(&f);
    posix_spawn_file_actions_adddup2(&f, p[1], 1);
    posix_spawn_file_actions_addopen(&f, 0, "/dev/null", O_RDONLY, 0);
    posix_spawn_file_actions_addopen(&f, 2, "/dev/null", O_WRONLY, 0);
    posix_spawn_file_actions_addclose(&f, p[1]);
    char *argv[] = {opt.engine, "--instance", folder_, "sh", "-c", (char *)command, NULL};
    pid_t pid;
    int e = posix_spawn(&pid, opt.engine, &f, NULL, argv, environ);
    posix_spawn_file_actions_destroy(&f);
    close(p[1]);
    size_t n = 0;
    char rest[512];
    if (!e) for (ssize_t r; (r = read(p[0], out && n + 1 < room ? out + n : rest, out && n + 1 < room ? room - n - 1 : sizeof rest)) > 0;) if (out && n + 1 < room) n += (size_t)r;
    if (out) out[n] = 0;
    close(p[0]);
    if (!e) waitpid(pid, NULL, 0);
}
static void ask_later(void *command) { ask(command, NULL, 0); }
static dispatch_queue_t questions;       // one at a time, away from the window
static void tell(const char *command) { dispatch_async_f(questions, (void *)command, ask_later); }

static void layout(void);
static void now_turned(void *quarters) {
    if (turned == (int)(long)quarters) return;
    turned = (int)(long)quarters;
    layout();
}
static void check_turned(void *unused) {
    char out[64];
    ask("dumpsys display | grep -m1 -o 'mCurrentOrientation=.'", out, sizeof out);
    char *at = strchr(out, '=');
    if (at && at[1] >= '0' && at[1] <= '3') dispatch_async_f(dispatch_get_main_queue(), (void *)(long)(at[1] - '0'), now_turned);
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
    CFTypeRef colors = describe(space(*(CFStringRef *)need(graphics, "kCGColorSpaceSRGB")));
    id d = GET(class_("NSMutableDictionary"), "dictionary");
    const struct { const char *key; long value; } facts[] = {{"kIOSurfaceWidth", width}, {"kIOSurfaceHeight", height}, {"kIOSurfaceBytesPerElement", 4}, {"kIOSurfacePixelFormat", 'BGRA'}};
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
    struct sockaddr_un a = {.sun_family = AF_UNIX, .sun_path = "hwcomposer.sock"};  // we are in its folder: names can only have 104 letters
    int s = socket(AF_UNIX, SOCK_STREAM, 0);
    if (!connect(s, (void *)&a, sizeof a)) return s;
    close(s);
    return -1;
}

static double seconds(void) { return (double)clock_gettime_nsec_np(CLOCK_UPTIME_RAW) / 1e9; }

static void *pictures(void *unused) {
    struct { ino_t ino; dev_t dev; void *at; size_t size; } known[8] = {0};  // Android uses the same few buffers again and again
    int s = -1, next = 0, old = 0;
    double asked = 0;
    bool news = false;
    for (;;) {
        if (!wanted || s < 0) {
            if (s >= 0) close(s);
            s = -1;
            if (wanted) s = driver_connect();
            if (s < 0) {
                if (!world->init || kill(world->init, 0)) exit(0);  // Android is gone
                usleep(100000);
                continue;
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
        bool fits = known[k].at && known[k].size >= (size_t)width * (size_t)height * 4;
        if (fits) copy(known[k].at, to);
        write(s, "ACK", 3);
        if (fits) dispatch_async_f(dispatch_get_main_queue(), to, show);
        news = true;
    }
}

// ---- fingers and keys ----------------------------------------------------------------------------------------

static int devices[INPUT_DEVICES] = {-1, -1};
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
// `at`: 0 to 1 across the window. Android expects the unturned screen.
static void finger(int f, CGPoint at, bool touches) {
    if (!touches && !down[f]) return;
    double x = at.x, y = at.y;
    if (turned == 1) { x = 1 - at.y; y = at.x; }
    if (turned == 2) { x = 1 - at.x; y = 1 - at.y; }
    if (turned == 3) { x = at.y; y = 1 - at.x; }
    int e[6][3], n = 0;
#define ADD(t, c, v) (e[n][0] = t, e[n][1] = c, e[n][2] = v, n++)
    ADD(EV_ABS, ABS_MT_SLOT, f);
    if (touches != down[f]) ADD(EV_ABS, ABS_MT_TRACKING_ID, touches ? tracking = (tracking + 1) & 0xffff : -1);
    if (touches) { ADD(EV_ABS, ABS_MT_POSITION_X, limit(x * width, width)); ADD(EV_ABS, ABS_MT_POSITION_Y, limit(y * height, height)); }
    if (touches != down[f] && fingers == !touches) ADD(EV_KEY, BTN_TOUCH, touches);
    if (touches != down[f]) fingers += touches ? 1 : -1;
    down[f] = touches;
    events(INPUT_TOUCH, e, n);
}
static void key(int code, bool shift) {
    if (shift) events(INPUT_KEYS, (int[][3]){{EV_KEY, KEY_LEFTSHIFT, 1}}, 1);
    events(INPUT_KEYS, (int[][3]){{EV_KEY, code, 1}}, 1);
    events(INPUT_KEYS, (int[][3]){{EV_KEY, code, 0}}, 1);
    if (shift) events(INPUT_KEYS, (int[][3]){{EV_KEY, KEY_LEFTSHIFT, 0}}, 1);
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

static CGPoint place_of(id event) {
    CGPoint p = SEND(CGPoint, event, "locationInWindow", (id, SEL));
    CGRect b = SEND(CGRect, view, "bounds", (id, SEL));
    return (CGPoint){p.x / b.size.width, 1 - p.y / b.size.height};
}
static void on_down(id self, SEL s, id e) { finger(0, place_of(e), true); }
static void on_drag(id self, SEL s, id e) { if (down[0]) finger(0, place_of(e), true); }
static void on_up(id self, SEL s, id e) { finger(0, place_of(e), false); }
static void on_right(id self, SEL s, id e) { key(KEY_BACK, false); }

// Scrolling is a finger that drags. Android lets it glide on by itself, so what macOS sends for that is left out.
static CGPoint drag;
static int wheel_turn;
static void wheel_rest(void *turn) { if ((int)(long)turn == wheel_turn) finger(1, drag, false); }
static void on_scroll(id self, SEL s, id e) {
    long phase = NUMBER(e, "phase");
    if (NUMBER(e, "momentumPhase")) return;
    CGRect b = SEND(CGRect, view, "bounds", (id, SEL));
    double dx = REAL(e, "scrollingDeltaX"), dy = REAL(e, "scrollingDeltaY");
    if (!SEND(BOOL, e, "hasPreciseScrollingDeltas", (id, SEL))) { dx *= 20; dy *= 20; }  // the steps of a mouse wheel
    if (phase & (8 | 16)) { finger(1, drag, false); return; }  // ended, cancelled
    if (!down[1]) {
        if (!dx && !dy) return;
        drag = place_of(e);
        if (drag.x < 0 || drag.x > 1 || drag.y < 0 || drag.y > 1) return;
        finger(1, drag, true);
    }
    drag.x += dx / b.size.width;
    drag.y += dy / b.size.height;
    if (drag.x < 0 || drag.x > 1 || drag.y < 0 || drag.y > 1) { finger(1, drag, false); return; }  // over the edge: the next one starts anew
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

// The picture fills the window and is turned upright
static void place_picture(void) {
    CGRect b = SEND(CGRect, view, "bounds", (id, SEL));
    double w = turned & 1 ? b.size.height : b.size.width, h = turned & 1 ? b.size.width : b.size.height;
    static const double cos_[] = {1, 0, -1, 0}, sin_[] = {0, 1, 0, -1};
    double c = cos_[turned], s = sin_[turned];
    id t = class_("CATransaction");
    DO(t, "begin");
    FLAG(t, "setDisableActions:", YES);
    SEND(void, picture, "setBounds:", (id, SEL, CGRect), (CGRect){{0, 0}, {w, h}});
    SEND(void, picture, "setPosition:", (id, SEL, CGPoint), (CGPoint){b.size.width / 2, b.size.height / 2});
    SEND(void, picture, "setAffineTransform:", (id, SEL, CGAffineTransform), (CGAffineTransform){c, s, -s, c, 0, 0});
    DO(t, "commit");
}
static void on_resize(id self, SEL s, id n) { place_picture(); }
static void layout(void) {
    CGRect frame = SEND(CGRect, win, "frame", (id, SEL)), room = SEND(CGRect, GET(win, "screen") ?: GET(class_("NSScreen"), "mainScreen"), "visibleFrame", (id, SEL));
    CGRect inside = SEND(CGRect, win, "contentRectForFrameRect:", (id, SEL, CGRect), frame);
    double w = turned & 1 ? height : width, h = turned & 1 ? width : height;
    double longest = inside.size.width > inside.size.height ? inside.size.width : inside.size.height, bar = frame.size.height - inside.size.height;
    double scale = longest / (w > h ? w : h);
    if (w * scale > room.size.width) scale = room.size.width / w;
    if (h * scale > room.size.height - bar) scale = (room.size.height - bar) / h;
    CGSize size = {w * scale, h * scale};
    SEND(void, win, "setContentAspectRatio:", (id, SEL, CGSize), size);
    double cx = frame.origin.x + frame.size.width / 2, top = frame.origin.y + frame.size.height;
    CGRect next = {{cx - size.width / 2, top - size.height - bar}, {size.width, size.height + bar}};
    if (next.origin.x < room.origin.x) next.origin.x = room.origin.x;
    if (next.origin.x + next.size.width > room.origin.x + room.size.width) next.origin.x = room.origin.x + room.size.width - next.size.width;
    if (next.origin.y < room.origin.y) next.origin.y = room.origin.y;
    SEND(void, win, "setFrame:display:", (id, SEL, CGRect, BOOL), next, YES);
    place_picture();
}
static void on_seen(id self, SEL s, id n) { wanted = NUMBER(win, "occlusionState") & 2; }

enum { BACK = 1, HOME, RECENT, POWER, LOUDER, QUIETER, TURN, PASTE };
static void on_menu(id self, SEL s, id item) {
    static const int codes[] = {[BACK] = KEY_BACK, [HOME] = KEY_HOMEPAGE, [RECENT] = KEY_APPSELECT, [POWER] = KEY_POWER, [LOUDER] = KEY_VOLUMEUP, [QUIETER] = KEY_VOLUMEDOWN};
    static const char *const turns[] = {"cmd window user-rotation lock 0", "cmd window user-rotation lock 1", "cmd window user-rotation lock 2", "cmd window user-rotation lock 3"};
    long what = NUMBER(item, "tag");
    if (what <= QUIETER) key(codes[what], false);
    else if (what == TURN) tell(turns[turned ? 0 : 1]);
    else {
        id t = SEND(id, GET(class_("NSPasteboard"), "generalPasteboard"), "stringForType:", (id, SEL, id), text("public.utf8-plain-text"));
        const char *c = t ? SEND(const char *, t, "UTF8String", (id, SEL)) : NULL;
        if (c) type_text(c);
    }
}
static id menu_new(id bar, const char *title) {
    id item = GET(class_("NSMenuItem"), "new"), m = SEND(id, GET(class_("NSMenu"), "alloc"), "initWithTitle:", (id, SEL, id), text(title));
    GIVE(item, "setSubmenu:", m);
    GIVE(bar, "addItem:", item);
    return m;
}
static void menu_add(id menu, const char *title, const char *action, const char *letter, int tag, id target) {
    id i = SEND(id, menu, "addItemWithTitle:action:keyEquivalent:", (id, SEL, id, SEL, id), text(title), sel_registerName(action), text(letter));
    SEND(void, i, "setTag:", (id, SEL, long), tag);
    if (target) GIVE(i, "setTarget:", target);
}

int window(const char *dir, const char *title) {
    instance_use(dir);
    if (!instance_running()) die("%s isn't running; start it with: droidcrate-engine boot --instance %s", dir, dir);
    strlcpy(folder_, dir, sizeof folder_);
    if (!realpath(dir, folder_)) die("no instance at %s", dir);
    world_open(opt.run, NULL);
    proc_gone(getpid());  // Android has no business with this process
    width = world->width;
    height = world->height;
    char path[1100];
    snprintf(path, sizeof path, "%s/tmp/ipc", opt.run);
    if (chdir(path)) die("no display driver at %s", path);
    signal(SIGPIPE, SIG_IGN);
    questions = dispatch_queue_create("questions", NULL);

    if (!dlopen("/System/Library/Frameworks/AppKit.framework/AppKit", RTLD_NOW)) die("%s", dlerror());
    GET(class_("NSAutoreleasePool"), "new");
    app = GET(class_("NSApplication"), "sharedApplication");
    SEND(BOOL, app, "setActivationPolicy:", (id, SEL, long), 0);

    Class k = objc_allocateClassPair(objc_getClass("NSView"), "DroidcrateScreen", 0);
    const struct { const char *name; void *code; const char *types; } methods[] = {
        {"mouseDown:", on_down, "v@:@"}, {"mouseDragged:", on_drag, "v@:@"}, {"mouseUp:", on_up, "v@:@"}, {"rightMouseDown:", on_right, "v@:@"}, {"scrollWheel:", on_scroll, "v@:@"},
        {"magnifyWithEvent:", on_pinch, "v@:@"}, {"keyDown:", on_key, "v@:@"}, {"acceptsFirstResponder", yes, "B@:"}, {"acceptsFirstMouse:", yes_to, "B@:@"},
        {"windowDidResize:", on_resize, "v@:@"}, {"windowDidChangeOcclusionState:", on_seen, "v@:@"}, {"act:", on_menu, "v@:@"}, {"applicationShouldTerminateAfterLastWindowClosed:", yes_to, "B@:@"},
    };
    for (size_t i = 0; i < sizeof methods / sizeof *methods; i++) class_addMethod(k, sel_registerName(methods[i].name), (IMP)methods[i].code, methods[i].types);
    objc_registerClassPair(k);

    CGRect room = SEND(CGRect, GET(class_("NSScreen"), "mainScreen"), "visibleFrame", (id, SEL));
    double scale = 0.85 * room.size.height / height;
    if (width * scale > room.size.width) scale = room.size.width / width;
    CGRect frame = {{0, 0}, {width * scale, height * scale}};
    win = SEND(id, GET(class_("NSWindow"), "alloc"), "initWithContentRect:styleMask:backing:defer:", (id, SEL, CGRect, unsigned long, unsigned long, BOOL), frame, 15, 2, NO);  // with a title and all buttons
    view = SEND(id, GET((id)k, "alloc"), "initWithFrame:", (id, SEL, CGRect), frame);
    FLAG(view, "setWantsLayer:", YES);
    picture = GET(class_("CALayer"), "layer");
    GIVE(GET(view, "layer"), "addSublayer:", picture);
    GIVE(win, "setContentView:", view);
    GIVE(win, "setBackgroundColor:", GET(class_("NSColor"), "blackColor"));
    GIVE(win, "setTitle:", text(title ? title : strrchr(folder_, '/') + 1));
    GIVE(win, "setDelegate:", view);
    GIVE(app, "setDelegate:", view);
    GIVE(win, "makeFirstResponder:", view);
    id bar = GET(class_("NSMenu"), "new"), menu = menu_new(bar, "Droidcrate");
    menu_add(menu, "Close", "terminate:", "q", 0, NULL);
    menu_add(menu, "Minimize", "performMiniaturize:", "m", 0, NULL);
    menu = menu_new(bar, "Android");
    const struct { const char *title, *letter; int tag; } items[] = {{"Back", "b", BACK}, {"Home", "h", HOME}, {"Recent Apps", "s", RECENT}, {"Power", "p", POWER},
        {"Volume Up", "\uf700", LOUDER}, {"Volume Down", "\uf701", QUIETER}, {"Rotate", "r", TURN}, {"Paste", "v", PASTE}};
    for (size_t i = 0; i < sizeof items / sizeof *items; i++) menu_add(menu, items[i].title, "act:", items[i].letter, items[i].tag, view);
    GIVE(app, "setMainMenu:", bar);

    surfaces_make();
    layout();
    DO(win, "center");
    GIVE(win, "makeKeyAndOrderFront:", NULL);
    FLAG(app, "activateIgnoringOtherApps:", YES);
    pthread_t t;
    pthread_create(&t, NULL, pictures, NULL);
    DO(app, "run");
    return 0;
}
