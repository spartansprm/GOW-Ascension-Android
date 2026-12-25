/* gowa-android: cellFiber.c takes the ranged SPU lock-line lock
 * (runtime/spu/spu_coherency.h) around its guest-memory updates. main.c stubs
 * the plain lock; with no SPU in this suite the ranged pair has nothing to
 * exclude either. */
#include <stdint.h>
void spu_lockline_lock_range(uint32_t ea, uint32_t n)   { (void)ea; (void)n; }
void spu_lockline_unlock_range(uint32_t ea, uint32_t n) { (void)ea; (void)n; }
