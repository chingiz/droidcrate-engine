// The phone that the window draws around Android's screen, and the bar that floats above it. All of it is made of
// Core Animation layers, sized in Android's dp, so that the frame grows and shrinks with the picture.
#include <math.h>
#include "engine.h"
#include "mac.h"
#include "world.h"

struct phone phone;

enum { BAR = 52, GAP = 10, NARROWEST = 300 };  // points

// The three kinds of device. The screens' corners are what phone/build.sh tells Android.
static const struct look { double edge, bezel, corner, out; } looks[] = {
    {3, 9, 40, 3},   // phones
    {3, 13, 16, 3},  // tablets and foldables
    {2, 8, 0, 0},      // TV
};
static const struct look *look(void) {
    double dp = (phone.width < phone.height ? phone.width : phone.height) * 160. / phone.dpi;
    return &looks[dp < 500 ? 0 : dp < 600 ? 2 : 1];
}
// The buttons on the right side: where they begin, from the top, and how long they are, in dp
static const struct { enum act act; double at, length; } sides[] = {{POWER, 150, 72}, {LOUDER, 252, 52}, {QUIETER, 310, 52}};
enum { SIDES = 3 };

static id whole, edge, body, rim, screen, side[SIDES];  // layers; `whole` holds the others and is what turns
static id bar, words, second;
static double pressed[SIDES] = {1, 1, 1};

static double dp(double n) { return n * phone.dpi / 160 * phone.scale; }
static double margin(void) { return phone.bare ? 0 : dp(look()->out); }
static double thick(void) { return phone.bare ? 0 : dp(look()->edge + look()->bezel); }
static double corner(void) { return dp(look()->corner); }
static double outer(void) { return phone.bare ? corner() : look()->corner ? corner() + thick() : dp(6); }

id class_new(const char *name, const char *parent, const struct method *methods, int n) {
    Class k = objc_allocateClassPair(objc_getClass(parent), name, 0);
    for (int i = 0; i < n; i++) class_addMethod(k, sel_registerName(methods[i].name), (IMP)methods[i].code, methods[i].types);
    objc_registerClassPair(k);
    return (id)k;
}

// ---- where things are --------------------------------------------------------------------------------------

static CGSize device(void) {  // with its frame, not turned
    return (CGSize){phone.width * phone.scale + 2 * thick(), phone.height * phone.scale + 2 * thick()};
}
CGSize frame_size(double scale) {
    double before = phone.scale;
    phone.scale = scale;
    CGSize d = device();
    double w = (phone.turned & 1 ? d.height : d.width) + 2 * margin(), h = (phone.turned & 1 ? d.width : d.height) + 2 * margin();
    phone.scale = before;
    return (CGSize){ceil(w > NARROWEST ? w : NARROWEST), ceil(h) + GAP + BAR};
}
// The other way round from how the layer turns: from the view to the phone when it isn't turned
static CGPoint upright(CGPoint p) {
    CGSize d = device();
    double x = p.x - mid_x(phone.body), y = p.y - mid_y(phone.body), t = x;
    if (phone.turned == 1) { x = y; y = -t; }
    if (phone.turned == 2) { x = -x; y = -y; }
    if (phone.turned == 3) { x = -y; y = t; }
    return (CGPoint){x + d.width / 2, y + d.height / 2};
}
static CGRect side_at(int i) {
    CGSize d = device();
    double length = dp(sides[i].length), deep = dp(6);
    return (CGRect){{d.width - deep + dp(look()->out) * pressed[i], d.height - dp(sides[i].at) - length}, {deep, length}};
}
static bool in_round(CGRect r, double radius, CGPoint p) {
    if (!in_rect(r, p)) return false;
    double x = fmin(p.x - r.origin.x, r.origin.x + r.size.width - p.x), y = fmin(p.y - r.origin.y, r.origin.y + r.size.height - p.y);
    return x >= radius || y >= radius || hypot(radius - x, radius - y) <= radius;
}
enum part frame_part(CGPoint p, int *what) {
    CGRect b = phone.body;
    if (!in_rect(inset(b, -margin() - 2), p)) return NOTHING;
    // The corners make it larger and smaller. Without a frame, that is the outermost bit of the picture.
    double x = fmin(p.x - b.origin.x, b.origin.x + b.size.width - p.x), y = fmin(p.y - b.origin.y, b.origin.y + b.size.height - p.y);
    double reach = fmax(outer(), 18);
    CGRect inside = phone.bare ? inset(b, 6) : phone.screen;
    if (x < reach && y < reach && !in_round(inside, phone.bare ? fmax(corner() - 6, 0) : corner(), p)) {
        if (what) *what = (p.y > mid_y(b) ? 1 : 4) | (p.x < mid_x(b) ? 2 : 8);
        return CORNER;
    }
    if (in_rect(phone.screen, p)) return SCREEN;
    CGPoint u = upright(p);
    if (!phone.bare && look()->out > 0 && u.x > device().width - thick())
        for (int i = 0; i < SIDES; i++) {
            CGRect r = side_at(i);
            if (u.y > r.origin.y - 3 && u.y < r.origin.y + r.size.height + 3) { if (what) *what = sides[i].act; return BUTTON; }
        }
    return BODY;
}

