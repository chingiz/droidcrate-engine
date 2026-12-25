// Puts an Android program and its linker in memory the way the Linux kernel would.
#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <sys/stat.h>
#include <unistd.h>
#include "elf.h"
#include "world.h"

struct image { uint64_t base, entry, phdrs; int phnum; char interp[256]; };
SYS(mmap);

static int load(const char *host, struct image *im) {
    struct ehdr h;
    struct phdr ph[32];
    int fd = open(host, O_RDONLY | O_CLOEXEC), r = -8;
    if (fd < 0) return -errno_to_linux(errno);
    if (pread(fd, &h, sizeof h, 0) != sizeof h || !elf_is_arm64(&h) || h.phnum > 32) goto out;
    size_t n = h.phnum * sizeof *ph;
    if (pread(fd, ph, n, (off_t)h.phoff) != (ssize_t)n) goto out;
    if (h.type == 2) { note("%s: needs a fixed address, which isn't supported", host); goto out; }
    uint64_t lo = ~0ull, hi = 0;
    for (int i = 0; i < h.phnum; i++) {
        if (ph[i].type == PT_INTERP && ph[i].filesz < sizeof im->interp) pread(fd, im->interp, ph[i].filesz, (off_t)ph[i].offset);
        if (ph[i].type != PT_LOAD) continue;
        if ((ph[i].vaddr - ph[i].offset) % PAGE) { note("%s: built for 4 KB pages", host); goto out; }
        if (PAGE_DOWN(ph[i].vaddr) < lo) lo = PAGE_DOWN(ph[i].vaddr);
        if (PAGE_UP(ph[i].vaddr + ph[i].memsz) > hi) hi = PAGE_UP(ph[i].vaddr + ph[i].memsz);
    }
    r = -12;
    long at = sys_mmap(NULL, 0, hi - lo, 0, 0x22, ~0ull, 0);
    if (at < 0) goto out;
    im->base = (uint64_t)at - lo;
    for (int i = 0; i < h.phnum; i++) {
        struct phdr *p = &ph[i];
        if (p->type == PT_PHDR) im->phdrs = im->base + p->vaddr;
        if (p->type != PT_LOAD) continue;
        uint64_t start = im->base + PAGE_DOWN(p->vaddr), file_end = im->base + p->vaddr + p->filesz, end = im->base + p->vaddr + p->memsz;
        uint64_t prot = (p->flags & 4 ? 1 : 0) | (p->flags & 2 ? 2 : 0) | (p->flags & 1 ? 4 : 0);
        if (p->filesz) {
            long at_ = sys_mmap(NULL, start, file_end - start, prot, 0x12, (uint64_t)fd, PAGE_DOWN(p->offset));
            if (at_ < 0) { r = (int)at_; note("%s: can't map %#llx-%#llx (%d)", host, start, file_end, r); goto out; }
        }
        if (end > file_end && prot & 2) {
            uint64_t page = p->filesz ? PAGE_UP(file_end) : start;
            if (p->filesz) memset((void *)file_end, 0, page - file_end);
            if (end > page && mmap((void *)page, PAGE_UP(end) - page, PROT_READ | PROT_WRITE, MAP_FIXED | MAP_PRIVATE | MAP_ANON, -1, 0) == MAP_FAILED) goto out;
        }
    }
    im->entry = im->base + h.entry;
    im->phnum = h.phnum;
    if (!im->phdrs) im->phdrs = im->base + h.phoff;
    r = 0;
out:
    close(fd);
    return r;
}

// What the CPU can do, minus what macOS doesn't let programs use (reading CPU ids, pointer signing)
#define HWCAP 0x2fb3f7fful
#define HWCAP2 0x6181ul

