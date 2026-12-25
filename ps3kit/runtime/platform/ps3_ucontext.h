/*
 * gowa-android: getcontext / setcontext / makecontext / swapcontext for hosts
 * whose C library has the ucontext_t type but not the routines.
 *
 * Android's bionic declares ucontext_t (signal handlers are given one) but has
 * never implemented the four routines, so cellFiber -- which switches PPU
 * fibers with them everywhere but Windows -- does not link there. This header
 * maps the four names onto a small arm64 implementation
 * (ps3_ucontext_aarch64.c) that keeps its state inside the ucontext_t's own
 * uc_mcontext, so the callers, their structs and their sizes stay unchanged.
 *
 * Active on Android/arm64, or anywhere on arm64 with PS3_OWN_UCONTEXT defined
 * (which is how CI runs the fiber suite on it under glibc: the arm64 glibc
 * mcontext_t has the same regs[31] / sp / pc members bionic's does).
 *
 * What is kept is what a cooperative switch needs under AAPCS64: x19-x28, the
 * frame pointer x29, the link register x30, sp, d8-d15 and FPCR. The signal
 * mask is NOT saved or restored (cellFiber never changes it), and makecontext
 * takes up to six integer arguments.
 *
 * Layout inside uc_mcontext.regs[] (our own; nothing else reads it):
 *   regs[0..7]   d8-d15 (bit patterns)    regs[8]      FPCR
 *   regs[19..28] x19-x28                  regs[29] x29  regs[30] x30
 *   sp, pc       the members of the same names
 * The helpers are passed &uc_mcontext.regs[0]; sp and pc follow regs[30]
 * directly in both C libraries' mcontext_t, so the area is 33 contiguous u64s.
 */
#ifndef PS3_UCONTEXT_H
#define PS3_UCONTEXT_H

#if defined(__aarch64__) && (defined(__ANDROID__) || defined(PS3_OWN_UCONTEXT))
#define PS3_UCONTEXT_OWN 1

#include <ucontext.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/* Assembly, so the caller's own frame is what gets saved (a C wrapper would
 * save its own, dead once it returns). */
__attribute__((returns_twice)) int ps3_ctx_get(uint64_t* regs);   /* 0, again on resume */
void ps3_ctx_set(const uint64_t* regs) __attribute__((noreturn));
__attribute__((returns_twice)) int ps3_ctx_swap(uint64_t* save, const uint64_t* load); /* 0 on resume */
void ps3_ctx_make(ucontext_t* ucp, void (*fn)(void), int argc, ...);

#define getcontext(ucp)        ps3_ctx_get((uint64_t*)(ucp)->uc_mcontext.regs)
#define setcontext(ucp)        ps3_ctx_set((const uint64_t*)(ucp)->uc_mcontext.regs)
#define swapcontext(oucp, ucp) ps3_ctx_swap((uint64_t*)(oucp)->uc_mcontext.regs, \
                                            (const uint64_t*)(ucp)->uc_mcontext.regs)
#define makecontext            ps3_ctx_make

#ifdef __cplusplus
}
#endif

#endif /* aarch64 && (Android || PS3_OWN_UCONTEXT) */
#endif /* PS3_UCONTEXT_H */
