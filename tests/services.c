// A service and its clients, built on Android's own binder library (libbinder_ndk) and registered with
// Android's own servicemanager. For development only. The output must match
// tests/expected/services.txt, from real Linux.
#define _GNU_SOURCE
#include <android/binder_ibinder.h>
#include <android/binder_parcel.h>
#include <android/binder_status.h>
#include <dlfcn.h>
#include <pthread.h>
#include <signal.h>
#include <stdatomic.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

enum { ECHO_ALL = 1, WHO, WRITE_FILE, CALL_BACK, MAKE, FAIL, DIE, NOTE, SUM, SLOW };
static binder_status_t (*add_service)(AIBinder *, const char *);
static AIBinder *(*check_service)(const char *);
static void (*set_threads)(uint32_t), (*start_pool)(void), (*join_pool)(void);
static AIBinder_Class *cls;
static atomic_int *shared;
static const char name[] = "dce.test.echo";

static void ok(const char *what, int good) { printf("%-56s %s\n", what, good ? "ok" : "FAILED"); fflush(stdout); }

// ---- strings and arrays, as the library wants them
static bool take_string(void *p, int32_t n, char **buf) { if (n < 0) return true; *(char **)p = *buf = malloc((size_t)n + 1); return *buf; }
struct ints { int32_t n, *v; };
static bool take_ints(void *p, int32_t n, int32_t **buf) { struct ints *i = p; i->n = n; if (n > 0) *buf = i->v = malloc((size_t)n * 4); return true; }
struct bytes { int32_t n; int8_t *v; };
static bool take_bytes(void *p, int32_t n, int8_t **buf) { struct bytes *i = p; i->n = n; if (n > 0) *buf = i->v = malloc((size_t)n); return true; }

// ---- the service: every object of this class answers the same calls
struct self { int32_t number; };
static void *on_create(void *a) { struct self *s = malloc(sizeof *s); s->number = (int32_t)(long)a; return s; }
static void on_destroy(void *s) { atomic_fetch_add(&shared[1], 1); free(s); }
static binder_status_t on_dump(AIBinder *b, int fd, const char **args, uint32_t n) { dprintf(fd, "number %d, %u arguments%s%s\n", ((struct self *)AIBinder_getUserData(b))->number, n, n ? ": " : "", n ? args[0] : ""); return STATUS_OK; }

static binder_status_t on_call(AIBinder *b, transaction_code_t code, const AParcel *in, AParcel *out) {
    struct self *me = AIBinder_getUserData(b);
    switch (code) {
    case ECHO_ALL: {
        char *s = NULL;
        struct ints i = {0};
        double d = 0;
        int64_t l = 0;
        AParcel_readString(in, &s, take_string);
        AParcel_readInt32Array(in, &i, take_ints);
        AParcel_readDouble(in, &d);
        AParcel_readInt64(in, &l);
        AParcel_writeString(out, s, s ? (int32_t)strlen(s) : -1);
        AParcel_writeInt32Array(out, i.v, i.n);
        AParcel_writeDouble(out, d * 2);
        AParcel_writeInt64(out, -l);
        free(s); free(i.v);
        return STATUS_OK;
    }
    case WHO: AParcel_writeInt32(out, AIBinder_getCallingUid() == getuid()); AParcel_writeInt32(out, AIBinder_getCallingPid()); return AParcel_writeInt32(out, me->number);
    case WRITE_FILE: {
        int fd = -1;
        AParcel_readParcelFileDescriptor(in, &fd);
        write(fd, "written by the service", 22);
        close(fd);
        return STATUS_OK;
    }
    case CALL_BACK: {
        AIBinder *cb = NULL;
        AParcel *p = NULL, *r = NULL;
        AParcel_readStrongBinder(in, &cb);
        AIBinder_associateClass(cb, cls);
        AIBinder_prepareTransaction(cb, &p);
        binder_status_t e = AIBinder_transact(cb, WHO, &p, &r, 0);
        int32_t uid = 0, pid = 0, number = 0;
        if (!e) { AParcel_readInt32(r, &uid); AParcel_readInt32(r, &pid); AParcel_readInt32(r, &number); }
        AParcel_writeInt32(out, pid == getpid()); AParcel_writeInt32(out, number); AParcel_writeInt32(out, AIBinder_isRemote(cb));
        AParcel_delete(r);
        AIBinder_decStrong(cb);
        return STATUS_OK;
    }
    case MAKE: { AIBinder *n = AIBinder_new(cls, (void *)(long)(me->number + 1)); AParcel_writeStrongBinder(out, n); AIBinder_decStrong(n); return STATUS_OK; }
    case FAIL: { AStatus *s = AStatus_fromServiceSpecificErrorWithMessage(42, "on purpose"); AParcel_writeStatusHeader(out, s); AStatus_delete(s); return STATUS_OK; }
    case DIE: _exit(0);
    case NOTE: atomic_fetch_add(&shared[2], 1); return STATUS_OK;
    case SUM: {
        struct bytes y = {0};
        int64_t sum = 0;
        AParcel_readByteArray(in, &y, take_bytes);
        for (int i = 0; i < y.n; i++) sum += y.v[i];
        AParcel_writeInt64(out, sum);
        AParcel_writeByteArray(out, y.v, y.n);
        free(y.v);
        return STATUS_OK;
    }
    case SLOW: usleep(50000); return AParcel_writeInt32(out, 1);
    }
    return STATUS_UNKNOWN_TRANSACTION;
}