int program_load(const char *path, char **argv, char **envp, struct regs *r) {
    char host[1024], linker[1024];
    struct image prog = {0}, ld = {0};
    int e = path_host(-100, path, 0, host);
    if (e < 0) return e;
    path_guest(host, opt.exe);
    strlcpy(me->exe, opt.exe, sizeof me->exe);
    if (*world->trace_name) me->trace = strstr(opt.exe, world->trace_name) != NULL;
    if ((e = load(host, &prog)) < 0) return e;
    if (*prog.interp && ((e = path_host(-100, prog.interp, 0, linker)) < 0 || (e = load(linker, &ld)) < 0)) return e;

    size_t size = 8 << 20;
    char *stack = mmap(NULL, size + PAGE, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANON, -1, 0);
    if (stack == MAP_FAILED) return -12;
    mprotect(stack, PAGE, PROT_NONE);
    char *top = stack + size + PAGE - 16;
    int argc = 0, envc = 0;
    while (argv[argc]) argc++;
    while (envp[envc]) envc++;
    #define PUSH(s) ({ size_t n_ = strlen(s) + 1; top -= n_; if (top < stack + size / 2) return -7; memcpy(top, s, n_); (uint64_t)top; })
    uint64_t execfn = PUSH(path);
    uint64_t *av = calloc((size_t)(argc + envc), 8), *ev = av + argc;
    for (int i = envc - 1; i >= 0; i--) ev[i] = PUSH(envp[i]);
    // The arguments are where /proc/PID/cmdline can see them, because Android names its processes by writing there.
    size_t args = 0;
    char *page = args_page();
    for (int i = 0; i < argc; i++) args += strlen(argv[i]) + 1;
    if (args <= ARGS_SIZE) {
        size_t at_ = 0;
        for (int i = 0; i < argc; i++) { size_t k = strlen(argv[i]) + 1; memmove(page + at_, argv[i], k); av[i] = (uint64_t)page + at_; at_ += k; }
    } else {
        for (int i = argc - 1; i >= 0; i--) av[i] = PUSH(argv[i]);
        memcpy(page, (char *)av[0], ARGS_SIZE);
    }
    me->args_len = (uint32_t)(args < ARGS_SIZE ? args : ARGS_SIZE);
    uint64_t platform = PUSH("aarch64");
    top = (char *)((uint64_t)top & ~15ull) - 16;
    arc4random_buf(top, 16);
    uint64_t aux[][2] = {{3, prog.phdrs}, {4, sizeof(struct phdr)}, {5, (uint64_t)prog.phnum}, {6, 4096}, {7, ld.base}, {8, 0}, {9, prog.entry},
        {11, 0}, {12, 0}, {13, 0}, {14, 0}, {15, platform}, {16, HWCAP}, {17, 100}, {23, 0}, {25, (uint64_t)top}, {26, HWCAP2}, {31, execfn}, {51, 4720}, {0, 0}};
    uint64_t *sp = (uint64_t *)top - (sizeof aux / 8 + (size_t)(argc + envc) + 3);
    sp = (uint64_t *)((uint64_t)sp & ~15ull);
    uint64_t *p = sp;
    *p++ = (uint64_t)argc;
    memcpy(p, av, (size_t)argc * 8); p += argc; *p++ = 0;
    memcpy(p, ev, (size_t)envc * 8); p += envc; *p++ = 0;
    memcpy(p, aux, sizeof aux);
    free(av);
    opt.stack = (uint64_t)stack + PAGE;
    opt.stack_end = (uint64_t)stack + size + PAGE;
    opt.stack_start = (uint64_t)sp;
    memset(r, 0, sizeof *r);
    r->sp = (uint64_t)sp;
    r->pc = *prog.interp ? ld.entry : prog.entry;
    return 0;
}

static bool is_run_as(const char *path) { const char *end = strrchr(path, '/'); return end && !strcmp(end, "/run-as"); }

// execve: start this engine again in the same process, with the new program.
long program_exec(const char *path, char **argv, char **envp) {
    char host[1024], line[256] = "", script[1024];
    char *extra[3] = {0};
    int extras = 0;
    int r = path_host(-100, path, 0, host);
    if (r < 0) return r;
    struct stat st;
    if (stat(host, &st) < 0) return err(-1);
    if (!S_ISREG(st.st_mode) || access(host, X_OK) < 0) return -13;
    int fd = open(host, O_RDONLY | O_CLOEXEC);
    if (fd < 0) return err(-1);
    ssize_t n = pread(fd, line, sizeof line - 1, 0);
    close(fd);
    if (n > 2 && !strncmp(line, "#!", 2)) {
        line[strcspn(line, "\n")] = 0;
        char *p = line + 2 + strspn(line + 2, " \t"), *arg = p + strcspn(p, " \t");
        if (*arg) { *arg++ = 0; arg += strspn(arg, " \t"); }
        extra[extras++] = p;
        if (*arg) extra[extras++] = arg;
        strlcpy(script, path, sizeof script);
        extra[extras++] = script;
        path = p;
        if ((r = path_host(-100, path, 0, host)) < 0) return r;
        if (access(host, X_OK) < 0) return err(-1);
    } else if (n < (ssize_t)sizeof(struct ehdr) || !elf_is_arm64((struct ehdr *)line)) {
        return -8;
    }
    int argc = 0;
    while (argv && argv[argc]) argc++;
    char **out = calloc((size_t)(argc + extras) + 6, sizeof *out);
    int k = 0;
    out[k++] = opt.engine;
    out[k++] = "--exec";
    out[k++] = opt.run;
    out[k++] = (char *)path;
    for (int i = 0; i < extras; i++) out[k++] = extra[i];
    for (int i = extras ? 1 : 0; i < argc; i++) out[k++] = argv[i];
    char *none[] = {NULL};
    // Android's image lets this program change its user, which files unpacked on a Mac don't remember. Android Studio
    // uses it to look into the apps that it debugs. What it starts doesn't have that right.
    uint64_t caps = me->caps;
    if (is_run_as(host)) me->caps |= 1 << 6 | 1 << 7;  // CAP_SETGID, CAP_SETUID
    else if (is_run_as(me->exe) && me->uid[1]) me->caps = 0;
    signals_before_exec();
    execve(opt.engine, out, envp ? envp : none);
    r = -errno_to_linux(errno);
    me->caps = caps;
    free(out);
    return r;
}
