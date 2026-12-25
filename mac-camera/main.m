// droidcrate.app FILE ENGINE INSTANCE: gives the Mac's camera to one Android, see camera/dc_frames.h.
//
// It is an app of its own because macOS gives the camera to apps: the question is then about "droidcrate", and not
// about the Terminal or whatever else Android was started from. The engine starts it (src/camera.c), and it ends with
// Android, or when it is told to. The camera only runs while an Android app uses the camera.
#import <AVFoundation/AVFoundation.h>
#import <AppKit/AppKit.h>
#include <fcntl.h>
#include <signal.h>
#include <sys/event.h>
#include <sys/mman.h>
#include <unistd.h>
#include "../camera/dc_frames.h"

static struct dc_frames *frames;
static NSString *engine, *instance;
static dispatch_queue_t work;          // everything but the start happens here
static AVCaptureSession *session;
static bool running;
static CFAbsoluteTime asked, looked;   // when Android last wanted a picture, and when we last looked how it is turned
static int turned;                     // 0-3: by how many quarters Android's screen is turned

static void state(uint32_t s) { __atomic_store_n(&frames->state, s, __ATOMIC_RELEASE); }

// Android's app turns what the sensor sees, by an angle that depends on the sensor and on the screen. So that the
// picture ends up upright, turn it the other way first. This is the app's angle, clockwise.
static int angle(void) { return (frames->front ? 270 + 90 * turned : 90 - 90 * turned + 360) % 360; }

static void look_how_turned(void) {
    NSTask *task = [NSTask new];
    NSPipe *out = [NSPipe pipe];
    task.executableURL = [NSURL fileURLWithPath:engine];
    task.arguments = @[@"--instance", instance, @"sh", @"-c", @"dumpsys display | grep -m1 -o 'mCurrentOrientation=.'"];
    task.standardOutput = out;
    task.standardError = task.standardInput = NSFileHandle.fileHandleWithNullDevice;
    if (![task launchAndReturnError:nil]) return;
    dispatch_async(dispatch_get_global_queue(QOS_CLASS_UTILITY, 0), ^{
        NSData *data = [out.fileHandleForReading readDataToEndOfFile];
        const char *text = data.bytes;
        if (data.length < 21 || text[20] < '0' || text[20] > '3') return;  // after "mCurrentOrientation="
        int now = text[20] - '0';
        dispatch_async(work, ^{ turned = now; });
    });
}

// BGRA to RGBA
static inline uint32_t swap(uint32_t c) { return (c & 0xFF00FF00u) | ((c >> 16) & 0xFF) | ((c & 0xFF) << 16); }

static void picture(const uint8_t *from, size_t stride, int w, int h) {
    const uint32_t number = frames->latest + 1 ? frames->latest + 1 : DC_FRAMES_SLOTS;
    const int slot = number % DC_FRAMES_SLOTS, turn = angle();
    uint32_t *to = (uint32_t *)((uint8_t *)frames + DC_FRAMES_HEADER + (size_t)slot * DC_FRAMES_SLOT);
#define AT(x, y) swap(((const uint32_t *)(from + (size_t)(y) * stride))[x])
    int width, height;
    if (turn % 180 == 0) {
        width = MIN(w, 1920);
        height = MIN(h, 1080);
        const int left = (w - width) / 2, top = (h - height) / 2;
        for (int y = 0; y < height; y++) {
            const uint32_t *row = (const uint32_t *)(from + (size_t)(turn ? top + height - 1 - y : top + y) * stride) + left;
            uint32_t *out = to + (size_t)y * width;
            if (turn) for (int x = 0; x < width; x++) out[x] = swap(row[width - 1 - x]);
            else for (int x = 0; x < width; x++) out[x] = swap(row[x]);
        }
    } else {  // a phone that is held upright sees the middle of a wide picture
        width = MIN(h, 1920);
        height = MIN(MIN(w, width * 3 / 4), 1080);
        const int left = (w - height) / 2, top = (h - width) / 2;
        for (int y0 = 0; y0 < height; y0 += 16) for (int x0 = 0; x0 < width; x0 += 16)  // in small squares, for the caches
            for (int y = y0; y < MIN(y0 + 16, height); y++) for (int x = x0; x < MIN(x0 + 16, width); x++)
                to[(size_t)y * width + x] = turn == 90 ? AT(left + height - 1 - y, top + x) : AT(left + y, top + width - 1 - x);
    }
    __atomic_store_n(&frames->slots[slot].width, width, __ATOMIC_RELEASE);
    __atomic_store_n(&frames->slots[slot].height, height, __ATOMIC_RELEASE);
    __atomic_store_n(&frames->latest, number, __ATOMIC_RELEASE);
}

