// droidcrate-engine [--root DIR] [--trace] PROGRAM [ARGS...]
#include <fcntl.h>
#include <mach-o/dyld.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/param.h>
#include <sys/resource.h>
#include <sys/stat.h>
#include <unistd.h>
#include "binder.h"
#include "world.h"

struct options opt;
extern _Noreturn void thread_first(const struct regs *r);

// Patched code has these key numbers built in, so make sure we get exactly them.
static void claim_keys(void) {
    pthread_key_t k, spare[KEY_ENTRY + 1];
    int n = 0;
    do {
        if (pthread_key_create(&k, NULL)) die("no free thread keys");
        if (k < KEY_TP) spare[n++] = k;
    } while (k < KEY_ENTRY);
    if (k != KEY_ENTRY) die("thread keys are taken");
    while (n) pthread_key_delete(spare[--n]);
    uint64_t base;
    __asm__("mrs %0, tpidrro_el0" : "=r"(base));
    pthread_setspecific(KEY_TP, &opt);
    if (((void **)base)[KEY_TP] != &opt) die("this macOS version keeps thread keys somewhere else");
}

_Noreturn void program_run(const char *path, char **argv, char **envp, bool restarted) {
    char host[MAXPATHLEN];
    struct regs r;
    size_t root = strlen(opt.root);
    bool inside = getcwd(host, sizeof host) && !strncmp(host, opt.root, root) && (host[root] == '/' || !host[root]);
    if (restarted) {
        struct place p;
        if (!path_find(-100, me->cwd, 0, &p)) chdir(p.host);
    } else {
        char guest[1024];
        path_guest(inside ? host : opt.root, guest);
        path_chdir(guest, inside ? host : opt.root);
        me->trace = opt.trace;
    }
    struct rlimit files_ = {61440, RLIM_INFINITY};
    if (setrlimit(RLIMIT_NOFILE, &files_) < 0) { getrlimit(RLIMIT_NOFILE, &files_); files_.rlim_cur = 50000 < files_.rlim_max ? 50000 : files_.rlim_max; setrlimit(RLIMIT_NOFILE, &files_); }
    umask(0);
    mem_begin();
    files_adopt_all();
    claim_keys();
    signals_init();
    int e = program_load(path, argv, envp, &r);
    if (e < 0) die("can't run %s: Linux error %d", path, -e);
    thread_first(&r);
}

static void usage(void) {
    puts("Runs an Android arm64 program on macOS, without a VM.\n\n"
         "usage: droidcrate-engine [--root DIR] [--instance DIR] [--pages 4|16] [--trace] PROGRAM [ARGS...]\n"
         "       droidcrate-engine boot --instance DIR [--root DIR] [--port N] [--size WxH@DPI] [--fps N] [--pages 4|16] [--set androidboot.X=Y] [--certificates DIR] [--trace]\n"
         "       droidcrate-engine window DIR [--title T]   show the screen\n"
         "       droidcrate-engine camera DIR [on|off]      let Android's apps use the Mac's camera\n"
         "       droidcrate-engine status DIR   running or not\n"
         "       droidcrate-engine stop DIR\n"
         "       droidcrate-engine --version\n\n"
         "  --instance DIR   a whole Android: its data is kept in this folder. Without it a program runs on its own.\n"
         "  --root DIR   Android's files (default: $DROIDCRATE_ENGINE_ROOT, then ../rootfs-35 next to this program)\n"
         "  --pages 4|16 the size of memory pages, in KB. A whole Android 15 or newer has 16, as new phones do, and everything\n"
         "               else 4. With 16 KB, apps need libraries that are built for it\n"
         "  --trace      print every system call the program makes");
}

// Where the processes of one Android meet. Programs that run on their own share a folder for each set of Android files.
static void run_folder(char out[1024]) {
    char temp[512];
    struct stat s;
    uint64_t h = 14695981039346656037ull;
    if (!confstr(_CS_DARWIN_USER_TEMP_DIR, temp, sizeof temp)) die("no folder for temporary files");
    for (const char *c = opt.root; *c; c++) h = (h ^ (uint8_t)*c) * 1099511628211ull;
    if (!stat(opt.engine, &s)) h = (h ^ (uint64_t)s.st_mtimespec.tv_sec ^ (uint64_t)s.st_mtimespec.tv_nsec) * 1099511628211ull;
    snprintf(out, 1024, "%sdce.%016llx%s", temp, h, opt.page > 4096 ? ".16k" : "");
}

// A command in a running Android sees what the programs see that its init starts: the same folders, and where Java code is.
static void like_init(char **env, int n, int room) {
    struct proc *init = world->init ? proc_find(world->init) : NULL;
    if (init) me->ns = init->ns;
    char path[1100], *line = NULL;
    size_t size = 0;
    snprintf(path, sizeof path, "%s/../data/system/environ/classpath", opt.run);
    FILE *f = fopen(path, "re");
    if (!f) return;
    while (n < room - 1 && getline(&line, &size, f) > 0) {
        char *value = strncmp(line, "export ", 7) ? NULL : strchr(line + 7, ' ');
        if (!value) continue;
        *value = '=';
        line[strcspn(line, "\n")] = 0;
        env[n++] = strdup(line + 7);
    }
    free(line);
    fclose(f);
}

