// Binder: what Android's programs see, and what our processes say to the broker.
#pragma once
#include <mach/mach.h>
#include <stdbool.h>
#include <stdint.h>

// ---- Android's side: numbers and structures of the binder device ---------------------------

#define L_IO(dir, type, nr, size) ((uint32_t)(dir) << 30 | (uint32_t)(size) << 16 | (uint32_t)(type) << 8 | (nr))
#define ARG_SIZE(c) ((c) >> 16 & 0x3fff)

struct txn_data {
    union { uint32_t handle; uint64_t ptr; } target;
    uint64_t cookie;
    uint32_t code, flags;
    int32_t sender_pid;
    uint32_t sender_euid;
    uint64_t data_size, offsets_size, buffer, offsets;
};
_Static_assert(sizeof(struct txn_data) == 64, "txn_data");
struct write_read { uint64_t write_size, write_consumed, write_buffer, read_size, read_consumed, read_buffer; };

#define BC(nr, size) L_IO((size) ? 1 : 0, 'c', nr, size)
#define BR(nr, size) L_IO((size) ? 2 : 0, 'r', nr, size)
enum {
    BC_TRANSACTION = BC(0, 64), BC_REPLY = BC(1, 64), BC_FREE_BUFFER = BC(3, 8), BC_INCREFS = BC(4, 4), BC_ACQUIRE = BC(5, 4),
    BC_RELEASE = BC(6, 4), BC_DECREFS = BC(7, 4), BC_INCREFS_DONE = BC(8, 16), BC_ACQUIRE_DONE = BC(9, 16), BC_REGISTER_LOOPER = BC(11, 0),
    BC_ENTER_LOOPER = BC(12, 0), BC_EXIT_LOOPER = BC(13, 0), BC_REQUEST_DEATH = BC(14, 12), BC_CLEAR_DEATH = BC(15, 12),
    BC_DEAD_BINDER_DONE = BC(16, 8), BC_TRANSACTION_SG = BC(17, 72), BC_REPLY_SG = BC(18, 72),
};
enum {
    BR_OK = BR(1, 0), BR_TRANSACTION_SEC = (int)BR(2, 72), BR_TRANSACTION = (int)BR(2, 64), BR_REPLY = (int)BR(3, 64), BR_DEAD_REPLY = BR(5, 0),
    BR_COMPLETE = BR(6, 0), BR_INCREFS = (int)BR(7, 16), BR_ACQUIRE = (int)BR(8, 16), BR_RELEASE = (int)BR(9, 16), BR_DECREFS = (int)BR(10, 16),
    BR_NOOP = BR(12, 0), BR_SPAWN_LOOPER = BR(13, 0), BR_DEAD_BINDER = (int)BR(15, 8), BR_CLEAR_DEATH_DONE = (int)BR(16, 8), BR_FAILED_REPLY = BR(17, 0),
};
#define BINDER_WRITE_READ 0xc0306201u
#define BINDER_SET_MAX_THREADS 0x40046205u
#define BINDER_SET_CONTEXT_MGR 0x40046207u
#define BINDER_THREAD_EXIT 0x40046208u
#define BINDER_VERSION 0xc0046209u
#define BINDER_NODE_DEBUG_INFO 0xc018620bu
#define BINDER_NODE_INFO_FOR_REF 0xc018620cu
#define BINDER_SET_CONTEXT_MGR_EXT 0x4018620du
#define BINDER_ONEWAY_SPAM 0x40046210u
#define BINDER_EXTENDED_ERROR 0xc00c6211u

#define TF_ONE_WAY 1u
#define TF_ACCEPT_FDS 16u
#define TF_CLEAR_BUF 32u
#define NODE_ACCEPTS_FDS 0x100u
#define NODE_WANTS_CONTEXT 0x1000u

