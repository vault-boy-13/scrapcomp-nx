"""Compile the shaders from one locally captured NV2A draw for deko3d."""
import argparse
from hashlib import sha256
import json
from pathlib import Path
import re
import subprocess
import tempfile

import workspace as ws


def deko_shader(source, stage):
    # UAM follows OpenGL's GLSL syntax. The existing Vulkan emitter already
    # has matching stage locations, [0,1] depth and explicit std140 bindings.
    source = re.sub(r'(?m)^#version 450$', '#version 460', source, count=1)
    source = source.replace('set = 0, ', '')
    if stage == 'vert':
        # The replay issues exactly one instance. UAM's uniform blocks use
        # graphics constant buffers, so bind just the first instance's c[].
        source = source.replace('192 * 16', '192').replace('gl_InstanceIndex', '0')
        source = source.replace('uniform vec4 u_ffp[84];',
                                'layout(std140, binding = 7) uniform Lighting { vec4 u_ffp[84]; };')
        # libdeko3d 0.5.0's clip-space Y points up with an upper-left origin.
        end = source.rindex('}')
        source = source[:end] + '    gl_Position.y = -gl_Position.y;\n' + source[end:]
    return source


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('capture', type=Path, help='nv2a-draw-NN.bin from the game run')
    args = parser.parse_args()
    capture = args.capture.resolve(strict=True)
    if capture.suffix != '.bin':
        parser.error('expected an NV2A capture with a .bin extension')
    raw = capture.read_bytes()
    sources = {stage: capture.with_suffix('.' + stage).read_bytes() for stage in ('vert', 'frag')}
    uam = ws.paths()['dkp'] / 'tools/bin/uam.exe'
    uam_hash = ws.digest(uam)
    expected_uam = json.loads((ws.ROOT / 'config/dependencies.lock.json').read_text())['tool_binaries']['uam']['sha256']
    if uam_hash != expected_uam:
        raise RuntimeError(f'UAM identity changed: {uam}')
    inputs = {
        'draw': sha256(raw).hexdigest(),
        **{stage: sha256(source).hexdigest() for stage, source in sources.items()},
        'uam': uam_hash,
        'preparer': ws.digest(Path(__file__)),
    }
    identity = sha256(json.dumps(inputs, sort_keys=True).encode()).hexdigest()
    output = ws.ROOT / 'build/switch-workspace/draw-replay' / identity
    output.parent.mkdir(parents=True, exist_ok=True)
    with tempfile.TemporaryDirectory(dir=output.parent) as scratch:
        staged = Path(scratch)
        for stage, source in sources.items():
            converted = staged / f'nv2a-replay.{stage}'
            converted.write_text(deko_shader(source.decode('utf-8'), stage), encoding='utf-8')
            subprocess.run(['rtk', 'proxy', str(uam), '-s', stage,
                            '-o', str(converted.with_suffix(f'.{stage}.dksh')),
                            str(converted)], check=True)
        (staged / 'nv2a-replay.bin').write_bytes(raw)
        files = {path.name: ws.digest(path) for path in staged.iterdir()}
        manifest = {'inputs': inputs, 'files': files}
        ws.write_json(staged / 'manifest.json', manifest)
        try:
            staged.rename(output)
        except FileExistsError:
            previous = json.loads((output / 'manifest.json').read_text())
            if previous != manifest or any(ws.digest(output / name) != digest for name, digest in files.items()):
                raise RuntimeError(f'Existing replay package differs: {output}')
    print(output)


if __name__ == '__main__':
    main()