@interface Taker : NSObject <AVCaptureVideoDataOutputSampleBufferDelegate>
@end
@implementation Taker
- (void)captureOutput:(AVCaptureOutput *)output didOutputSampleBuffer:(CMSampleBufferRef)sample fromConnection:(AVCaptureConnection *)connection {
    CVPixelBufferRef p = CMSampleBufferGetImageBuffer(sample);
    if (!p || !running || CVPixelBufferLockBaseAddress(p, kCVPixelBufferLock_ReadOnly)) return;
    picture(CVPixelBufferGetBaseAddress(p), CVPixelBufferGetBytesPerRow(p), (int)CVPixelBufferGetWidth(p), (int)CVPixelBufferGetHeight(p));
    CVPixelBufferUnlockBaseAddress(p, kCVPixelBufferLock_ReadOnly);
}
@end
static Taker *taker;

// For tests: a picture from a file, in place of the camera
static uint32_t *still;
static bool still_open(NSString *path) {
    NSImage *image = path ? [[NSImage alloc] initWithContentsOfFile:path] : nil;
    if (!image) return false;
    still = calloc(1920 * 1080, 4);
    CGColorSpaceRef colors = CGColorSpaceCreateWithName(kCGColorSpaceSRGB);
    CGContextRef context = CGBitmapContextCreate(still, 1920, 1080, 8, 1920 * 4, colors, kCGBitmapByteOrder32Little | kCGImageAlphaPremultipliedFirst);
    CGContextDrawImage(context, CGRectMake(0, 0, 1920, 1080), [image CGImageForProposedRect:NULL context:nil hints:nil]);
    CGContextRelease(context);
    CGColorSpaceRelease(colors);
    return true;
}

static bool session_make(void) {
    AVCaptureDevice *device = [AVCaptureDevice defaultDeviceWithMediaType:AVMediaTypeVideo];
    AVCaptureDeviceInput *input = device ? [AVCaptureDeviceInput deviceInputWithDevice:device error:nil] : nil;
    if (!input) return false;
    session = [AVCaptureSession new];
    AVCaptureVideoDataOutput *output = [AVCaptureVideoDataOutput new];
    if (![session canAddInput:input] || ![session canAddOutput:output]) { session = nil; return false; }
    [session addInput:input];
    session.sessionPreset = [session canSetSessionPreset:AVCaptureSessionPreset1920x1080] ? AVCaptureSessionPreset1920x1080 : AVCaptureSessionPresetHigh;
    output.videoSettings = @{(id)kCVPixelBufferPixelFormatTypeKey: @(kCVPixelFormatType_32BGRA)};
    output.alwaysDiscardsLateVideoFrames = YES;
    [output setSampleBufferDelegate:taker queue:work];
    [session addOutput:output];
    return true;
}

static void begin(void) {
    // Look for the camera each time: one may have been plugged in, or taken away
    if (!still && !session_make()) { state(DC_CAMERA_MISSING); return; }
    state(DC_CAMERA_READY);
    running = true;
    looked = 0;
    [session startRunning];
}
static void end(void) {
    running = false;
    [session stopRunning];
    session = nil;
}