static int serve(void) {
    set_threads(7);
    AIBinder *b = AIBinder_new(cls, (void *)100l);
    AIBinder_Class_setOnDump(cls, on_dump);
    binder_status_t e = add_service(b, name);
    if (e) { printf("can't register: %d\n", e); return 1; }
    start_pool();
    atomic_store(&shared[0], 1);
    join_pool();
    return 1;
}

// ---- the clients
static AParcel *prepare(AIBinder *b) { AParcel *p = NULL; AIBinder_prepareTransaction(b, &p); return p; }
static int32_t int_of(AIBinder *b, transaction_code_t code, int which) { AParcel *p = prepare(b), *r = NULL; int32_t v = -1; if (!AIBinder_transact(b, code, &p, &r, 0)) for (int i = 0; i <= which; i++) AParcel_readInt32(r, &v); AParcel_delete(r); return v; }
static void on_death(void *cookie) { atomic_fetch_add((atomic_int *)cookie, 1); }
static void *crowd(void *a) {
    AIBinder *b = a;
    long bad = 0;
    for (int i = 0; i < 300; i++) {
        AParcel *p = prepare(b), *r = NULL;
        int32_t v[50];
        struct ints back = {0};
        char s[32], *t = NULL;
        for (int k = 0; k < 50; k++) v[k] = i * k;
        snprintf(s, sizeof s, "call %d", i);
        AParcel_writeString(p, s, (int32_t)strlen(s)); AParcel_writeInt32Array(p, v, 50); AParcel_writeDouble(p, i); AParcel_writeInt64(p, i);
        if (AIBinder_transact(b, ECHO_ALL, &p, &r, 0)) { bad++; continue; }
        AParcel_readString(r, &t, take_string); AParcel_readInt32Array(r, &back, take_ints);
        bad += !t || strcmp(s, t) || back.n != 50 || memcmp(back.v, v, sizeof v);
        free(t); free(back.v);
        AParcel_delete(r);
    }
    return (void *)bad;
}
static void *slow(void *b) { return (void *)(long)int_of(b, SLOW, 0); }
static double now(void) { struct timespec s; clock_gettime(CLOCK_MONOTONIC, &s); return (double)s.tv_sec * 1e6 + (double)s.tv_nsec / 1e3; }

