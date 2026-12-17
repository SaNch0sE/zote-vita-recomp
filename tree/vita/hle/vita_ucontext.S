/* vita_ucontext.S - vita_asm_getcontext / vita_asm_makecontext / vita_asm_swapcontext for the PS Vita (see inc/ucontext.h).
 * Layout of ucontext_t: regs[0..7] = r4-r11 (0..31), regs[8] = sp (32), regs[9] = lr (36), d8-d15 (40..103),
 * fpscr (104), uc_stack.ss_sp (112), uc_stack.ss_size (116). ARM state; callers may be Thumb (bx/blx interwork).
 * New file, written for PS2RC-Vita. */
    .syntax unified
    .arch armv7-a
    .fpu neon
    .arm
    .text

/* int vita_asm_getcontext(ucontext_t *uc): saves the callee-saved state; returns 0 (resumed only through vita_asm_makecontext) */
    .global vita_asm_getcontext
    .type vita_asm_getcontext, %function
    .align 2
vita_asm_getcontext:
    stmia   r0, {r4-r11}
    str     sp, [r0, #32]
    str     lr, [r0, #36]
    add     r2, r0, #40
    vstmia  r2, {d8-d15}
    vmrs    r3, fpscr
    str     r3, [r0, #104]
    mov     r0, #0
    bx      lr
    .size vita_asm_getcontext, .-vita_asm_getcontext

/* void vita_asm_makecontext(ucontext_t *uc, void (*fn)(void), int argc, ...): argc must be 0. The new context starts in
   vita_uc_tramp with r4 = fn, sp = top of uc_stack aligned down to 16; FPSCR / d8-d15 as saved by vita_asm_getcontext. */
    .global vita_asm_makecontext
    .type vita_asm_makecontext, %function
    .align 2
vita_asm_makecontext:
    str     r1, [r0, #0]            /* r4 = fn */
    ldr     r2, [r0, #112]          /* ss_sp */
    ldr     r3, [r0, #116]          /* ss_size */
    add     r2, r2, r3
    bic     r2, r2, #15
    str     r2, [r0, #32]           /* sp */
    adr     r3, vita_uc_tramp       /* ARM-state address (bit 0 clear) */
    str     r3, [r0, #36]           /* lr */
    bx      lr
    .size vita_asm_makecontext, .-vita_asm_makecontext

    .type vita_uc_tramp, %function
    .align 2
vita_uc_tramp:
    blx     r4
    bl      vita_ucontext_returned  /* uc_link unsupported: never returns */
    udf     #0
    .size vita_uc_tramp, .-vita_uc_tramp

/* int vita_asm_swapcontext(ucontext_t *save, const ucontext_t *load) */
    .global vita_asm_swapcontext
    .type vita_asm_swapcontext, %function
    .align 2
vita_asm_swapcontext:
    stmia   r0, {r4-r11}
    str     sp, [r0, #32]
    str     lr, [r0, #36]
    add     r2, r0, #40
    vstmia  r2, {d8-d15}
    vmrs    r3, fpscr
    str     r3, [r0, #104]
    ldmia   r1, {r4-r11}
    ldr     sp, [r1, #32]
    ldr     lr, [r1, #36]
    add     r2, r1, #40
    vldmia  r2, {d8-d15}
    ldr     r3, [r1, #104]
    vmsr    fpscr, r3
    mov     r0, #0
    bx      lr
    .size vita_asm_swapcontext, .-vita_asm_swapcontext

    .section .note.GNU-stack,"",%progbits
