"""Build a local DKSH library from NV2A program-cache records."""
import argparse
import json
from pathlib import Path
import struct
import subprocess
import tempfile

import workspace as ws
from prepare_deko_replay import deko_shader


def fragment_shader(source):
    # Keep the GL emitter's NV2A combiner and bump-map math. Supply explicit
    # interfaces for UAM matching the vertex emitter and FragmentUniforms.
    declarations, separator, body = source.partition('void main() {\n')
    if not separator or not declarations.startswith('#version 330 core\n'):
        raise RuntimeError('Unexpected fragment shader interface')
    varyings = ('vD0', 'vD1', 'vT0', 'vT1', 'vT2', 'vT3', 'vFog')
    inputs = [f'layout(location = {i}) in {"float" if name == "vFog" else "vec4"} {name};'
              for i, name in enumerate(varyings)]
    samplers = [f'layout(binding = {i + 2}) uniform sampler2D t{i};' for i in range(4)]
    return '\n'.join([
        '#version 460',
        *inputs,
        *samplers,
        'layout(std140, binding = 1) uniform FsU {',
        '    vec2 u_tscale[4];',
        '    vec4 u_c0[8]; vec4 u_c1[8];',
        '    vec4 u_fc0; vec4 u_fc1; vec4 u_fogcolor;',
        '    int u_alpha_func; float u_alpha_ref;',
        '    vec4 u_bump[4]; vec2 u_bump_lum[4];',
        '};',
        'layout(location = 0) out vec4 fragColor;',
        separator + body,
    ])


def build(caches, output):
    caches = [cache.resolve(strict=True) for cache in caches]
    tools = ws.paths()
    env = ws.vs_environment(tools)
    root = ws.ROOT
    shader = root / 'runtime/xboxrecomp/src/nv2a_gl'
    runtime = root / 'src/runtime'
    uam = tools['dkp'] / 'tools/bin/uam.exe'
    expected_uam = json.loads((root / 'config/dependencies.lock.json').read_text())['tool_binaries']['uam']['sha256']
    if ws.digest(uam) != expected_uam:
        raise RuntimeError(f'UAM identity changed: {uam}')
    output.parent.mkdir(parents=True, exist_ok=True)
    with tempfile.TemporaryDirectory(dir=output.parent) as temporary:
        work = Path(temporary)
        exporter = work / 'nv2a_shader_export.exe'
        ws.run([tools['host_compiler'], '/nologo', '/std:c11', '/O2', f'/I{shader}',
                f'/I{runtime}', f'/Fe:{exporter}', root / 'tools/nv2a_shader_export.c',
                runtime / 'nv2a_deko_shader.c', shader / 'gl_vsh.c', shader / 'gl_psh.c'],
               name='deko-shader-exporter', cwd=work, env=env)
        for cache in caches:
            subprocess.run(['rtk', 'proxy', str(exporter), str(cache), str(work)], check=True)
        records = sorted(work.glob('*.vert'))
        if not records:
            raise RuntimeError('No shaders in the supplied caches')
        packed = work / output.name
        with packed.open('wb') as result:
            result.write(struct.pack('<4sI', b'SDK2', len(records)))
            for vertex in records:
                compiled = []
                for stage in ('vert', 'frag'):
                    source = vertex.with_suffix('.' + stage)
                    glsl = source.read_text(encoding='utf-8')
                    glsl = deko_shader(glsl, stage) if stage == 'vert' else fragment_shader(glsl)
                    source.write_text(glsl, encoding='utf-8')
                    binary = source.with_suffix(f'.{stage}.dksh')
                    subprocess.run(['rtk', 'proxy', str(uam), '-s', stage,
                                    '-o', str(binary), str(source)], check=True)
                    compiled.append(binary.read_bytes())
                result.write(struct.pack('<QII', int(vertex.stem, 16), *map(len, compiled)))
                for binary in compiled:
                    result.write(binary)
        packed.replace(output)
    print(f'{len(records)} programs, SHA-256 {ws.digest(output)}, {output}')


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('cache', type=Path, nargs='+')
    parser.add_argument('--output', type=Path, default=ws.ROOT / 'build/switch-game/deko-shaders.bin')
    args = parser.parse_args()
    build(args.cache, args.output.resolve())


if __name__ == '__main__':
    main()