// ---- drawing -----------------------------------------------------------------------------------------------

static id color(double white) {
    return GET(SEND(id, class_("NSColor"), "colorWithSRGBRed:green:blue:alpha:", (id, SEL, double, double, double, double), white, white, white * 1.03, 1), "CGColor");
}
static id layer(const char *class, id into) {
    id l = GET(class_(class), "layer");
    if (into) GIVE(into, "addSublayer:", l);
    return l;
}
static void put(id l, CGRect r, double radius) {
    PUT(l, "setFrame:", r);
    SET(l, "setCornerRadius:", radius);
}
static void shades(id gradient, const double *white, int n, CGPoint from, CGPoint to) {
    id list = GET(class_("NSMutableArray"), "array");
    for (int i = 0; i < n; i++) GIVE(list, "addObject:", color(white[i]));
    GIVE(gradient, "setColors:", list);
    SEND(void, gradient, "setStartPoint:", (id, SEL, CGPoint), from);
    SEND(void, gradient, "setEndPoint:", (id, SEL, CGPoint), to);
}

void frame_layout(CGSize all) {
    CGSize d = device();
    double w = phone.turned & 1 ? d.height : d.width, h = phone.turned & 1 ? d.width : d.height, t = thick(), e = phone.bare ? 0 : dp(look()->edge);
    phone.body = (CGRect){{(all.width - w) / 2, margin()}, {w, h}};
    phone.screen = inset(phone.body, t);

    id transaction = class_("CATransaction");
    DO(transaction, "begin");
    FLAG(transaction, "setDisableActions:", YES);
    static const double cos_[] = {1, 0, -1, 0}, sin_[] = {0, 1, 0, -1};
    double c = cos_[phone.turned], s = sin_[phone.turned];
    PUT(whole, "setBounds:", ((CGRect){{0, 0}, d}));
    SEND(void, whole, "setPosition:", (id, SEL, CGPoint), (CGPoint){mid_x(phone.body), mid_y(phone.body)});
    SEND(void, whole, "setAffineTransform:", (id, SEL, CGAffineTransform), (CGAffineTransform){c, s, -s, c, 0, 0});
    CGRect r = {{0, 0}, d};
    put(edge, r, outer());
    put(body, inset(r, e), fmax(outer() - e, 0));
    put(rim, inset(r, e), fmax(outer() - e, 0));
    put(screen, inset(r, t), corner());
    FLAG(edge, "setHidden:", phone.bare);
    FLAG(body, "setHidden:", phone.bare);
    FLAG(rim, "setHidden:", phone.bare);
    for (int i = 0; i < SIDES; i++) {
        put(side[i], side_at(i), dp(1.5));
        FLAG(side[i], "setHidden:", phone.bare || !look()->out);
    }
    DO(transaction, "commit");
    double wide = fmax(w, NARROWEST);
    PUT(bar, "setFrame:", ((CGRect){{floor((all.width - wide) / 2), all.height - BAR}, {floor(wide), BAR}}));
}
void frame_button(int act, double out) {
    for (int i = 0; i < SIDES; i++) if ((int)sides[i].act == act) { pressed[i] = out; put(side[i], side_at(i), dp(1.5)); }
}
// Like a camera's
void frame_flash(void) {
    id white = layer("CALayer", screen), fade = SEND(id, class_("CABasicAnimation"), "animationWithKeyPath:", (id, SEL, id), text("opacity"));
    PUT(white, "setFrame:", RECT(screen, "bounds"));
    GIVE(white, "setBackgroundColor:", color(1));
    SEND(void, white, "setOpacity:", (id, SEL, float), 0);
    GIVE(fade, "setFromValue:", SEND(id, class_("NSNumber"), "numberWithDouble:", (id, SEL, double), 0.8));
    SET(fade, "setDuration:", 0.4);
    SEND(void, white, "addAnimation:forKey:", (id, SEL, id, id), fade, text("flash"));
    SEND(void, white, "performSelector:withObject:afterDelay:", (id, SEL, SEL, id, double), sel_registerName("removeFromSuperlayer"), NULL, 0.5);
}

