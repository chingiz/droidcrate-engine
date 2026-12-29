// The end of a library's code, in one 16 KB page with its data: see tests/tail.c
    .hidden data
    .section tail, "ax", %progbits    // the linker puts it behind .text
before:
    mov x0, #77
    ret
    .balign 16384
#define F(name) .globl name; .hidden name; .type name, %function; name:
#define CALL .cfi_startproc; stp x29, x30, [sp, #-16]!; .cfi_def_cfa_offset 16; .cfi_offset 29, -16; .cfi_offset 30, -8; mov x29, sp
#define END ldp x29, x30, [sp], #16; .cfi_def_cfa_offset 0; .cfi_restore 29; .cfi_restore 30; ret; .cfi_endproc
F(t_plt)    CALL; bl getppid; END
F(t_out)    CALL; bl caller; F(t_out_back) END
F(t_blr)    CALL; blr x0; F(t_blr_back) END
F(t_blr30)  CALL; mov x30, x0; blr x30; F(t_blr30_back) END
F(t_jump)   b caller
F(t_libc)   b getppid
F(t_cbz)    cbz x0, before; mov x0, #5; ret
F(t_tbz)    tbz x0, #3, before; mov x0, #6; ret
F(t_ne)     cmp x0, #9; b.ne before; b 1f; mov x0, #0; 1: mov x0, #7; ret
F(t_adr)    adr x0, t_adr; ret
F(t_adrp)   adrp x0, data; add x0, x0, :lo12:data; ret
F(t_words)  ldr x0, 1f; ldr w1, 2f; ldrsw x2, 2f; prfm pldl1keep, 1f; add x0, x0, x1; add x0, x0, x2; ret
F(t_floats) mov x16, #3; mov x17, #4; ldr q2, 1f; ldr d1, 1f; ldr s0, 2f; fmov x0, d1; umov x1, v2.d[1]; fmov w2, s0; add x0, x0, x1; add x0, x0, x2; add x0, x0, x16; add x0, x0, x17; ret
    .balign 16
1:  .quad 0x1122334455667788, 0x0102030405060708
2:  .word 0x80000001, 0
F(t_table)  adr x1, 1f; ldrsw x2, [x1, x0, lsl #2]; add x1, x1, x2; br x1
1:  .word 2f - 1b, 3f - 1b
2:  mov x0, #20; ret
3:  mov x0, #30; ret
F(t_svc)    mov x8, #172; svc #0; ret
F(t_tls)    mrs x0, tpidr_el0; ret
F(t_fault)  mov x0, #16; F(t_fault_at) ldr x0, [x0]; mov x0, #88; ret
F(t_loop)   .cfi_startproc; stp x29, x30, [sp, #-32]!; stp x19, x20, [sp, #16]; mov x19, x0; mov x20, x1
1:  mov x0, #-1; bl labs; ldr x1, [x20]; add x1, x1, x0; str x1, [x20]; subs x19, x19, #1; b.ne 1b
    ldp x19, x20, [sp, #16]; ldp x29, x30, [sp], #32; ret; .cfi_endproc
    .section .note.GNU-stack, "", %progbits
