#include "kernel/xbox_memory_layout.h"
#include "recomp_types.h"

#include <math.h>
#include <stdbool.h>

volatile bool scrap_native_matrix = true;

void __real_sub_002D2342(void);
volatile bool scrap_pose_cache;
volatile unsigned scrap_pose_hits;
/* Guest addresses can be reused. Cache only the numeric product, with both
 * full input matrices and the floating point controls as the key. */
typedef struct {
    float a[4][4], b[4][4], product[4][4];
    uint64_t fpcr;
    bool valid;
} MatrixMemo;
static __thread MatrixMemo products[32];

static bool matrix_in_ram(uint32_t address, uint32_t stack)
{
    return address >= 0x10000 && address <= XBOX_TOTAL_RAM - 64 &&
           (address + 64 <= stack - 84 || address >= stack + 16);
}

static bool partial_overlap(uint32_t out, uint32_t in)
{
    return out != in && out < in + 64 && in < out + 64;
}

void __wrap_sub_002D2342(void)
{
    const uint32_t stack = g_esp;
    if (!scrap_native_matrix || stack < 0x10000 + 84 || stack > XBOX_TOTAL_RAM - 16 ||
        (stack & 3)) {
        __real_sub_002D2342();
        return;
    }

    const uint32_t out = MEM32(stack + 4), left = MEM32(stack + 8), right = MEM32(stack + 12);
    if (!matrix_in_ram(out, stack) || !matrix_in_ram(left, stack) || !matrix_in_ram(right, stack) ||
        (out == left && out == right) || partial_overlap(out, left) || partial_overlap(out, right)) {
        __real_sub_002D2342();
        return;
    }

    const uint32_t saved_ebp = g_ebp;
    RECOMP_PREEMPT();
    float a[4][4], b[4][4], result[4][4];
    memcpy(a, (const void *)XBOX_PTR(left), sizeof a);
    memcpy(b, (const void *)XBOX_PTR(right), sizeof b);
    for (unsigned row = 0; row < 4; ++row) {
        for (unsigned column = 0; column < 4; ++column) {
            if (!isfinite(a[row][column]) || !isfinite(b[row][column])) {
                __real_sub_002D2342();
                return;
            }
        }
    }
    MatrixMemo *memo = NULL;
    uint64_t fpcr = 0;
    if (scrap_pose_cache) {
#ifdef __aarch64__
        __asm__ volatile ("mrs %0, fpcr" : "=r"(fpcr));
#endif
        uint32_t first;
        memcpy(&first, b, sizeof first);
        memo = &products[((right >> 6) ^ (first >> 14) ^ first) & 31];
        if (memo->valid && fpcr == memo->fpcr && !memcmp(memo->a, a, sizeof a)
                && !memcmp(memo->b, b, sizeof b)) {
            memcpy(result, memo->product, sizeof result);
            __atomic_fetch_add(&scrap_pose_hits, 1, __ATOMIC_RELAXED);
            goto publish_matrix;
        }
    }
    for (unsigned row = 0; row < 4; ++row) {
        for (unsigned column = 0; column < 4; ++column) {
            const double p0 = (double)a[row][0] * b[0][column];
            const double p1 = (double)a[row][1] * b[1][column];
            const double p2 = (double)a[row][2] * b[2][column];
            const double p3 = (double)a[row][3] * b[3][column];
            result[row][column] = (float)((p2 + p0) + (p1 + p3));
        }
    }

    if (memo) {
        memcpy(memo->a, a, sizeof a);
        memcpy(memo->b, b, sizeof b);
        memcpy(memo->product, result, sizeof result);
        memo->fpcr = fpcr;
        memo->valid = true;
    }
publish_matrix: ;
    /* Preserve the lifted routine's register and backing stack state. Its
     * simulated FFREE leaves the four groups wrapped back to the original TOP. */
    const double p0 = (double)a[3][0] * b[0][3], p1 = (double)a[3][1] * b[1][3];
    const double p2 = (double)a[3][2] * b[2][3], p3 = (double)a[3][3] * b[3][3];
    double *const fp = recomp_fp_base();
    const unsigned top = recomp_fp_top_ld();
    fp[(top + 4) & 7] = p0;
    fp[(top + 5) & 7] = p3;
    fp[(top + 6) & 7] = p1 + p3;
    fp[(top + 7) & 7] = (p2 + p0) + (p1 + p3);
    for (unsigned i = 0; i < 4; ++i)
        fp[(top + 3 - i) & 7] = out == right ? b[i][3] : a[3][i];

    memcpy((void *)XBOX_PTR(out), result, sizeof result);
    MEM32(stack - 4) = saved_ebp;
    MEM32(stack - 72) = g_ebx;
    MEM32(stack - 76) = g_esi;
    MEM32(stack - 80) = g_edi;
    g_ebp = g_seh_ebp = stack - 4;
    g_eax = out;
    g_ecx = out == right ? left : left + 64;
    g_edx = right;
    g_esp = stack + 16;
}
