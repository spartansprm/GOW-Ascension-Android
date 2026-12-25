/*
 * gowa-android: the arm64 context switch behind ps3_ucontext.h. See there for
 * what is saved, the layout, and why it exists.
 */
#include "ps3_ucontext.h"

#if defined(PS3_UCONTEXT_OWN)

#include <stdarg.h>
#include <stddef.h>
#include <stdlib.h>

/* sp and pc must follow regs[30] directly: the assembly addresses them as
 * slots 31 and 32 of one array. True of both bionic's and glibc's arm64
 * mcontext_t; checked rather than assumed. */
_Static_assert(offsetof(mcontext_t, sp) == offsetof(mcontext_t, regs) + 31 * 8,
               "mcontext_t: sp does not follow regs[30]");
_Static_assert(offsetof(mcontext_t, pc) == offsetof(mcontext_t, regs) + 32 * 8,
               "mcontext_t: pc does not follow sp");

/* Save the callee-saved state of the caller into x0's area; the resume point
 * is the caller's return address, so a later ps3_ctx_set "returns" from this
 * call a second time, with 0, as getcontext does. */
#define PS3_CTX_SAVE(R)                                        \
    "stp d8,  d9,  [" R ", #0]\n"                              \
    "stp d10, d11, [" R ", #16]\n"                             \
    "stp d12, d13, [" R ", #32]\n"                             \
    "stp d14, d15, [" R ", #48]\n"                             \
    "mrs x9, fpcr\n"                                           \
    "str x9,       [" R ", #64]\n"                             \
    "stp x19, x20, [" R ", #152]\n"                            \
    "stp x21, x22, [" R ", #168]\n"                            \
    "stp x23, x24, [" R ", #184]\n"                            \
    "stp x25, x26, [" R ", #200]\n"                            \
    "stp x27, x28, [" R ", #216]\n"                            \
    "stp x29, x30, [" R ", #232]\n"                            \
    "mov x9, sp\n"                                             \
    "stp x9,  x30, [" R ", #248]\n"   /* sp, pc = return address */

#define PS3_CTX_LOAD(R)                                        \
    "ldp d8,  d9,  [" R ", #0]\n"                              \
    "ldp d10, d11, [" R ", #16]\n"                             \
    "ldp d12, d13, [" R ", #32]\n"                             \
    "ldp d14, d15, [" R ", #48]\n"                             \
    "ldr x9,       [" R ", #64]\n"                             \
    "msr fpcr, x9\n"                                           \
    "ldp x19, x20, [" R ", #152]\n"                            \
    "ldp x21, x22, [" R ", #168]\n"                            \
    "ldp x23, x24, [" R ", #184]\n"                            \
    "ldp x25, x26, [" R ", #200]\n"                            \
    "ldp x27, x28, [" R ", #216]\n"                            \
    "ldp x29, x30, [" R ", #232]\n"                            \
    "ldp x9,  x10, [" R ", #248]\n"                            \
    "mov sp, x9\n"                                             \
    "mov x0, #0\n"                                             \
    "br  x10\n"

__asm__(
    ".text\n"
    ".p2align 4\n"
    ".globl ps3_ctx_get\n"
    ".type ps3_ctx_get, %function\n"
    "ps3_ctx_get:\n"
    PS3_CTX_SAVE("x0")
    "mov x0, #0\n"
    "ret\n"
    ".size ps3_ctx_get, .-ps3_ctx_get\n"

    ".p2align 4\n"
    ".globl ps3_ctx_set\n"
    ".type ps3_ctx_set, %function\n"
    "ps3_ctx_set:\n"
    PS3_CTX_LOAD("x0")
    ".size ps3_ctx_set, .-ps3_ctx_set\n"

    ".p2align 4\n"
    ".globl ps3_ctx_swap\n"
    ".type ps3_ctx_swap, %function\n"
    "ps3_ctx_swap:\n"
    PS3_CTX_SAVE("x0")
    PS3_CTX_LOAD("x1")
    ".size ps3_ctx_swap, .-ps3_ctx_swap\n"

    /* First code of a made context. x19 = the function, x20 = the successor
     * context's register area (0 = none), x21-x26 = the arguments. */
    ".p2align 4\n"
    ".type ps3_ctx_entry, %function\n"
    "ps3_ctx_entry:\n"
    "mov x0, x21\n"
    "mov x1, x22\n"
    "mov x2, x23\n"
    "mov x3, x24\n"
    "mov x4, x25\n"
    "mov x5, x26\n"
    "blr x19\n"
    "cbz x20, 1f\n"
    "mov x0, x20\n"
    "b   ps3_ctx_set\n"
    "1:\n"
    "bl  ps3_ctx_no_link\n"
    ".size ps3_ctx_entry, .-ps3_ctx_entry\n"
);

extern void ps3_ctx_entry(void);

/* A made context whose function returned with no uc_link: the same as
 * returning from a thread's last frame -- nothing to go back to. */
__attribute__((used, noreturn)) void ps3_ctx_no_link(void)
{
    abort();
}

void ps3_ctx_make(ucontext_t* ucp, void (*fn)(void), int argc, ...)
{
    uint64_t* r = (uint64_t*)ucp->uc_mcontext.regs;
    uint64_t args[6] = { 0, 0, 0, 0, 0, 0 };
    va_list ap;
    va_start(ap, argc);
    for (int i = 0; i < argc && i < 6; i++) args[i] = (uint64_t)va_arg(ap, int);
    va_end(ap);
    if (argc > 6) abort();   /* more than the registers carry: a caller bug */

    uintptr_t top = (uintptr_t)ucp->uc_stack.ss_sp + ucp->uc_stack.ss_size;
    top &= ~(uintptr_t)15;   /* AAPCS64: sp 16-byte aligned */

    /* FPCR and d8-d15 keep whatever getcontext captured (the creator's). */
    r[19] = (uint64_t)(uintptr_t)fn;
    r[20] = ucp->uc_link ? (uint64_t)(uintptr_t)ucp->uc_link->uc_mcontext.regs : 0;
    for (int i = 0; i < 6; i++) r[21 + i] = args[i];
    r[29] = 0;                                   /* frame chain ends here */
    r[30] = 0;
    r[31] = (uint64_t)top;                       /* sp */
    r[32] = (uint64_t)(uintptr_t)ps3_ctx_entry;  /* pc */
}

#endif /* PS3_UCONTEXT_OWN */