// Objects inside a message's data
#define OBJ(a, b, c) ((uint32_t)(a) << 24 | (uint32_t)(b) << 16 | (uint32_t)(c) << 8 | 0x85)
#define OBJ_BINDER OBJ('s', 'b', '*')
#define OBJ_WEAK_BINDER OBJ('w', 'b', '*')
#define OBJ_HANDLE OBJ('s', 'h', '*')
#define OBJ_WEAK_HANDLE OBJ('w', 'h', '*')
#define OBJ_FD OBJ('f', 'd', '*')
#define OBJ_FD_ARRAY OBJ('f', 'd', 'a')
#define OBJ_PTR OBJ('p', 't', '*')
#define OBJECT __attribute__((packed, aligned(4)))  // they can start at any multiple of 4
struct obj { uint32_t type, flags; union { uint64_t ptr; uint32_t handle; } OBJECT; uint64_t cookie; } OBJECT;
struct obj_ptr { uint32_t type, flags; uint64_t buffer, length, parent, parent_offset; } OBJECT;
struct obj_fds { uint32_t type, pad; uint64_t count, parent, parent_offset; } OBJECT;
static inline uint32_t obj_size(uint32_t type) {
    return type == OBJ_PTR ? sizeof(struct obj_ptr) : type == OBJ_FD_ARRAY ? sizeof(struct obj_fds)
        : type == OBJ_BINDER || type == OBJ_WEAK_BINDER || type == OBJ_HANDLE || type == OBJ_WEAK_HANDLE || type == OBJ_FD ? sizeof(struct obj) : 0;
}
#define UP8(x) (((x) + 7) & ~7ull)

// ---- our side: messages between a process and the broker -----------------------------------
//
// A message is: Mach header, descriptors (open files as ports, then maybe one block of memory), then
// one of the structures below, then bytes. Every request that expects an answer names a reply port.

enum { B_OPEN = 1, B_MAP, B_RW, B_CANCEL, B_CONTROL, B_POLL, B_CLOSE, B_HOLD, B_GOT, B_ANSWER, B_POKE };

struct request {
    uint32_t op, proc;
    int32_t tid;
    uint32_t euid, pid;
    uint32_t cmd;               // B_CONTROL: the ioctl; B_OPEN: which device
    uint32_t write_size, read_size, no_wait;
    uint32_t bytes;             // following this structure, or in the block of memory
    uint64_t addr, size;        // B_MAP; B_HOLD, B_GOT: which socket
    uint8_t arg[24];            // B_CONTROL
};
// B_RW's bytes: the commands (rounded up to 8), then for each transaction among them this and its contents
struct payload { uint32_t bytes, ports; };  // data, offsets, pieces: each rounded up to 8

struct answer {
    uint32_t op;
    int32_t result;             // 0 or a negative Linux error
    uint32_t consumed, bytes, files, epoch, more;
    uint32_t proc;
    uint8_t arg[24];
};
struct file_slot { uint32_t offset, owned; };  // where in the mapped buffer the number goes

#define MAX_PORTS 256
#define MSG_INLINE (48u << 10)                     // more than this travels as a block of memory
#define MSG_ROOM (MSG_INLINE + (16u << 10))
struct msg { mach_msg_header_t h; mach_msg_body_t body; } __attribute__((packed, aligned(4)));

// Where the bytes after the descriptors start
static inline char *msg_rest(struct msg *m) {
    char *p = (char *)(m + 1);
    uint32_t n = m->h.msgh_bits & MACH_MSGH_BITS_COMPLEX ? m->body.msgh_descriptor_count : 0;
    for (; n; n--) p += ((mach_msg_type_descriptor_t *)p)->type == MACH_MSG_OOL_DESCRIPTOR ? sizeof(mach_msg_ool_descriptor_t) : sizeof(mach_msg_port_descriptor_t);
    return (char *)UP8((uint64_t)p);
}
// Prepare a message with these ports (and memory); returns where the bytes go
static inline char *msg_make(struct msg *m, const mach_port_t *ports, uint32_t n, int right, void *memory, uint32_t size) {
    char *p = (char *)(m + 1);
    for (uint32_t i = 0; i < n; i++, p += sizeof(mach_msg_port_descriptor_t))
        *(mach_msg_port_descriptor_t *)p = (mach_msg_port_descriptor_t){.name = ports[i], .disposition = (mach_msg_type_name_t)(ports[i] ? right : MACH_MSG_TYPE_COPY_SEND), .type = MACH_MSG_PORT_DESCRIPTOR};
    if (memory) {
        *(mach_msg_ool_descriptor_t *)p = (mach_msg_ool_descriptor_t){.address = memory, .size = size, .copy = MACH_MSG_VIRTUAL_COPY, .deallocate = true, .type = MACH_MSG_OOL_DESCRIPTOR};
        p += sizeof(mach_msg_ool_descriptor_t);
        n++;
    }
    m->body.msgh_descriptor_count = n;
    m->h.msgh_bits = n ? MACH_MSGH_BITS_COMPLEX : 0;
    return (char *)UP8((uint64_t)p);
}

void broker_name(char out[64]);
_Noreturn void broker_main(bool foreground);