int main(int argc, char **argv, char **envp) {
    char self[MAXPATHLEN], root[MAXPATHLEN];
    uint32_t n = sizeof self;
    if (_NSGetExecutablePath(self, &n) || !realpath(self, opt.engine)) die("can't find myself");
    engine_settle(argv, envp);
    if (argc == 2 && !strcmp(argv[1], "--fork")) {  // a child of a program that needs x18, see fork.c
        claim_keys();
        fork_arrive();
    }
    if (argc > 4 && !strcmp(argv[1], "--exec")) {  // from execve, see program_exec
        world_open(argv[2], NULL);
        program_run(argv[3], argv + 4, envp, true);
    }
    if (argc > 2 && !strcmp(argv[1], "--broker")) {  // from binder.c. With one more argument it stays and talks.
        strlcpy(opt.run, argv[2], sizeof opt.run);
        broker_main(argc > 3);
    }
    if (argc == 2 && !strcmp(argv[1], "--version")) { puts("droidcrate-engine " VERSION); return 0; }
    const char *given = getenv("DROIDCRATE_ENGINE_ROOT");
    if (given) strlcpy(root, given, sizeof root);
    else snprintf(root, sizeof root, "%.*s/../rootfs-35", (int)(strrchr(opt.engine, '/') - opt.engine), opt.engine);
    if (argc == 5 && !strcmp(argv[1], "trace")) {  // trace DIR PID on|off, for debugging
        instance_use(argv[2]);
        instance_engine(argv);
        world_open(opt.run, NULL);
        struct proc *p = proc_find(pid_out(atoi(argv[3])));
        if (!p) die("no process %s", argv[3]);
        p->trace = !strcmp(argv[4], "on");
        return 0;
    }
    if (argc == 3 && !strcmp(argv[1], "status")) {  // for scripts: 0 if it runs
        if (access(argv[2], F_OK)) { puts("not running"); return 1; }
        instance_use(argv[2]);
        bool on = instance_running();
        puts(on ? "running" : "not running");
        return !on;
    }
    if (argc > 1 && (!strcmp(argv[1], "window") || !strcmp(argv[1], "stop"))) {
        const char *dir = argc > 3 && !strcmp(argv[2], "--instance") ? argv[3] : argc > 2 ? argv[2] : ".";
        instance_use(dir);
        instance_engine(argv);
        const char *title = argc > 3 && !strcmp(argv[argc - 2], "--title") ? argv[argc - 1] : NULL;
        return *argv[1] == 'w' ? window(dir, title) : instance_stop(dir);
    }
    if ((argc == 3 || argc == 4) && !strcmp(argv[1], "camera")) {
        instance_use(argv[2]);
        instance_engine(argv);
        return camera(argv[2], argv[3]);
    }
    int i = argc > 1 && !strcmp(argv[1], "boot") ? argc : 1;
    const char *instance = NULL;
    for (; i < argc && argv[i][0] == '-'; i++) {
        if (!strcmp(argv[i], "--root") && i + 1 < argc) strlcpy(root, argv[++i], sizeof root);
        else if (!strcmp(argv[i], "--instance") && i + 1 < argc) instance = argv[++i];
        else if (!strcmp(argv[i], "--pages") && i + 1 < argc) opt.page = pages_given(argv[++i]);
        else if (!strcmp(argv[i], "--trace")) opt.trace = 1;
        else if (!strcmp(argv[i], "--")) { i++; break; }
        else { usage(); return strcmp(argv[i], "--help") ? 2 : 0; }
    }
    if (argc > 1 && !strcmp(argv[1], "boot")) return boot(root, argc - 2, argv + 2);
    if (!instance && (!realpath(root, opt.root) || strlen(opt.root) > 700)) die("no Android files at %s", root);
    if (i >= argc) { usage(); return 2; }
    if (!instance) engine_for(argv);
    char run_[1024];
    if (instance) { instance_use(instance); instance_engine(argv); strlcpy(run_, opt.run, sizeof run_); }
    else run_folder(run_);
    world_open(run_, instance ? NULL : opt.root);
    char path[1024], term[128];
    snprintf(path, sizeof path, "%s%s", strchr(argv[i], '/') ? "" : "/system/bin/", argv[i]);
    snprintf(term, sizeof term, "TERM=%s", getenv("TERM") ? getenv("TERM") : "dumb");
    char *env[24] = {"PATH=/product/bin:/apex/com.android.runtime/bin:/apex/com.android.art/bin:/system_ext/bin:/system/bin:/system/xbin:/odm/bin:/vendor/bin:/vendor/xbin",
        "HOME=/", "TMPDIR=/data/local/tmp", term, "ANDROID_ROOT=/system", "ANDROID_DATA=/data", "ANDROID_STORAGE=/storage",
        "ANDROID_ART_ROOT=/apex/com.android.art", "ANDROID_I18N_ROOT=/apex/com.android.i18n", "ANDROID_TZDATA_ROOT=/apex/com.android.tzdata",
        "ANDROID_ASSETS=/system/app", "EXTERNAL_STORAGE=/sdcard"};
    if (instance) like_init(env, 12, 24);
    char host[1024], start[2] = "";
    int fd = path_host(-100, path, 0, host) < 0 ? -1 : open(host, O_RDONLY | O_CLOEXEC);
    if (fd >= 0) { read(fd, start, 2); close(fd); }
    if (!memcmp(start, "#!", 2)) die("can't start %s: Linux error %ld", path, -program_exec(path, argv + i, env));  // a script
    program_run(path, argv + i, env, false);
}