static void tick(void) {
    CFAbsoluteTime now = CFAbsoluteTimeGetCurrent();
    if (running && now - asked > 2) end();
    if (!running) return;
    if (now - looked > 1) { looked = now; look_how_turned(); }
    if (still) picture((uint8_t *)still, 1920 * 4, 1920, 1080);
}

static void allowed(bool yes) {
    if (!yes) {  // the answer stays in the file for `droidcrate-engine camera`
        state(DC_CAMERA_DENIED);
        exit(0);
    }
    state(DC_CAMERA_READY);
    dispatch_source_t timer = dispatch_source_create(DISPATCH_SOURCE_TYPE_TIMER, 0, 0, work);
    dispatch_source_set_event_handler(timer, ^{
        tick();
        if (!running) dispatch_suspend(timer);  // nothing at all happens until somebody asks
    });
    dispatch_source_set_timer(timer, DISPATCH_TIME_NOW, still ? NSEC_PER_SEC / 30 : NSEC_PER_SEC / 4, NSEC_PER_SEC / 100);
    int fd = open(NSProcessInfo.processInfo.arguments[1].fileSystemRepresentation, O_EVTONLY);
    dispatch_source_t file = dispatch_source_create(DISPATCH_SOURCE_TYPE_VNODE, (uintptr_t)fd, DISPATCH_VNODE_WRITE | DISPATCH_VNODE_DELETE, work);
    dispatch_source_set_event_handler(file, ^{
        if (dispatch_source_get_data(file) & DISPATCH_VNODE_DELETE) exit(0);  // Android starts again, and gets a new file
        asked = CFAbsoluteTimeGetCurrent();
        if (running) return;
        begin();
        if (running) dispatch_resume(timer);
    });
    dispatch_activate(file);
}

static void stop(int s) {
    state(DC_CAMERA_OFF);
    _exit(0);
}

int main(int argc, char **argv) {
    @autoreleasepool {
        if (argc < 4) { fputs("the engine starts this: droidcrate-engine camera DIR on\n", stderr); return 2; }
        int fd = open(argv[1], O_RDWR);
        frames = fd < 0 ? MAP_FAILED : mmap(NULL, DC_FRAMES_SIZE, PROT_READ | PROT_WRITE, MAP_SHARED, fd, 0);
        if (frames == MAP_FAILED || frames->magic != DC_FRAMES_MAGIC) { fprintf(stderr, "no pictures can go to %s\n", argv[1]); return 1; }
        close(fd);
        engine = @(argv[2]);
        instance = @(argv[3]);
        work = dispatch_queue_create("camera", NULL);
        taker = [Taker new];
        __atomic_store_n(&frames->helper, getpid(), __ATOMIC_RELEASE);
        signal(SIGTERM, stop);
        signal(SIGINT, stop);
        dispatch_source_t android = dispatch_source_create(DISPATCH_SOURCE_TYPE_PROC, (uintptr_t)frames->android, DISPATCH_PROC_EXIT, work);
        dispatch_source_set_event_handler(android, ^{ exit(0); });
        dispatch_activate(android);
        if (kill(frames->android, 0)) return 0;

        [NSApplication sharedApplication];
        if (still_open(NSProcessInfo.processInfo.environment[@"DROIDCRATE_CAMERA_PICTURE"])) allowed(true);
        else switch ([AVCaptureDevice authorizationStatusForMediaType:AVMediaTypeVideo]) {
        case AVAuthorizationStatusAuthorized: allowed(true); break;
        case AVAuthorizationStatusNotDetermined:
            state(DC_CAMERA_ASKING);
            [AVCaptureDevice requestAccessForMediaType:AVMediaTypeVideo completionHandler:^(BOOL yes) { dispatch_async(work, ^{ allowed(yes); }); }];
            break;
        default: allowed(false);
        }
        [NSApp run];
    }
    return 0;
}
