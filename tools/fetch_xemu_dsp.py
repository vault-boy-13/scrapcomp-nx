#!/usr/bin/env python3
"""Materialize pinned, hash-verified upstream DSP interpreter sources."""
from pathlib import Path
import hashlib
import json
import os
import subprocess
import tempfile
import urllib.request

ROOT = Path(__file__).resolve().parents[1]
DEST = ROOT / '.deps/xemu-dsp'
SWITCH_CPU = ROOT / '.deps/xemu-dsp-switch/dsp/interp/dsp_cpu.c'
SWITCH_PATCH = ROOT / 'patches/xemu-dsp/0001-native-fractional-multiply.patch'

def fetch():
    lock = json.loads((ROOT/'config/xemu-dsp.lock.json').read_text())
    for item in lock['files']:
        path = DEST/item['path']
        if path.exists():
            data = path.read_bytes()
        else:
            data = urllib.request.urlopen(lock['raw_base']+item['upstream'], timeout=40).read()
        if hashlib.sha256(data).hexdigest() != item['sha256']:
            raise RuntimeError(f'DSP dependency digest mismatch: {path}')
        if not path.exists():
            path.parent.mkdir(parents=True, exist_ok=True)
            path.write_bytes(data)
    print(f"Verified {len(lock['files'])} DSP sources/licences at pinned commit {lock['commit']}")
    return DEST

def prepare_switch_interpreter():
    """Materialize the Switch-only patch from the verified original."""
    relative = Path('dsp/interp/dsp_cpu.c')
    original = (DEST / relative).read_bytes()
    with tempfile.TemporaryDirectory(prefix='xemu-dsp-', dir=DEST.parent) as scratch:
        stage = Path(scratch)
        cpu = stage / relative
        cpu.parent.mkdir(parents=True)
        cpu.write_bytes(original)
        subprocess.run(['rtk', 'proxy', 'git', 'apply',
                        f'--directory={stage.relative_to(ROOT).as_posix()}', str(SWITCH_PATCH)],
                       cwd=ROOT, check=True)
        if not SWITCH_CPU.is_file() or SWITCH_CPU.read_bytes() != cpu.read_bytes():
            SWITCH_CPU.parent.mkdir(parents=True, exist_ok=True)
            os.replace(cpu, SWITCH_CPU)
    return SWITCH_CPU


if __name__ == '__main__':
    fetch()
