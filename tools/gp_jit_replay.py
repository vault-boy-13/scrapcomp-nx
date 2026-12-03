#!/usr/bin/env python3
"""Build the isolated Windows DSP56300 probe and compare a GP recording."""
import argparse
import json
import subprocess
from pathlib import Path

import workspace as ws


ROOT = Path(__file__).resolve().parents[1]
BUILD = ROOT / 'build/host-gp-jit'
DONOR = ROOT / '.deps/dsp56300-host'
DSP = ROOT / '.deps/xemu-dsp/dsp'


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('capture', type=Path)
    parser.add_argument('--include', type=Path, default=DONOR / 'source/crates/emu-ffi/include')
    parser.add_argument('--library', type=Path, default=DONOR / 'target/release/dsp56300_emu_ffi.lib')
    args = parser.parse_args()
    capture = args.capture.resolve(strict=True)
    include = args.include.resolve(strict=True)
    library = args.library.resolve(strict=True)
    source = ROOT / 'src/audio'
    probes = ROOT / 'probes'
    BUILD.mkdir(parents=True, exist_ok=True)
    toolchain = ws.paths()
    environment = ws.vs_environment(toolchain)
    executable = BUILD / 'host_gp_jit_probe.exe'
    units = [probes / 'host_dsp.c', probes / 'gp_jit_backend.c', source / 'gp_replay.c',
             source / 'dsp_runtime.c', DSP / 'interp/dsp_cpu.c', DSP / 'dsp_dma.c']
    cmd = [toolchain['host_compiler'], '/nologo', '/std:c11', '/O2', '/UNDEBUG',
           '/D_CRT_SECURE_NO_WARNINGS', '/DGP_REPLAY_WITH_JIT=1',
           *(f'/I{path}' for path in (source, source / 'shim', probes, DSP, include)),
           *(str(unit) for unit in units), f'/Fe:{executable}', '/link', str(library),
           'advapi32.lib', 'bcrypt.lib', 'ntdll.lib', 'userenv.lib', 'ws2_32.lib']
    ws.run(cmd, name='host-gp-jit-build', env=environment, cwd=BUILD)
    compared = subprocess.run([executable, '--replay', capture], cwd=capture.parent,
                              capture_output=True, text=True, timeout=60, env=environment)
    report = {
        'verified': compared.returncode == 0,
        'exit_code': compared.returncode,
        'capture_sha256': ws.digest(capture),
        'probe_sha256': ws.digest(executable),
        'dsp56300_header_sha256': ws.digest(include / 'dsp56300.h'),
        'dsp56300_library_sha256': ws.digest(library),
        'diagnostic': compared.stderr.strip(),
    }
    if compared.stdout.strip():
        report.update(json.loads(compared.stdout))
    ws.write_json(capture.with_name('gp-jit-report.json'), report)
    print(json.dumps(report, indent=2))
    return 0 if report['verified'] else 1


if __name__ == '__main__':
    raise SystemExit(main())
