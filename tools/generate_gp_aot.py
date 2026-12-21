#!/usr/bin/env python3
"""Emit GP basic blocks from the pinned interpreter's offline PC census."""
import argparse
import re
from pathlib import Path


ROOT = Path(__file__).resolve().parents[1]
SWITCH_DSP = ROOT / '.deps/xemu-dsp-switch/dsp/interp'
OUTPUT = ROOT / '.deps/xemu-dsp-switch/gp_aot_blocks.inc'


def block_operation(word, dispatch):
    # Tcc S1,D1. The conditional two-register forms are kept in the interpreter.
    if word & 0xff0f87 == 0x020000:
        return f'emu_tcc_impl(dsp, 0x{word:06x})', None, 2
    if word & 0xffff00 == 0x200000:
        mac = re.fullmatch(r'(macr?)_p_([xy][01])_([xy][01])_([ab])', dispatch.removeprefix('emu_'))
        if mac:
            op, lhs, rhs, acc = mac.groups()
            return (f'gp_aot_mac_positive(dsp, DSP_REG_{lhs.upper()}, DSP_REG_{rhs.upper()}, '
                    f'{ord(acc) - ord("a")}, {"true" if op == "macr" else "false"}, {dispatch})', None, 2)
        # These ALU handlers preserve LF and cannot branch, write P,
        # access a peripheral, or raise a DSP interrupt.
        if dispatch.startswith(('emu_add_', 'emu_mpy_', 'emu_mac_', 'emu_macr_', 'emu_clr_')):
            return f'{dispatch}(dsp)', None, 2
        return None

    pm5 = 0x400000 <= word < 0x800000 and word & 0xf40000 != 0x400000
    data_register = ((word >> 16) & 7) | ((word >> 17) & 24)
    if not pm5 or dispatch != 'emu_move' or data_register not in (4, 5, 6, 7, 14, 15):
        return None
    indirect = bool(word & 0x4000)
    mode = (word >> 11) & 7 if indirect else -1
    if mode == 6:
        return None
    operation = f'emu_pm_5_impl(dsp, true, 0x{word:06x}, emu_move)'
    if mode in (5, 7):
        return f'dsp->instr_cycle = 2; {operation}', (word >> 8) & 7, 4
    return operation, (word >> 8) & 7 if indirect else None, 2


def emit_block(block, index):
    first, last = block[0][0], block[-1][0]
    cost = sum(row[5] for row in block)
    registers = sorted({row[4] for row in block if row[4] is not None})
    tests = [f'dsp->pram[0x{pc:04x}] != 0x{word:06x}' for pc, word, *_ in block]
    result = [
        f'case 0x{first:04x}:',
        f'    if (!gp_aot_can_run(dsp, remaining, 0x{first:04x}, 0x{last:04x}, {cost}))',
        '        return remaining;',
    ]
    if registers:
        operands = ' | '.join(f'dsp->registers[DSP_REG_R0 + {reg}]' for reg in registers)
        result += [f'    if (({operands}) & 0xffff0000u)', '        return remaining;']
    return result + [
        f'    if (!(gp_aot_checked & (1u << {index}))) {{',
        f'        gp_aot_checked |= 1u << {index};',
        '        if (!(' + ' ||\n              '.join(tests) + ')) {',
        f'            gp_aot_valid |= 1u << {index};',
        '            gp_aot_report_first();',
        '        }',
        '    }',
        f'    if (!(gp_aot_valid & (1u << {index})))',
        '        return remaining;',
        f'    return gp_aot_block_{index}(dsp, remaining);',
    ]


def emit_body(block, index):
    first, last = block[0][0], block[-1][0]
    cost = sum(row[5] for row in block)
    return [
        f'static int gp_aot_block_{index}(dsp_core_t *dsp, int remaining)',
        '{',
        f'    unsigned count = gp_aot_iterations(dsp, remaining, 0x{first:04x}, 0x{last:04x}, {cost});',
        '    if (count > 1)',
        '        dsp->registers[DSP_REG_LC] = (dsp->registers[DSP_REG_LC] - (count - 1)) & 0xffff;',
        '    for (unsigned i = 0; i < count; ++i) {',
        *(f'        {operation};' for _, _, _, operation, _, _ in block),
        '    }',
        f'    return gp_aot_finish(dsp, remaining, 0x{last:04x}, 0x{block[-1][1]:06x}, '
        f'{cost} * count, {block[-1][5]});',
        '}',
    ]


