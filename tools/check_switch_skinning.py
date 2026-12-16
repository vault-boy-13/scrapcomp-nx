"""Compare the Switch skinning block against the generated guest loop."""

import argparse
from pathlib import Path
import struct
import subprocess

from workspace import IMAGE, ROOT, paths


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--arm64", action="store_true", help="Run the devkitA64 output with Unicorn")
    args = parser.parse_args()
    out = ROOT / "runs" / "switch" / "skinning-regression"
    out.mkdir(parents=True, exist_ok=True)
    generated = ROOT / "generated" / IMAGE["sha256"][:16] / "switch-strict" / "c"
    source = (generated / "recomp_0050.c").read_text(encoding="utf-8")
    first = source.index("loc_00242779: ;\n")
    last = source.index("loc_0024292C: ;\n", first)
    block = source[first:last]
    entry = "    ebp = ecx + 4;\n    /* nop */\n\nloc_00242790: ;"
    assert block.count(entry) == 1
    fixture = out / "skinning.c"
    fixture.write_text(PRELUDE + block.replace(entry, '#include "skinning_guest.inc"\n' + entry) + TESTS,
                       encoding="utf-8")
    flags = [
        "-O2", "-ffp-contract=off", "-fno-strict-aliasing", "-fwrapv",
        "-I", str(generated), "-I", str(ROOT / "src/platform/switch"),
        str(fixture),
    ]
    if args.arm64:
        check_arm64(out, flags)
        return
    exe = out / "skinning.exe"
    subprocess.run(["rtk", "proxy", "gcc", *flags, "-o", str(exe)], check=True)
    subprocess.run(["rtk", "proxy", str(exe)], check=True)


def check_arm64(out, flags):
    from unicorn import UC_ARCH_ARM64, UC_MODE_ARM, Uc
    from unicorn.arm64_const import UC_ARM64_REG_LR, UC_ARM64_REG_PC, UC_ARM64_REG_SP, UC_ARM64_REG_X0

    compiler = paths()["dkp"] / "devkitA64/bin/aarch64-none-elf-gcc.exe"
    executable = out / "skinning.elf"
    subprocess.run([
        "rtk", "proxy", str(compiler), *flags, "-D__SWITCH__", "-DSKINNING_EMULATED",
        "-march=armv8-a+crc+crypto", "-mtune=cortex-a57", "-nostartfiles",
        "-Wl,-Ttext=0x100000,--entry=main", "-o", str(executable),
    ], check=True)

    binary = executable.read_bytes()
    header = struct.unpack_from("<16sHHIQQQIHHHHHH", binary)
    entry, program_headers, header_size, header_count = header[4], header[5], header[9], header[10]
    emulator = Uc(UC_ARCH_ARM64, UC_MODE_ARM)
    emulator.mem_map(0x10000, 0x300000)
    for i in range(header_count):
        kind, _, offset, address, _, size, _, _ = struct.unpack_from(
            "<IIQQQQQQ", binary, program_headers + i * header_size)
        if kind == 1 and size:
            emulator.mem_write(address, binary[offset:offset + size])
    end = 0x300000
    emulator.reg_write(UC_ARM64_REG_SP, end - 16)
    emulator.reg_write(UC_ARM64_REG_LR, end)
    emulator.emu_start(entry, end, timeout=30_000_000, count=200_000_000)
    if emulator.reg_read(UC_ARM64_REG_PC) != end:
        raise RuntimeError("ARM64 skinning fixture did not finish")
    if emulator.reg_read(UC_ARM64_REG_X0) != 0:
        raise RuntimeError(f"Skinning state mismatch on ARM64, case {emulator.reg_read(UC_ARM64_REG_X0) - 1}")
    print("28000 bit-identical skinning cases on ARM64")


PRELUDE = r'''
#define RECOMP_GENERATED_CODE
#include "recomp_types.h"
#include "skinning.h"
#include <stdio.h>
#ifdef SKINNING_EMULATED
#define fprintf(...) ((void)0)
#define puts(...) ((void)0)
#endif

ptrdiff_t g_xbox_mem_offset;
static volatile bool scrap_native_skinning;

typedef struct {
    RecompXmm xmm[8];
    uint32_t registers[6];
    uint8_t stack[0x64];
} Result;

static void run(uint32_t stack, uint32_t group, Result *result)
{
    uint32_t g_esp = stack, g_ecx = group;
    uint32_t g_eax = 0xff00ff00, g_edx = 0, g_ebx = 0x12345678, g_esi = 0, ebp = 0;
    uint32_t _fa = 0, _fb = 0;
    int32_t _fas = 0, _fbs = 0;
    RecompXmm g_xmm0 = XMM_ZERO(), g_xmm1 = XMM_ZERO(), g_xmm2 = XMM_ZERO(), g_xmm3 = XMM_ZERO();
    RecompXmm g_xmm4 = XMM_ZERO(), g_xmm5 = XMM_ZERO(), g_xmm6 = XMM_ZERO(), g_xmm7 = XMM_ZERO();
'''