static int use(void) {
    start_pool();
    AIBinder *b = check_service(name);
    ok("find the service by name", b && AIBinder_associateClass(b, cls) && AIBinder_isRemote(b));
    if (!b) return 1;
    ok("a name nobody has", !check_service("dce.test.nobody"));
    ok("ping", AIBinder_ping(b) == STATUS_OK && AIBinder_isAlive(b));
    AParcel *p = prepare(b), *r = NULL;
    int32_t v[3] = {1, -2, 3};
    char *s = NULL;
    struct ints i = {0};
    double d = 0;
    int64_t l = 0;
    AParcel_writeString(p, "h\303\251llo, binder", 14); AParcel_writeInt32Array(p, v, 3); AParcel_writeDouble(p, 1.25); AParcel_writeInt64(p, 1ll << 40);
    binder_status_t e = AIBinder_transact(b, ECHO_ALL, &p, &r, 0);
    AParcel_readString(r, &s, take_string); AParcel_readInt32Array(r, &i, take_ints); AParcel_readDouble(r, &d); AParcel_readInt64(r, &l);
    ok("strings, arrays and numbers", !e && s && !strcmp(s, "h\303\251llo, binder") && i.n == 3 && i.v[1] == -2 && d == 2.5 && l == -(1ll << 40));
    AParcel_delete(r);
    ok("the service knows who calls", int_of(b, WHO, 0) == 1 && int_of(b, WHO, 1) == getpid() && int_of(b, WHO, 2) == 100);
    int f = (int)memfd_create("f", 0);
    char text[64] = "";
    p = prepare(b);
    AParcel_writeParcelFileDescriptor(p, f);
    e = AIBinder_transact(b, WRITE_FILE, &p, &r, 0);
    ok("it writes into our file", !e && pread(f, text, 64, 0) == 22 && !strcmp(text, "written by the service"));
    AParcel_delete(r);
    AIBinder *mine = AIBinder_new(cls, (void *)7l);
    p = prepare(b);
    AParcel_writeStrongBinder(p, mine);
    int32_t n[3] = {0};
    e = AIBinder_transact(b, CALL_BACK, &p, &r, 0);
    for (int k = 0; k < 3; k++) AParcel_readInt32(r, &n[k]);
    ok("it calls us back during our call", !e && n[1] == 7 && n[2] == 1);
    AParcel_delete(r);
    AIBinder_decStrong(mine);
    for (int k = 0; k < 500 && !atomic_load(&shared[1]); k++) usleep(1000);
    ok("our object goes when nobody needs it", atomic_load(&shared[1]) == 1);
    AIBinder *made = NULL, *again = NULL;
    p = prepare(b);
    e = AIBinder_transact(b, MAKE, &p, &r, 0);
    AParcel_readStrongBinder(r, &made);
    AParcel_delete(r);
    ok("it makes us a new object", !e && made && AIBinder_associateClass(made, cls) && int_of(made, WHO, 2) == 101);
    p = prepare(made);
    AIBinder_transact(made, MAKE, &p, &r, 0);
    AParcel_readStrongBinder(r, &again);
    AParcel_delete(r);
    AIBinder_associateClass(again, cls);
    ok("and that one another", int_of(again, WHO, 2) == 102);
    AIBinder_decStrong(made); AIBinder_decStrong(again);
    for (int k = 0; k < 500 && atomic_load(&shared[1]) < 3; k++) usleep(1000);
    ok("both go when we let go", atomic_load(&shared[1]) == 3);
    AStatus *st = NULL;
    p = prepare(b);
    AIBinder_transact(b, FAIL, &p, &r, 0);
    AParcel_readStatusHeader(r, &st);
    ok("an error with a message", AStatus_getExceptionCode(st) == EX_SERVICE_SPECIFIC && AStatus_getServiceSpecificError(st) == 42 && !strcmp(AStatus_getMessage(st), "on purpose"));
    AStatus_delete(st);
    AParcel_delete(r);
    p = prepare(b);
    printf("a call it doesn't know: %d\n", AIBinder_transact(b, 99, &p, &r, 0));
    for (int k = 0; k < 500; k++) { p = prepare(b); AIBinder_transact(b, NOTE, &p, &r, FLAG_ONEWAY); AParcel_delete(r); }
    for (int k = 0; k < 2000 && atomic_load(&shared[2]) < 500; k++) usleep(1000);
    ok("500 calls that don't wait", atomic_load(&shared[2]) == 500);
    static int8_t big[400 << 10];
    int64_t sum = 0, got = 0;
    struct bytes y = {0};
    for (size_t k = 0; k < sizeof big; k++) sum += big[k] = (int8_t)(k * 7);
    p = prepare(b);
    AParcel_writeByteArray(p, big, sizeof big);
    e = AIBinder_transact(b, SUM, &p, &r, 0);
    AParcel_readInt64(r, &got); AParcel_readByteArray(r, &y, take_bytes);
    ok("400 KB each way", !e && got == sum && y.n == sizeof big && !memcmp(y.v, big, sizeof big));
    AParcel_delete(r);
    double big0 = now();
    for (int k = 0; k < 200; k++) {
        p = prepare(b);
        AParcel_writeByteArray(p, big, sizeof big);
        AIBinder_transact(b, SUM, &p, &r, 0);
        AParcel_delete(r);
    }
    fprintf(stderr, "400 KB there and back: %.0f us\n", (now() - big0) / 200);
    ftruncate(f, 0);
    lseek(f, 0, SEEK_SET);
    memset(text, 0, sizeof text);
    const char *args[] = {"--all"};
    e = AIBinder_dump(b, f, args, 1);
    pread(f, text, 63, 0);
    printf("dump: %d %s", e, text);
    pthread_t t[8];
    double t0 = now();
    int good = 1;
    for (int k = 0; k < 8; k++) pthread_create(&t[k], NULL, slow, b);
    for (int k = 0; k < 8; k++) { void *x; pthread_join(t[k], &x); good &= x == (void *)1; }
    ok("eight slow calls side by side", good && now() - t0 < 200000);
    long bad = 0;
    for (int k = 0; k < 4; k++) pthread_create(&t[k], NULL, crowd, b);
    for (int k = 0; k < 4; k++) { void *x; pthread_join(t[k], &x); bad += (long)x; }
    ok("1,200 calls from four threads", !bad);
    t0 = now();
    for (int k = 0; k < 5000; k++) AIBinder_ping(b);
    fprintf(stderr, "ping through the library: %.1f us\n", (now() - t0) / 5000);
    atomic_int deaths = 0;
    AIBinder_DeathRecipient *dr = AIBinder_DeathRecipient_new(on_death);
    ok("watch for its death", AIBinder_linkToDeath(b, dr, &deaths) == STATUS_OK && !deaths);
    p = prepare(b);
    printf("it dies during a call: %d\n", AIBinder_transact(b, DIE, &p, &r, 0));
    for (int k = 0; k < 2000 && !deaths; k++) usleep(1000);
    ok("and we are told", deaths == 1 && !AIBinder_isAlive(b));
    printf("a call after that: %d\n", AIBinder_ping(b));
    for (int k = 0; k < 500 && check_service(name); k++) usleep(1000);
    ok("servicemanager has forgotten it", !check_service(name));
    return 0;
}

