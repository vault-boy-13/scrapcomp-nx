"""Exercise the Switch guest address and packet-copy paths on AArch64."""

import struct
import subprocess

from unicorn import UC_ARCH_ARM64, UC_MODE_ARM, Uc
from unicorn.arm64_const import (
    UC_ARM64_REG_LR, UC_ARM64_REG_PC, UC_ARM64_REG_SP, UC_ARM64_REG_X0,
)

from workspace import IMAGE, ROOT, paths


SOURCE = r'''
#include "guest_fast.h"

ptrdiff_t g_xbox_mem_offset = 0x01000000;

static uintptr_t lifted_pointer(uint32_t address)
{
    if (address - 0xf0000000u < 0x04000000u) address -= 0x70000000u;
    return (uintptr_t)address + g_xbox_mem_offset;
}

#undef mm0
#undef mm1
#undef mm2
#undef mm3
#undef mm4
#undef mm5
#undef mm6
#undef mm7
#define mm0 regs[0]
#define mm1 regs[1]
#define mm2 regs[2]
#define mm3 regs[3]
#define mm4 regs[4]
#define mm5 regs[5]
#define mm6 regs[6]
#define mm7 regs[7]

static void copy_loop(uint32_t g_esi, uint32_t g_edi, uint32_t g_ecx, bool optimized,
                      uint32_t result[3], RecompMmx regs[8])
{
    uint32_t _fa, _fb;
    int32_t _fas, _fbs;
    if (optimized) {
        #include "guest_index_copy.inc"
    }
    /* ORIGINAL_PACKET_LOOP */
loc_002A9021: ;
    result[0] = esi;
    result[1] = edi;
    result[2] = ecx;
}

int probe(void)
{
    uint32_t bits = 1;
    for (unsigned i = 0; i < 65536; ++i) {
        bits = bits * 1664525u + 1013904223u;
        const uint32_t edge = ((i & 63) << 26) + ((i & 64) ? 0x03ffffffu : 0);
        if (XBOX_PTR(bits) != lifted_pointer(bits) || XBOX_PTR(edge) != lifted_pointer(edge))
            return 5;
    }

    const uint32_t source[2] = {0x10002, 0x80010002};
    const uint32_t dest[2] = {0x30004, 0xf0030004};
    RecompMmx last[8];
    for (unsigned bank = 0; bank < 2; ++bank) {
        uint8_t *input = (uint8_t *)lifted_pointer(source[bank]);
        uint8_t *output = (uint8_t *)lifted_pointer(dest[bank]);
        for (unsigned i = 0; i < 4096; ++i) input[i] = (i >> 4) ^ i ^ bank;
        memset(output - 1, 0xff, 4098);
        if (!scrap_guest_index_copy(source[bank], dest[bank], 64, last) ||
            memcmp(output, input, 4096) || memcmp(last, input + 4032, 64) ||
            output[-1] != 0xff || output[4096] != 0xff)
            return 6;
        uint32_t original_state[3], optimized_state[3];
        RecompMmx original_regs[8], optimized_regs[8];
        copy_loop(source[bank], dest[bank], 64, false, original_state, original_regs);
        memset(output, 0, 4096);
        copy_loop(source[bank], dest[bank], 64, true, optimized_state, optimized_regs);
        if (memcmp(original_state, optimized_state, sizeof original_state) ||
            memcmp(original_regs, optimized_regs, sizeof original_regs) || memcmp(output, input, 4096))
            return 8;
    }
    if (scrap_guest_index_copy(0x10002, 0x10004, 1, last) ||
        scrap_guest_index_copy(0x10002, 0x80010002, 1, last) ||
        scrap_guest_index_copy(0xf3ffffe0, 0x30004, 1, last) ||
        scrap_guest_index_copy(0x10002, 0xfd400000, 1, last) ||
        scrap_guest_index_copy(0x10002, 0x30004, 0, last))
        return 7;
    return 0;
}
'''


def main():
    out = ROOT / "runs" / "switch" / "guest-fast-regression"
    out.mkdir(parents=True, exist_ok=True)
    source = out / "guest-fast.c"
    compiler = paths()["dkp"] / "devkitA64/bin/aarch64-none-elf-gcc.exe"
    generated = ROOT / "generated" / IMAGE["sha256"][:16] / "switch-strict" / "c"
    lifted = (generated / "recomp_0073.c").read_text(encoding="utf-8")
    beginning = lifted.index("loc_002A8FD0: ;\n")
    ending = lifted.index("loc_002A9021: ;\n", beginning)
    source.write_text(SOURCE.replace("/* ORIGINAL_PACKET_LOOP */", lifted[beginning:ending]), encoding="utf-8")
    executable = out / "guest-fast.elf"
    subprocess.run([
        "rtk", "proxy", str(compiler), "-O2", "-fno-strict-aliasing", "-mtp=soft", "-ftls-model=local-exec",
        "-D__SWITCH__", "-I", str(generated),
        "-I", str(ROOT / "src/platform/switch"), str(source), "-nostartfiles",
        "-Wl,-Ttext=0x100000,--entry=probe", "-o", str(executable),
    ], check=True)

    binary = executable.read_bytes()
    header = struct.unpack_from("<16sHHIQQQIHHHHHH", binary)
    entry, program_headers, header_size, header_count = header[4], header[5], header[9], header[10]
    emulator = Uc(UC_ARCH_ARM64, UC_MODE_ARM)
    emulator.mem_map(0x10000, 0x300000)
    emulator.mem_map(0x01000000, 0x80000)
    emulator.mem_map(0x81000000, 0x80000)
    for i in range(header_count):
        kind, _, offset, address, _, size, _, _ = struct.unpack_from(
            "<IIQQQQQQ", binary, program_headers + i * header_size)
        if kind == 1 and size:
            emulator.mem_write(address, binary[offset:offset + size])
    end = 0x300000
    emulator.reg_write(UC_ARM64_REG_SP, end - 16)
    emulator.reg_write(UC_ARM64_REG_LR, end)
    emulator.emu_start(entry, end, timeout=10_000_000, count=10_000_000)
    if emulator.reg_read(UC_ARM64_REG_PC) != end or emulator.reg_read(UC_ARM64_REG_X0):
        raise RuntimeError(f"Guest fast-path fixture failed, code {emulator.reg_read(UC_ARM64_REG_X0)}")
    print("Guest address and packet-copy parity passed on AArch64")


if __name__ == "__main__":
    main()
