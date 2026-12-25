// The parts of the ELF format we read.
#pragma once
#include <stdbool.h>
#include <stdint.h>
#include <string.h>

struct ehdr { uint8_t ident[16]; uint16_t type, machine; uint32_t version; uint64_t entry, phoff, shoff; uint32_t flags; uint16_t ehsize, phentsize, phnum, shentsize, shnum, shstrndx; };
struct phdr { uint32_t type, flags; uint64_t offset, vaddr, paddr, filesz, memsz, align; };
struct shdr { uint32_t name, type; uint64_t flags, addr, offset, size; uint32_t link, info; uint64_t align, entsize; };
struct sym { uint32_t name; uint8_t info, other; uint16_t shndx; uint64_t value, size; };
#define PT_LOAD 1
#define PT_INTERP 3
#define PT_PHDR 6
#define SHT_SYMTAB 2
#define SHT_DYNSYM 11

static inline bool elf_is_arm64(const struct ehdr *h) {
    return !memcmp(h->ident, "\177ELF\2\1", 6) && h->machine == 183 && (h->type == 2 || h->type == 3) && h->phentsize == sizeof(struct phdr);
}