// ---- the bar -----------------------------------------------------------------------------------------------

static id lights[3];
static bool over_lights;
static void lights_look(void) { for (int i = 0; i < 3; i++) if (CAN(lights[i], "mouseEnteredOrExited")) DO(lights[i], "mouseEnteredOrExited"); }
static void bar_entered(id self, SEL s, id e) { over_lights = true; lights_look(); }
static void bar_left(id self, SEL s, id e) { over_lights = false; lights_look(); }
static BOOL bar_in_group(id self, SEL s, id button) { return over_lights; }  // macOS's window buttons ask this to show their signs

static BOOL no(id self, SEL s) { return NO; }
// Over the green button macOS offers to put the window into a half of the screen, which a phone doesn't fit
static void no_halves(id button) {
    id cell = GET(button, "cell");
    if (!CAN(cell, "wantsHoverTracking")) return;
    object_setClass(cell, (Class)class_new("DroidcrateGreen", object_getClassName(cell), (struct method[]){{"wantsHoverTracking", no, "B@:"}}, 1));
}
static void bar_down(id self, SEL s, id e) { GIVE(GET(self, "window"), "performWindowDragWithEvent:", e); }
static BOOL bar_yes(id self, SEL s, id e) { return YES; }

static id label(id into, const char *s, double size, double weight, const char *color_, CGRect r) {
    id l = SEND(id, class_("NSTextField"), "labelWithString:", (id, SEL, id), text(s));
    GIVE(l, "setFont:", SEND(id, class_("NSFont"), "systemFontOfSize:weight:", (id, SEL, double, double), size, weight));
    GIVE(l, "setTextColor:", GET(class_("NSColor"), color_));
    CHOOSE(l, "setLineBreakMode:", 4);          // … at the end
    CHOOSE(l, "setAutoresizingMask:", 2);       // as wide as there is room
    PUT(l, "setFrame:", r);
    GIVE(into, "addSubview:", l);
    return l;
}
void frame_say(const char *s) { GIVE(second, "setStringValue:", text(s ? s : android_name(world->root))); }