int main(int argc, char **argv) {
    void *lib = dlopen("libbinder_ndk.so", RTLD_NOW);
    if (!lib) { printf("%s\n", dlerror()); return 1; }
    add_service = (binder_status_t(*)(AIBinder *, const char *))dlsym(lib, "AServiceManager_addService");
    check_service = (AIBinder * (*)(const char *)) dlsym(lib, "AServiceManager_checkService");
    set_threads = (void (*)(uint32_t))dlsym(lib, "ABinderProcess_setThreadPoolMaxThreadCount");
    start_pool = (void (*)(void))dlsym(lib, "ABinderProcess_startThreadPool");
    join_pool = (void (*)(void))dlsym(lib, "ABinderProcess_joinThreadPool");
    if (!add_service || !check_service || !set_threads || !start_pool || !join_pool) { printf("the library lacks something\n"); return 1; }
    cls = AIBinder_Class_define("dce.test.IEcho", on_create, on_destroy, on_call);
    shared = mmap(NULL, 4096, PROT_READ | PROT_WRITE, MAP_SHARED | MAP_ANONYMOUS, -1, 0);
    if (argc > 1) return serve();  // stay, for other programs to call
    pid_t s = fork();
    if (!s) _exit(serve());
    for (int i = 0; i < 5000 && !atomic_load(&shared[0]); i++) usleep(1000);
    int r = use();
    if (r) kill(s, SIGKILL);
    waitpid(s, NULL, 0);
    return r;
}
