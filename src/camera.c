// The Mac's camera for Android's apps, on or off for each instance: droidcrate-engine camera DIR [on|off].
// droidcrate.app, next to this program, has the camera (mac-camera/main.m). This file starts and stops it.
// How the pictures get to Android is described in camera/dc_frames.h.
#include <errno.h>
#include <fcntl.h>
#include <libproc.h>
#include <signal.h>
#include <spawn.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <sys/wait.h>
#include <unistd.h>
#include "../camera/dc_frames.h"
#include "world.h"

extern char **environ;

static const char *file(void) { static char path[1100]; snprintf(path, sizeof path, "%s/dev/droidcrate-camera", opt.run); return path; }
static const char *setting(void) { static char path[1100]; snprintf(path, sizeof path, "%s/../mac-camera", opt.run); return path; }  // exists: on

static struct dc_frames *frames_open(void) {
    int fd = open(file(), O_RDWR | O_CLOEXEC);
    if (fd < 0) return NULL;
    void *p = mmap(NULL, DC_FRAMES_HEADER, PROT_READ | PROT_WRITE, MAP_SHARED, fd, 0);
    close(fd);
    return p == MAP_FAILED ? NULL : p;
}

// At the start of Android, by the process that lives as long as Android does
void camera_create(void) {
    int fd = open(file(), O_RDWR | O_CREAT | O_TRUNC | O_CLOEXEC, 0600);
    if (fd < 0 || ftruncate(fd, DC_FRAMES_SIZE)) die("can't make %s", file());
    struct dc_frames head = {.magic = DC_FRAMES_MAGIC, .android = getpid()};
    write(fd, &head, sizeof head);
    close(fd);
    owner_set(-1, file(), &(struct owner){1047, 1047, 0660 | S_IFREG});  // cameraserver
}

static bool helper_runs(const struct dc_frames *f) {
    char name[64] = "";
    int pid = __atomic_load_n(&f->helper, __ATOMIC_ACQUIRE);
    return pid > 0 && !kill(pid, 0) && proc_name(pid, name, sizeof name) > 0 && !strcmp(name, "droidcrate");  // the number may belong to somebody else by now
}

static bool app_find(char out[1200]) {
    const char *const places[] = {"bin", "build"};
    snprintf(out, 1200, "%.*s/droidcrate.app", (int)(strrchr(opt.engine, '/') - opt.engine), opt.engine);
    if (!access(out, F_OK)) return true;
    for (int i = 0; i < 2; i++) {  // this program may be the copy that the instance has
        snprintf(out, 1200, "%s/../%s/droidcrate.app", world->root, places[i]);
        if (!access(out, F_OK)) return true;
    }
    return false;
}

static void helper_start(void) {
    char app[1200], dir[1100], picture[1100] = "DROIDCRATE_CAMERA_PICTURE=";
    if (!app_find(app)) { fprintf(stderr, "droidcrate-engine: droidcrate.app isn't next to the engine, so there is no Mac camera\n"); return; }
    snprintf(dir, sizeof dir, "%.*s", (int)(strrchr(opt.run, '/') - opt.run), opt.run);
    char *argv[16] = {"open", "-g", "-j", "-n", "-a", app};
    int n = 6;
    if (getenv("DROIDCRATE_CAMERA_PICTURE")) { strlcat(picture, getenv("DROIDCRATE_CAMERA_PICTURE"), sizeof picture); argv[n++] = "--env"; argv[n++] = picture; }
    argv[n++] = "--args"; argv[n++] = (char *)file(); argv[n++] = opt.engine; argv[n++] = dir;
    pid_t pid;
    if (!posix_spawn(&pid, "/usr/bin/open", NULL, NULL, argv, environ)) waitpid(pid, NULL, 0);
}

// Android is starting: switch the camera on if that is what the user wants
void camera_boot(void) {
    if (access(setting(), F_OK)) return;
    if (!fork()) {  // `open` takes a moment
        helper_start();
        _exit(0);
    }
}

int camera(const char *dir, const char *what) {
    instance_use(dir);
    bool runs = instance_running();
    if (runs) {
        world_open(opt.run, NULL);
        proc_gone(getpid());  // Android has no business with this process
    }
    struct dc_frames *f = runs ? frames_open() : NULL;
    if (runs && !f) die("this Android was started by an older engine: restart it first");
    if (what && !strcmp(what, "off")) {
        unlink(setting());
        if (f && helper_runs(f)) kill(f->helper, SIGTERM);
        puts("off: Android's cameras show a test picture");
        return 0;
    }
    if (what && strcmp(what, "on")) die("the camera can be on or off, not %s", what);
    if (what) {
        int fd = open(setting(), O_WRONLY | O_CREAT | O_CLOEXEC, 0600);
        if (fd < 0) die("can't write %s", setting());
        close(fd);
        if (f && !helper_runs(f)) {
            f->state = DC_CAMERA_OFF;
            helper_start();
            for (int i = 0; i < 100 && f->state == DC_CAMERA_OFF; i++) usleep(50000);
        }
    } else if (access(setting(), F_OK)) {
        puts("off: Android's cameras show a test picture");
        return 0;
    }
    if (!f) { puts("on, from the next start of this Android"); return 0; }
    switch (helper_runs(f) || f->state == DC_CAMERA_DENIED ? f->state : DC_CAMERA_OFF) {
    case DC_CAMERA_READY: puts("on: Android's cameras show what the Mac's camera sees"); return 0;
    case DC_CAMERA_ASKING: puts("waiting for you: macOS asks whether droidcrate may use the camera"); return 0;
    case DC_CAMERA_DENIED: puts("not allowed: switch droidcrate on in System Settings > Privacy & Security > Camera, then try again"); return 1;
    case DC_CAMERA_MISSING: puts("on, but this Mac has no camera that can be used now"); return 1;
    }
    puts("on, but droidcrate.app doesn't run: switch it off and on again");
    return 1;
}