TESTS = r'''
    const Result state = {
        .xmm = {xmm0, xmm1, xmm2, xmm3, xmm4, xmm5, xmm6, xmm7},
        .registers = {eax, ebx, ecx, edx, esi, ebp},
    };
    memcpy(result->xmm, state.xmm, sizeof result->xmm);
    memcpy(result->registers, state.registers, sizeof result->registers);
    memcpy(result->stack, (const void *)XBOX_PTR(stack), sizeof result->stack);
}

enum { STACK = 0x10000, GROUP = 0x10100, MATRIX_PTR = 0x10300, MATRICES = 0x10400 };
static uint8_t ram[MATRICES + 256 * 0xa8 + 4];
static uint32_t random_state = 0xb7e59c31;

static uint32_t sample(void)
{
    random_state ^= random_state << 13;
    random_state ^= random_state >> 17;
    random_state ^= random_state << 5;
    return random_state;
}

static uint32_t float_bits(unsigned n)
{
    const uint32_t bits = sample();
    if (n % 11 == 0) return bits & 0x80000000u;
    if (n % 7 == 0) return bits & 0x807fffffu;
    return (bits & 0x807fffffu) | (100u + bits % 55u) << 23;
}

int main(void)
{
    g_xbox_mem_offset = (ptrdiff_t)(uintptr_t)ram;
    for (unsigned iteration = 0; iteration < 28000; ++iteration) {
        const uint32_t group = GROUP + (iteration & 3), matrices = MATRICES + ((iteration >> 2) & 3);
        const bool normal = (iteration & 8) != 0;
        const unsigned mode = iteration % 13;
        const unsigned count = mode == 12 ? 4 : 1 + (iteration / 13) % 3;
        MEM8(group) = count;
        for (unsigned j = 0; j < count; ++j) {
            const uint8_t bone = (uint8_t)sample();
            MEM8(group + 1 + j) = bone;
            const uint32_t matrix = matrices + 0xa8u * bone + 0x50;
            for (unsigned k = 0; k < 15; ++k) MEM32(matrix + 4 * k) = float_bits(iteration + j + k);
            MEM32(group + 4 + j * 4) = float_bits(iteration + j);
        }
        MEM8(STACK + 0x12) = normal ? 0x80 : 0;
        MEM32(STACK + 0x30) = MATRIX_PTR;
        MEM32(MATRIX_PTR + 4) = matrices;
        for (unsigned j = 0; j < 6; ++j) MEM32(STACK + 0x40 + j * 4) = float_bits(iteration + j);
        for (unsigned j = 0; j < 3; ++j) MEM32(STACK + 0x34 + j * 4) = 0;
        if (mode == 11) MEM32(STACK + 0x50) = 0x7f800000;
        if (mode == 10) MEM32(group + 4) = 0x4f000001;

        ScrapSkinResult skin;
        if (scrap_skin_vertex(ram, STACK, group, matrices, normal, &skin) != (mode < 10 ? count : 0)) {
            fprintf(stderr, "unexpected native eligibility at case %u\n", iteration);
            return iteration + 1;
        }
        Result original, optimized;
        scrap_native_skinning = false;
        run(STACK, group, &original);
        for (unsigned j = 0; j < 3; ++j) MEM32(STACK + 0x34 + j * 4) = 0;
        scrap_native_skinning = true;
        run(STACK, group, &optimized);
        if (memcmp(original.xmm, optimized.xmm, sizeof original.xmm) ||
            memcmp(original.registers, optimized.registers, sizeof original.registers) ||
            memcmp(original.stack, optimized.stack, sizeof original.stack)) {
            fprintf(stderr, "state differs at case %u, count %u, normal %d\n", iteration, count, normal);
            return iteration + 1;
        }
    }
    puts("28000 bit-identical skinning cases including output, guest XMM, registers and fallback");
}
'''


if __name__ == "__main__":
    main()
