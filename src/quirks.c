// Functions in Android's own files that can't work on this system, replaced by a fixed answer.
#include <compression.h>
#include <fcntl.h>
#include <stdatomic.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <sys/param.h>
#include <sys/stat.h>
#include "elf.h"
#include "world.h"

static const struct { const char *file, *symbol; uint32_t answer; int first, last; } quirks[] = {    // for Android `first` to `last`; 0: all
    // The linker moves each library by a random number of 4 KB steps, but Mac pages are 16 KB.
    // macOS has already randomized the address.
    {"linker64", "__dl_arc4random_uniform", 0, 0, 0},
    // BoringSSL hashes its own code at startup and stops the program if it changed. We change it.
    {"libcrypto.so", "BORINGSSL_integrity_test", 1, 33, 0},
    {"stable_cronet_libcrypto.so", "BORINGSSL_integrity_test", 1, 36, 0},  // the same, in Android 16's Cronet
    {"libcrypto.so", "check_test", 1, 29, 32},  // Android 10 to 12 do it in one function with other tests, but compare here
};
#define KNOWN (sizeof world->quirks / sizeof *world->quirks)

// Address of a function, or 0. Most names are only in a compressed table that Android keeps for its crash reports.
static uint64_t address(const char *file, uint64_t size, const char *symbol) {
    const struct ehdr *h = (const void *)file;
    const struct shdr *sh = (const void *)(file + h->shoff);
    if (size < sizeof *h || !elf_is_arm64(h) || h->shoff + h->shnum * sizeof *sh > size || h->shstrndx >= h->shnum) return 0;
    const char *section_names = file + sh[h->shstrndx].offset;
    for (int i = 0; i < h->shnum; i++) {
        if (!strcmp(section_names + sh[i].name, ".gnu_debugdata")) {
            for (size_t room = sh[i].size * 8; room < 1ul << 30; room *= 2) {
                uint8_t *more = malloc(room);
                size_t n = compression_decode_buffer(more, room, (const uint8_t *)file + sh[i].offset, sh[i].size, NULL, COMPRESSION_LZMA);
                uint64_t found = n && n < room ? address((char *)more, n, symbol) : 0;
                free(more);
                if (n < room) { if (found) return found; break; }
            }
        }
        if ((sh[i].type != SHT_SYMTAB && sh[i].type != SHT_DYNSYM) || sh[i].link >= h->shnum) continue;
        const struct sym *syms = (const void *)(file + sh[i].offset);
        const char *names = file + sh[sh[i].link].offset;
        for (size_t k = 0; k < sh[i].size / sizeof *syms; k++)
            if (syms[k].value && !strcmp(names + syms[k].name, symbol)) return syms[k].value;
    }
    return 0;
}
// Its offset in the file
static uint64_t find(const char *file, uint64_t size, const char *symbol) {
    uint64_t at = address(file, size, symbol);
    const struct ehdr *h = (const void *)file;
    const struct phdr *ph = (const void *)(file + h->phoff);
    for (int p = 0; at && p < h->phnum; p++)
        if (ph[p].type == PT_LOAD && at >= ph[p].vaddr && at < ph[p].vaddr + ph[p].filesz) return at - ph[p].vaddr + ph[p].offset;
    return 0;
}

void quirks_apply(int fd, char *code, uint64_t off, uint64_t len) {
    char path[MAXPATHLEN];
    if (fcntl(fd, F_GETPATH, path) < 0) return;
    const char *name = strrchr(path, '/') + 1;
    for (size_t i = 0; i < sizeof quirks / sizeof *quirks; i++) {
        if (strcmp(name, quirks[i].file) || world->api < quirks[i].first || (quirks[i].last && world->api > quirks[i].last)) continue;
        struct stat st;
        if (fstat(fd, &st) < 0) return;
        // Android has several libraries of that name, and not all are the same
        uint64_t which = ((st.st_ino * 1099511628211ull) ^ (uint64_t)st.st_size ^ (uint64_t)st.st_mtimespec.tv_sec ^ (uint64_t)i << 56) | 1, at = 0;
        size_t k = 0;
        for (uint64_t is; k < KNOWN && (is = world->quirks[k].file); k++)
            if (is == which) { at = world->quirks[k].at; break; }  // 0: somebody is about to write it down
        if (!at) {
            char *file = mmap(NULL, (size_t)st.st_size, PROT_READ, MAP_PRIVATE, fd, 0);
            if (file == MAP_FAILED) return;
            at = find(file, (uint64_t)st.st_size, quirks[i].symbol);
            munmap(file, (size_t)st.st_size);
            uint64_t none = 0;
            for (; at && k < KNOWN; k++, none = 0) {
                if (!atomic_compare_exchange_strong(&world->quirks[k].file, &none, which) && none != which) continue;
                world->quirks[k].at = at;
                break;
            }
        }
        if (!at) note("%s: no %s to replace", path, quirks[i].symbol);
        if (at < off || at + 8 > off + len) continue;
        uint32_t *f = (uint32_t *)(code + (at - off));
        f[0] = 0x52800000 | quirks[i].answer << 5;  // mov w0, #answer
        f[1] = 0xd65f03c0;                          // ret
    }
}