def build_blocks(census, interpreter=SWITCH_DSP, output=OUTPUT):
    source = (interpreter / 'dsp_emu.c.inc').read_text(encoding='utf-8')
    table = source.split('opcodes_alu[256] = {', 1)[1].split('};', 1)[0]
    alu = re.findall(r'\bemu_\w+\b', re.sub(r'/\*.*?\*/', '', table, flags=re.S))
    if len(alu) != 256:
        raise ValueError(f'Unexpected DSP ALU table length {len(alu)}')

    profile = {}
    census_text = census.read_text(encoding='utf-8')
    for pc, word, count, cycles in re.findall(r'^GPPC ([\da-f]+) ([\da-f]+) (\d+) (\d+)$',
                                              census_text, re.M):
        pc, word, count, cycles = int(pc, 16), int(word, 16), int(count), int(cycles)
        if pc >= 4096 or word > 0xffffff or pc in profile:
            raise ValueError(f'Invalid census PC/opcode {pc:#x}/{word:#x}')
        profile[pc] = (word, count, cycles)
    if not profile:
        raise ValueError('The GP census is empty')

    total = sum(row[1] for row in profile.values())
    fallthroughs = {int(pc, 16): int(count) for pc, count in
                    re.findall(r'^GPNEXT ([\da-f]+) (\d+)$', census_text, re.M)}
    floor = max(1, total // 2048)
    runs = []
    block = []
    for pc, (word, count, _) in sorted(profile.items()):
        operation = block_operation(word, alu[word & 255])
        if count < floor or operation is None or operation[2] * count != profile[pc][2]:
            continue
        if block and (pc != block[-1][0] + 1 or len(block) == 8 or
                      fallthroughs.get(block[-1][0], block[-1][2]) != count or block[-1][2] != count):
            runs.append(block)
            block = []
        block.append((pc, word, count, *operation))
    runs.append(block)
    blocks = sorted((block for block in runs if len(block) >= 2),
                    key=lambda block: sum(row[2] for row in block), reverse=True)[:32]
    blocks.sort(key=lambda block: block[0][0])
    if not blocks:
        raise ValueError('No supported hot GP blocks in census')
    cases = ['/* Generated locally from the GP census. */', '#ifndef SCRAP_GP_AOT_CASES']
    for index, block in enumerate(blocks):
        cases.extend(emit_body(block, index))
    cases.append('#else')
    for index, block in enumerate(blocks):
        cases.extend(emit_block(block, index))
    cases.append('#endif')
    text = '\n'.join(cases) + '\n'
    output.parent.mkdir(parents=True, exist_ok=True)
    if not output.is_file() or output.read_text(encoding='utf-8') != text:
        output.write_text(text, encoding='utf-8', newline='\n')
    return sum(row[2] for block in blocks for row in block), total, len(blocks)


def profile_replay(fixture):
    """Instrument the local interpreter and profile a private host capture."""
    import subprocess
    import workspace as ws

    fixture = fixture.resolve(strict=True)
    dsp = ROOT / ".deps/xemu-dsp/dsp"
    audio = ROOT / "src/audio"
    out = ROOT / "build/gp-opcodes"
    out.mkdir(parents=True, exist_ok=True)
    source = (dsp / "interp/dsp_cpu.c").read_text()
    anchor = "void dsp56k_execute_instruction(dsp_core_t* dsp)\n{"
    if source.count(anchor) != 1 or source.count('    dsp->num_inst += dsp->instr_cycle;') != 1:
        raise RuntimeError('Unexpected DSP interpreter profiling sites')
    source = source.replace(anchor, r"""
    static uint64_t counts[4096];
    static uint32_t words[4096];
    static uint64_t cycles_by_pc[4096];
    static uint64_t fallthroughs[4096];
    static void report_gp(void)
    {
        for (unsigned pc = 0; pc < 4096; ++pc)
            if (counts[pc])
                fprintf(stderr, "GPPC %04x %06x %llu %llu\n", pc, words[pc],
                        (unsigned long long)counts[pc], (unsigned long long)cycles_by_pc[pc]);
        for (unsigned pc = 0; pc < 4096; ++pc)
            if (counts[pc])
                fprintf(stderr, "GPNEXT %04x %llu\n", pc, (unsigned long long)fallthroughs[pc]);
    }
    """ + anchor + """
        static bool registered;
        if (!registered) {
            atexit(report_gp);
            registered = true;
        }
        unsigned profile_pc = dsp->pc;
    """)
    source = source.replace("    dsp->num_inst += dsp->instr_cycle;", """
        if (profile_pc < 4096) {
            words[profile_pc] = dsp->cur_inst;
            ++counts[profile_pc];
            cycles_by_pc[profile_pc] += dsp->instr_cycle;
            fallthroughs[profile_pc] += dsp->pc == profile_pc + 1;
        }
        dsp->num_inst += dsp->instr_cycle;
    """)
    cpu = out / "profile_cpu.c"
    cpu.write_text(source, encoding="utf-8")
    tools = ws.paths()
    env = ws.vs_environment(tools)
    exe = out / "gp_opcodes.exe"
    units = [ROOT / "probes/host_dsp.c", audio / "gp_replay.c", audio / "dsp_runtime.c",
             dsp / "dsp_dma.c", cpu]
    ws.run([tools["host_compiler"], "/nologo", "/std:c11", "/O2",
            *(f"/I{p}" for p in (dsp, dsp/"interp", audio, audio/"shim")),
            *units, f"/Fe:{exe}"], name="gp-opcodes-build", cwd=out, env=env)
    run = subprocess.run([exe, "--replay", fixture], capture_output=True, text=True, check=True, cwd=out)
    census = out / "pc-census.txt"
    census.write_text(run.stderr, encoding="utf-8")
    return census


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('census', nargs='?', type=Path)
    parser.add_argument('--replay', type=Path, help='Generate the census from a local gp-replay.bin')
    parser.add_argument('--output', type=Path, default=OUTPUT)
    args = parser.parse_args()
    if bool(args.census) == bool(args.replay):
        parser.error('Supply one census file or --replay FILE')
    from fetch_xemu_dsp import fetch, prepare_switch_interpreter
    fetch()
    prepare_switch_interpreter()
    census = profile_replay(args.replay) if args.replay else args.census
    covered, total, sites = build_blocks(census, output=args.output)
    print(f'GP AOT: {sites} entry points, {covered}/{total} profiled instructions eligible')


if __name__ == '__main__':
    main()