static void bar_make(id view, const char *title) {
    const struct method methods[] = {{"mouseDown:", bar_down, "v@:@"}, {"mouseEntered:", bar_entered, "v@:@"}, {"mouseExited:", bar_left, "v@:@"},
        {"_mouseInGroup:", bar_in_group, "B@:@"}, {"acceptsFirstMouse:", bar_yes, "B@:@"}};
    CGRect r = {{0, 0}, {NARROWEST, BAR}};
    id inside = SEND(id, GET(class_new("DroidcrateBar", "NSView", methods, 5), "alloc"), "initWithFrame:", (id, SEL, CGRect), r);
    CHOOSE(inside, "setAutoresizingMask:", 2 | 16);
    if (class_("NSGlassEffectView")) {
        bar = SEND(id, GET(class_("NSGlassEffectView"), "alloc"), "initWithFrame:", (id, SEL, CGRect), r);
        SET(bar, "setCornerRadius:", BAR / 2.);
        GIVE(bar, "setContentView:", inside);
    } else {
        bar = SEND(id, GET(class_("NSVisualEffectView"), "alloc"), "initWithFrame:", (id, SEL, CGRect), r);
        CHOOSE(bar, "setMaterial:", 3);         // like a title bar
        CHOOSE(bar, "setBlendingMode:", 0);     // with what is behind the window
        FLAG(bar, "setWantsLayer:", YES);
        SET(GET(bar, "layer"), "setCornerRadius:", 14);
        FLAG(GET(bar, "layer"), "setMasksToBounds:", YES);
        GIVE(bar, "addSubview:", inside);
    }
    static const int acts[] = {CLOSE, HIDE, FIT};
    for (int i = 0; i < 3; i++) {
        lights[i] = SEND(id, class_("NSWindow"), "standardWindowButton:forStyleMask:", (id, SEL, long, long), i, 15);
        CGRect f = RECT(lights[i], "frame");
        SEND(void, lights[i], "setFrameOrigin:", (id, SEL, CGPoint), (CGPoint){18 + i * (f.size.width + 9), (BAR - f.size.height) / 2});
        CHOOSE(lights[i], "setTag:", acts[i]);
        GIVE(lights[i], "setTarget:", view);
        SEND(void, lights[i], "setAction:", (id, SEL, SEL), sel_registerName("act:"));
        GIVE(inside, "addSubview:", lights[i]);
        if (acts[i] == FIT) no_halves(lights[i]);
    }
    id area = SEND(id, GET(class_("NSTrackingArea"), "alloc"), "initWithRect:options:owner:userInfo:", (id, SEL, CGRect, long, id, id), (CGRect){{10, 12}, {76, 28}}, 1 | 0x80, inside, NULL);
    GIVE(inside, "addTrackingArea:", area);
    words = label(inside, title, 13, 0.3, "labelColor", (CGRect){{92, 25}, {NARROWEST - 92 - 112, 17}});
    second = label(inside, "", 11, 0, "secondaryLabelColor", (CGRect){{92, 10}, {NARROWEST - 92 - 112, 14}});
    frame_say(NULL);
    static const struct { const char *symbol, *name; enum act act; } tools[] = {{"house", "Home", HOME}, {"camera", "Save Screenshot", SHOT}, {"rotate.right", "Rotate", TURN}};
    id size = SEND(id, class_("NSImageSymbolConfiguration"), "configurationWithPointSize:weight:", (id, SEL, double, double), 14, 0.23);
    for (int i = 0; i < 3; i++) {
        id image = SEND(id, class_("NSImage"), "imageWithSystemSymbolName:accessibilityDescription:", (id, SEL, id, id), text(tools[i].symbol), text(tools[i].name));
        id b = SEND(id, class_("NSButton"), "buttonWithImage:target:action:", (id, SEL, id, id, SEL), SEND(id, image, "imageWithSymbolConfiguration:", (id, SEL, id), size), view, sel_registerName("act:"));
        CHOOSE(b, "setTag:", tools[i].act);
        CHOOSE(b, "setBezelStyle:", 13);
        FLAG(b, "setShowsBorderOnlyWhileMouseInside:", YES);
        FLAG(b, "setRefusesFirstResponder:", YES);
        GIVE(b, "setToolTip:", text(tools[i].name));
        CHOOSE(b, "setAutoresizingMask:", 1);   // stays on the right
        PUT(b, "setFrame:", ((CGRect){{NARROWEST - 14 - (3 - i) * 32, (BAR - 28) / 2}, {30, 28}}));
        GIVE(inside, "addSubview:", b);
    }
    GIVE(view, "addSubview:", bar);
}

void frame_make(id view, id picture, const char *title) {
    whole = layer("CALayer", GET(view, "layer"));
    for (int i = 0; i < SIDES; i++) {
        side[i] = layer("CAGradientLayer", whole);
        shades(side[i], (double[]){0.36, 0.30, 0.16}, 3, (CGPoint){0, 0.5}, (CGPoint){1, 0.5});
    }
    edge = layer("CAGradientLayer", whole);
    shades(edge, (double[]){0.46, 0.27, 0.36, 0.24, 0.42}, 5, (CGPoint){0, 1}, (CGPoint){1, 0});
    GIVE(edge, "setBorderColor:", color(0.5));  // sets it apart from a dark desktop
    SET(edge, "setBorderWidth:", 0.5);
    body = layer("CALayer", whole);
    GIVE(body, "setBackgroundColor:", color(0.02));
    rim = layer("CALayer", whole);              // where metal and glass meet
    GIVE(rim, "setBorderColor:", color(0.13));
    SET(rim, "setBorderWidth:", 1);
    screen = picture;
    GIVE(screen, "setBackgroundColor:", color(0));
    FLAG(screen, "setMasksToBounds:", YES);
    GIVE(whole, "addSublayer:", screen);
    id *round[] = {&edge, &body, &rim, &screen};
    void *lib = dlopen("/System/Library/Frameworks/QuartzCore.framework/QuartzCore", RTLD_NOW);
    id *smooth = lib ? dlsym(lib, "kCACornerCurveContinuous") : NULL;
    for (int i = 0; i < 4 && smooth; i++) GIVE(*round[i], "setCornerCurve:", *smooth);
    bar_make(view, title);
}
