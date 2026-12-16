"""Build a local DKSH library from NV2A program-cache records."""
import argparse
import hashlib
import json
from pathlib import Path
import re
import struct
import subprocess
import tempfile

import workspace as ws
from prepare_deko_replay import deko_shader


def fragment_shader(source, early_depth=False):
    # Keep the GL emitter's NV2A combiner and bump-map math. Supply explicit
    # interfaces for UAM matching the vertex emitter and FragmentUniforms.
    declarations, separator, body = source.partition('void main() {\n')
    if not separator or not declarations.startswith('#version 330 core\n'):
        raise RuntimeError('Unexpected fragment shader interface')
    varyings = ('vD0', 'vD1', 'vT0', 'vT1', 'vT2', 'vT3', 'vFog')
    inputs = [f'layout(location = {i}) in {"float" if name == "vFog" else "vec4"} {name};'
              for i, name in enumerate(varyings)]
    samplers = [f'layout(binding = {i + 2}) uniform sampler2D t{i};' for i in range(4)]
    # Texture shade modes can still discard fragments after removing alpha
    # testing. Forced early tests would change their depth/stencil writes.
    early_tests = ('layout(early_fragment_tests) in;',) if early_depth and not re.search(
        r'\b(?:discard|gl_FragDepth|gl_SampleMask)\b', body) else ()
    return '\n'.join([
        '#version 460',
        *early_tests,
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


def vertex_usage(source):
    # This is the converted deko3d GLSL, with the instance base fixed at zero.
    inputs = re.compile(r'^layout\(location = (\d+)\) in vec4 v\1;$', re.M)
    declared = sorted(map(int, inputs.findall(source)))
    if declared != list(range(16)):
        return 0xffff, 192
    body = inputs.sub('', source)
    attributes = {int(i) for i in re.findall(r'\bv([0-9]|1[0-5])\b', body)}
    mask = sum(1 << slot for slot in attributes)
    uniform = 'uniform VsC { vec4 c[192]; };'
    if body.count(uniform) != 1:
        return mask, 192
    body = body.replace(uniform, '')
    # The generated raster snap helper shadows the array name with a vec2.
    snap_local = ('    vec2 c = f - vec2(greaterThan(f, vec2(0.5)));\n'
                  '    vec2 d = clamp(vec2(0.0), c - h, c + h - 1.0 / 64.0);\n')
    body = body.replace(snap_local, '', 1)
    reads = re.findall(r'\bc\s*\[\s*nv2a_ib\s*\+\s*(\d+)\s*\]', body)
    if (len(reads) != len(re.findall(r'\bc\b', body))
            or body.count('nv2a_ib = 0 * 192;') != 1
            or len(re.findall(r'\bnv2a_ib\b', body)) != len(reads) + 2):
        return mask, 192
    end = max(map(int, reads), default=0) + 1
    return mask, end if end <= 192 else 192


class ShaderCache:
    def __init__(self, uam, directory):
        self.uam = uam
        self.directory = directory
        self.directory.mkdir(parents=True, exist_ok=True)
        self.compiled = 0
        self.reused = 0

    def compile(self, glsl, source, stage):
        encoded = glsl.encode('utf-8')
        key = hashlib.sha256(stage.encode('ascii') + b'\0' + encoded).hexdigest()
        entry = self.directory / f'{key}.dksh'
        try:
            cached = entry.read_bytes()
        except FileNotFoundError:
            pass
        else:
            digest, payload = cached[:32], cached[32:]
            if payload.startswith(b'DKSH') and hashlib.sha256(payload).digest() == digest:
                self.reused += 1
                return payload

        source.write_bytes(encoded)
        binary = source.with_suffix(f'.{stage}.dksh')
        subprocess.run(['rtk', 'proxy', str(self.uam), '-s', stage, '-o', str(binary), str(source)],
                       check=True)
        payload = binary.read_bytes()
        if not payload.startswith(b'DKSH'):
            raise RuntimeError(f'UAM produced an invalid shader: {source}')
        with tempfile.TemporaryDirectory(dir=self.directory) as temporary:
            pending = Path(temporary) / entry.name
            pending.write_bytes(hashlib.sha256(payload).digest() + payload)
            pending.replace(entry)
        self.compiled += 1
        return payload


def build_no_alpha(cache, records, output):
    groups = {}
    for source in records:
        glsl = fragment_shader(source.read_text(encoding='utf-8'), early_depth=True)
        groups.setdefault(glsl, []).append(source)
    with output.open('wb') as result:
        result.write(struct.pack('<4sI', b'SDO1', len(groups)))
        for glsl, programs in groups.items():
            binary = cache.compile(glsl, programs[0], 'frag')
            result.write(struct.pack('<II', len(programs), len(binary)))
            for program in programs:
                result.write(struct.pack('<Q', int(program.stem, 16)))
            result.write(binary)
    print(f'{len(groups)} distinct no-alpha fragment shaders')


def build(caches, output, usage=False, no_alpha=False):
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
    shader_cache = ShaderCache(uam, root / 'build/deko-shader-cache' / expected_uam)
    output.parent.mkdir(parents=True, exist_ok=True)
    with tempfile.TemporaryDirectory(dir=output.parent) as temporary:
        work = Path(temporary)
        exporter = work / 'nv2a_shader_export.exe'
        ws.run([tools['host_compiler'], '/nologo', '/std:c11', '/O2', f'/I{shader}',
                f'/I{runtime}', f'/Fe:{exporter}', root / 'tools/nv2a_shader_export.c',
                runtime / 'nv2a_deko_shader.c', shader / 'gl_vsh.c', shader / 'gl_psh.c'],
               name='deko-shader-exporter', cwd=work, env=env)
        for cache in caches:
            subcommand = ['rtk', 'proxy', str(exporter), str(cache), str(work)]
            if no_alpha:
                subcommand.append('--no-alpha')
            subprocess.run(subcommand, check=True)
        records = sorted(work.glob('*.frag' if no_alpha else '*.vert'))
        if not records:
            raise RuntimeError('No shaders in the supplied caches')
        packed = work / output.name
        if no_alpha:
            build_no_alpha(shader_cache, records, packed)
            packed.replace(output)
            print(f'{shader_cache.compiled} shaders compiled, {shader_cache.reused} reused from disk')
            print(f'{len(records)} programs, SHA-256 {ws.digest(output)}, {output}')
            return
        compiled_sources = {}
        with packed.open('wb') as result:
            result.write(struct.pack('<4sI', b'SDU1' if usage else b'SDK2', len(records)))
            for vertex in records:
                compiled = []
                vertex_glsl = deko_shader(vertex.read_text(encoding='utf-8'), 'vert')
                for stage in ('vert', 'frag'):
                    source = vertex.with_suffix('.' + stage)
                    glsl = vertex_glsl if stage == 'vert' else fragment_shader(source.read_text(encoding='utf-8'))
                    key = stage, glsl
                    if key not in compiled_sources:
                        compiled_sources[key] = shader_cache.compile(glsl, source, stage)
                    compiled.append(compiled_sources[key])
                result.write(struct.pack('<QII', int(vertex.stem, 16), *map(len, compiled)))
                if usage:
                    result.write(struct.pack('<HH', *vertex_usage(vertex_glsl)))
                for binary in compiled:
                    result.write(binary)
        packed.replace(output)
    print(f'{shader_cache.compiled} shaders compiled, {shader_cache.reused} reused from disk')
    print(f'{len(records)} programs, SHA-256 {ws.digest(output)}, {output}')


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('cache', type=Path, nargs='+')
    parser.add_argument('--output', type=Path)
    mode = parser.add_mutually_exclusive_group()
    mode.add_argument('--usage', action='store_true', help='Include verified vertex usage metadata')
    mode.add_argument('--no-alpha', action='store_true', help='Build additional fragment shaders for alpha test ALWAYS')
    args = parser.parse_args()
    if not args.output:
        name = 'deko-fragments-no-alpha.bin' if args.no_alpha else 'deko-shaders.bin'
        args.output = ws.ROOT / 'build/switch-game' / name
    if args.usage and args.output.name == 'deko-shaders.bin':
        parser.error('Write the metadata library to deko-shaders-usage.bin')
    if args.no_alpha and args.output.name in ('deko-shaders.bin', 'deko-shaders-usage.bin'):
        parser.error('Write the no-alpha library to deko-fragments-no-alpha.bin')
    build(args.cache, args.output.resolve(), args.usage, args.no_alpha)


if __name__ == '__main__':
    main()
