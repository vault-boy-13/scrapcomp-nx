"""Compare the Switch matrix hook with the generated original routine."""

from pathlib import Path
import subprocess

from workspace import IMAGE


project = Path(__file__).resolve().parents[1]
here = project / "runs" / "switch" / "matrix-regression"
here.mkdir(parents=True, exist_ok=True)
generated = project / "generated" / IMAGE["sha256"][:16] / "switch-strict" / "c"
source = (generated / "recomp_0077.c").read_text()
start = source.index("void sub_002D2342(void)\n{")
end = source.index("\n}\n", start) + 3
reference = source[start:end].replace("void sub_002D2342(", "void reference_matrix(", 1)
(here / "matrix-reference.c").write_text('#define RECOMP_GENERATED_CODE\n#include "recomp_funcs.h"\n' + reference)

(here / "matrix-fixture.c").write_text(r'''
#include "recomp_types.h"
#include <stdio.h>
#include <stdlib.h>

ptrdiff_t g_xbox_mem_offset;
RECOMP_TLS uint32_t g_eax, g_ecx, g_edx, g_esp, g_ebx, g_esi, g_edi, g_ebp, g_seh_ebp;
RECOMP_TLS double g_fp_stack[8];
RECOMP_TLS int g_fp_top, g_df;
volatile int g_gil_contended;
void recomp_preempt(void) { abort(); }
void __wrap_sub_002D2342(void);
void reference_matrix(void);
static unsigned fallback_calls;
void __real_sub_002D2342(void)
{
    ++fallback_calls;
    reference_matrix();
}

enum { START = 0x10000, STACK = START + 256, BYTES = 1024, LEFT = START + 512, RIGHT = START + 640 };
static uint8_t before[BYTES], ram[START + BYTES], expected[BYTES];
static uint32_t rng = 0xb7e59c31;
static uint32_t random_value(void)
{
    rng ^= rng << 13;
    rng ^= rng >> 17;
    rng ^= rng << 5;
    return rng;
}
static void reset(unsigned iteration)
{
    memcpy(ram + START, before, BYTES);
    g_eax = g_ecx = g_edx = 0x41414141;
    g_ebx = 0x12345678; g_esi = 0x98765432; g_edi = 0x11223344;
    g_ebp = 0x00075758; g_seh_ebp = 0x00076768;
    g_esp = STACK;
    g_fp_top = iteration & 7;
    for (unsigned i = 0; i < 8; ++i) g_fp_stack[i] = -1.0 - i;
}
static void registers(uint32_t info[10])
{
    const uint32_t regs[] = {g_eax, g_ecx, g_edx, g_esp, g_ebx, g_esi, g_edi, g_ebp, g_seh_ebp, g_fp_top};
    memcpy(info, regs, sizeof regs);
}
int main(void)
{
    extern volatile _Bool scrap_pose_cache;
    extern volatile unsigned scrap_pose_hits;
    g_xbox_mem_offset = (ptrdiff_t)(uintptr_t)ram;
    for (unsigned iteration = 0; iteration < 28000; ++iteration) {
        memset(ram + START, 0x5a, BYTES);
        const unsigned mode = iteration % 7;
        const uint32_t left = LEFT + (iteration & 3);
        const uint32_t right = mode == 3 ? left : RIGHT + (iteration & 3);
        const uint32_t out = mode == 1 || mode == 3 ? left : mode == 2 ? right :
                             mode == 4 ? left + 4 : mode == 5 ? STACK - 68 : START + 768;
        for (unsigned i = 0; i < 16; ++i) {
            uint32_t a = random_value(), b = random_value();
            if ((a & 0x7f800000) == 0x7f800000) a ^= 0x00800000;
            if ((b & 0x7f800000) == 0x7f800000) b ^= 0x00800000;
            MEM32(left + i * 4) = i == 0 ? (iteration & 1 ? 0x80000000 : 1) : a;
            MEM32(right + i * 4) = i == 0 && mode == 6 ? 0x7f800000 : b;
        }
        MEM32(STACK + 4) = out; MEM32(STACK + 8) = left; MEM32(STACK + 12) = right;
        memcpy(before, ram + START, BYTES);
        reset(iteration);
        reference_matrix();
        uint32_t expected_info[10], info[10];
        double expected_fp[8];
        registers(expected_info);
        memcpy(expected_fp, g_fp_stack, sizeof expected_fp);
        memcpy(expected, ram + START, BYTES);
        for (unsigned pass = 0; pass < 3; ++pass) {
            reset(iteration);
            scrap_pose_cache = pass != 0;
            fallback_calls = 0;
            unsigned hits = scrap_pose_hits;
            __wrap_sub_002D2342();
            registers(info);
            if (fallback_calls != (mode >= 3) || memcmp(expected_fp, g_fp_stack, sizeof expected_fp) ||
                memcmp(expected_info, info, sizeof info) || memcmp(expected, ram + START, BYTES) ||
                scrap_pose_hits - hits != (pass == 2 && mode < 3)) {
                fprintf(stderr, "mismatch %u pass %u fallback=%u fp=%d reg=%d ram=%d\n",
                        iteration, pass, fallback_calls, memcmp(expected_fp, g_fp_stack, sizeof expected_fp),
                        memcmp(expected_info, info, sizeof info), memcmp(expected, ram + START, BYTES));
                return 1;
            }
        }
    }
    puts("28000 matrix cases checked with cache off, cold and warm, including registers and FP stack");
}
''')
output = here / "matrix-fixture.exe"
subprocess.run([
    "rtk", "proxy", "gcc", "-O2", "-ffp-contract=off", "-fno-strict-aliasing", "-fwrapv",
    "-I", str(generated), "-I", str(project / "runtime/xboxrecomp/src"),
    str(here / "matrix-fixture.c"), str(here / "matrix-reference.c"),
    str(project / "src/platform/switch/matrix.c"), "-o", str(output),
], check=True)
subprocess.run(["rtk", "proxy", str(output)], check=True)
