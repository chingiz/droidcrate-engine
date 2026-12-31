// Crossing between Android's code and ours.
//
// A patched `svc #0` jumps to its own stub, which saves x16 and x30 on Android's stack and calls
// dce_entry (through a small island) with x30 pointing back into the stub. Linux keeps every
// register except x0 across a system call, so we do too.
#include "engine.h"

.text
.p2align 4
.globl _dce_entry, _dce_entry_end, _dce_resume, _dce_resume_end, _dce_recheck, _dce_fault, _dce_full, _dce_enter

_dce_entry:
    mrs x16, tpidrro_el0
    ldr x16, [x16, #(KEY_THREAD * 8)]
    stp x0, x1, [x16, #0]
    stp x2, x3, [x16, #16]
    stp x4, x5, [x16, #32]
    stp x6, x7, [x16, #48]
    stp x8, x9, [x16, #64]
    stp x10, x11, [x16, #80]
    stp x12, x13, [x16, #96]
    stp x14, x15, [x16, #112]
    stp x17, x18, [x16, #REG_X17]
    str x19, [x16, #152]
    stp x20, x21, [x16, #160]
    stp x22, x23, [x16, #176]
    stp x24, x25, [x16, #192]
    stp x26, x27, [x16, #208]
    stp x28, x29, [x16, #224]
    ldp x0, x1, [sp]                    // x16 and x30 as Android had them
    str x0, [x16, #128]
    str x1, [x16, #REG_X30]
    add x0, sp, #16
    str x0, [x16, #REG_SP]
    str x30, [x16, #T_STUB]
    mrs x0, nzcv
    str x0, [x16, #REG_NZCV]
    mrs x0, fpsr
    mrs x1, fpcr
    str w0, [x16, #REG_FPSR]
    str w1, [x16, #(REG_FPSR + 4)]
    cbz x1, 1f
    msr fpcr, xzr
1:  add x0, x16, #REG_V
    stp q0, q1, [x0, #0]
    stp q2, q3, [x0, #32]
    stp q4, q5, [x0, #64]
    stp q6, q7, [x0, #96]
    stp q8, q9, [x0, #128]
    stp q10, q11, [x0, #160]
    stp q12, q13, [x0, #192]
    stp q14, q15, [x0, #224]
    stp q16, q17, [x0, #256]
    stp q18, q19, [x0, #288]
    stp q20, q21, [x0, #320]
    stp q22, q23, [x0, #352]
    stp q24, q25, [x0, #384]
    stp q26, q27, [x0, #416]
    stp q28, q29, [x0, #448]
    stp q30, q31, [x0, #480]
    ldr x0, [x16, #T_HOST_SP]
    mov w1, #1
    str w1, [x16, #T_IN_HOST]
    mov sp, x0
    mov x29, xzr
    mov x19, x16
    mov x0, x16
    bl _dce_syscall
    b _dce_resume

// A signal arrived while we were on our way back: look again before leaving.
_dce_recheck:
    mov w1, #1
    str w1, [x19, #T_IN_HOST]
    mov x0, x19
    bl _dce_check_signals
    b _dce_resume

// Android passed a bad pointer and our code tripped over it: the call returns EFAULT.
_dce_fault:
    mov x0, x19
    bl _dce_syscall_fault
    b _dce_resume
_dce_entry_end:                         // up to here, a second signal finds us still in the call

_dce_enter:
    mov x19, x0
    mov x1, sp
    str x1, [x0, #T_HOST_SP]
    // falls through

// Back to Android; x19 is the thread. Only reads the saved registers, so it can be restarted.
_dce_resume:
    mov x16, x19
    str wzr, [x16, #T_IN_HOST]
    ldr x0, [x16, #T_PENDING]           // one that came after the last look, and before the line above
    cbnz x0, 4f
3:  ldr w0, [x16, #T_FULL]
    cbnz w0, _dce_full
    add x0, x16, #REG_V
    ldp q0, q1, [x0, #0]
    ldp q2, q3, [x0, #32]
    ldp q4, q5, [x0, #64]
    ldp q6, q7, [x0, #96]
    ldp q8, q9, [x0, #128]
    ldp q10, q11, [x0, #160]
    ldp q12, q13, [x0, #192]
    ldp q14, q15, [x0, #224]
    ldp q16, q17, [x0, #256]
    ldp q18, q19, [x0, #288]
    ldp q20, q21, [x0, #320]
    ldp q22, q23, [x0, #352]
    ldp q24, q25, [x0, #384]
    ldp q26, q27, [x0, #416]
    ldp q28, q29, [x0, #448]
    ldp q30, q31, [x0, #480]
    ldr w0, [x16, #REG_FPSR]
    ldr w1, [x16, #(REG_FPSR + 4)]
    msr fpsr, x0
    msr fpcr, x1
    ldr x0, [x16, #REG_NZCV]
    msr nzcv, x0
    ldr x1, [x16, #REG_SP]
    ldr x30, [x16, #T_STUB]
    cbz x30, 1f
    ldr x2, [x16, #128]                 // the stub reloads x16 and x30 from the stack
    ldr x3, [x16, #REG_X30]
    stp x2, x3, [x1, #-16]!
1:  mov sp, x1
    ldp x0, x1, [x16, #0]
    ldp x2, x3, [x16, #16]
    ldp x4, x5, [x16, #32]
    ldp x6, x7, [x16, #48]
    ldp x8, x9, [x16, #64]
    ldp x10, x11, [x16, #80]
    ldp x12, x13, [x16, #96]
    ldp x14, x15, [x16, #112]
    ldp x17, x18, [x16, #REG_X17]
    ldr x19, [x16, #152]
    ldp x20, x21, [x16, #160]
    ldp x22, x23, [x16, #176]
    ldp x24, x25, [x16, #192]
    ldp x26, x27, [x16, #208]
    ldp x28, x29, [x16, #224]
    cbz x30, 2f
    ret
2:  ldr x30, [x16, #REG_X30]
    ldr x16, [x16, #REG_PC]             // a new program or a signal handler: x16 is free
    br x16
4:  ldr x1, [x16, #T_MASK]              // blocked ones stay there. (macOS keeps those below 32 itself.)
    and x1, x1, #0xffffffff80000000
    bics x0, x0, x1
    b.eq 3b
    b _dce_recheck
// Returning from a signal handler needs every register, x16 included. Only the kernel can do
// that, so trap: our SIGTRAP handler puts the registers in place.
_dce_full:
    brk #0xdce
_dce_resume_end:
