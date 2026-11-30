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
SWITCH_DEST = ROOT / '.deps/xemu-dsp-switch'
SWITCH_FILES = (Path('dsp/interp/dsp_cpu.c'), Path('dsp/interp/dsp_emu.c.inc'))
SWITCH_PATCH_DIR = ROOT / 'patches/xemu-dsp'


def switch_patches():
    return sorted(SWITCH_PATCH_DIR.glob('*.patch'))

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
    """Materialize the Switch-only interpreter files from the verified originals."""
    with tempfile.TemporaryDirectory(prefix='xemu-dsp-', dir=DEST.parent) as scratch:
        stage = Path(scratch)
        for relative in SWITCH_FILES:
            staged = stage / relative
            staged.parent.mkdir(parents=True, exist_ok=True)
            staged.write_bytes((DEST / relative).read_bytes())
        for patch in switch_patches():
            subprocess.run(['rtk', 'proxy', 'git', 'apply',
                            f'--directory={stage.relative_to(ROOT).as_posix()}', str(patch)],
                           cwd=ROOT, check=True)
        for relative in SWITCH_FILES:
            revised = stage / relative
            target = SWITCH_DEST / relative
            if not target.is_file() or target.read_bytes() != revised.read_bytes():
                target.parent.mkdir(parents=True, exist_ok=True)
                os.replace(revised, target)


if __name__ == '__main__':
    fetch()
