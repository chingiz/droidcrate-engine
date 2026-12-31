// What depends on the size of a page: the answers are the same for each size, because all is counted in pages.
#include <errno.h>
#include <fcntl.h>
#include <pthread.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/auxv.h>
#include <sys/mman.h>
#include <unistd.h>

static void say(const char *what, long r) { printf("%s: %s\n", what, r == -1 ? strerror(errno) : "ok"); }

// Android's linker replaces parts of a table like this while other threads read it
static volatile char *table;
static volatile long emptied, reads;
static volatile int over;
static void *reader(void *page) {
    for (long i = 0; !over; i = (i + 64) % (3 * (long)page), reads++) if (!table[i]) emptied++;
    return NULL;
}

// Compilers like Android 7's switch all of their code to "write" for a moment, while other threads run it
static void *runner(void *code) {
    for (; !over; reads++) if (((int (*)(int))code)(41) != 42) emptied++;
    return NULL;
}

int main(int argc, char **argv) {
    long page = sysconf(_SC_PAGESIZE), half = page / 2;
    printf("the size that was asked for: %s\n", page == atol(argv[1]) * 1024 && getauxval(AT_PAGESZ) == page ? "yes" : "no");
    char *m = mmap(0, 8 * page, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
    memset(m, 7, 8 * page);
    say("map at half a page", (long)mmap(m + half, page, PROT_READ, MAP_PRIVATE | MAP_ANONYMOUS | MAP_FIXED, -1, 0));
    say("map at a page", (long)mmap(m + page, page, PROT_READ, MAP_PRIVATE | MAP_ANONYMOUS | MAP_FIXED, -1, 0));
    printf("new memory is empty, its neighbours stay: %d %d %d\n", m[page - 1], m[page], m[2 * page]);
    int f = open(argv[0], O_RDONLY);
    say("a file from half a page on", (long)mmap(0, page, PROT_READ, MAP_PRIVATE, f, half));
    char *p = mmap(0, page, PROT_READ, MAP_PRIVATE, f, 0);
    say("a file from its start", (long)p);
    printf("the file is there: %.3s\n", p + 1);
    say("protect half a page in", mprotect(m + half, page, PROT_READ));
    say("protect half a page", mprotect(m + 3 * page, half, PROT_READ));
    say("unmap half a page in", munmap(m + half, page));
    say("unmap half a page", munmap(m + 5 * page, half));
    unsigned char in[8];
    say("which are there", mincore(m, 3 * page, in));
    say("which are there, up to a hole", mincore(m + 4 * page, 2 * page, in));
    say("which are there, from half a page on", mincore(m + half, page, in));
    say("empty it", madvise(m + 6 * page, page, MADV_DONTNEED));
    printf("empty, and the next one not: %d %d\n", m[6 * page], m[7 * page]);
    say("empty half a page in", madvise(m + half, page, MADV_DONTNEED));
    say("move half a page in", (long)mremap(m + half, page, 2 * page, MREMAP_MAYMOVE));
    p = mremap(m + 7 * page, page, 3 * page, MREMAP_MAYMOVE);
    say("grow", (long)p);
    printf("grown: %d %d\n", p[page - 1], p[page]);
    table = mmap(0, 3 * page, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
    memset((char *)table, 9, 3 * page); mprotect((char *)table, 3 * page, PROT_READ);
    pthread_t t; pthread_create(&t, NULL, reader, (void *)page);
    long bad = 0;
    for (int i = 0; i < 3000; i++) {
        char *n = mmap(0, page, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0), v = 1 + i % 100, *to = (char *)table + i % 3 * page;
        memset(n, v, page); mprotect(n, page, PROT_READ);
        if (mremap(n, page, page, MREMAP_MAYMOVE | MREMAP_FIXED, to) != to || to[0] != v || to[page - 1] != v) bad++;
    }
    over = 1; pthread_join(t, NULL);
    printf("replaced %ld times wrongly, and read as empty meanwhile: %s\n", bad, emptied ? "yes" : "no");
    uint32_t *code = mmap(0, 4 * page, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
    code[0] = 0x11000400; code[1] = 0xd65f03c0;  // add w0, w0, #1; ret
    __builtin___clear_cache((char *)code, (char *)(code + 2));
    mprotect(code, 4 * page, PROT_READ | PROT_EXEC);
    over = 0; emptied = 0; bad = 0;
    pthread_t r[3]; for (int i = 0; i < 3; i++) pthread_create(&r[i], NULL, runner, code);
    for (int i = 0; i < 20000; i++) {
        bad += mprotect(code, 4 * page, PROT_READ | PROT_WRITE | PROT_EXEC) != 0;
        code[page / 4 + i % 64] = 0xd65f03c0;
        bad += mprotect(code, 4 * page, PROT_READ | PROT_EXEC) != 0;
    }
    over = 1; for (int i = 0; i < 3; i++) pthread_join(r[i], NULL);
    printf("code that runs while others may write next to it: %ld %ld\n", bad, emptied);
    unsigned long total, resident; FILE *s = fopen("/proc/self/statm", "r");
    printf("statm: %s\n", fscanf(s, "%lu %lu", &total, &resident) == 2 && resident * page > (1 << 20) && resident * page < (1 << 28) ? "plausible" : "wrong");
    return 0;
}
