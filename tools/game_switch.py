"""Build the ARM64 Scrapland game NRO and preserve matching local symbols."""
from datetime import datetime, timezone
import json
import os
from pathlib import Path
import shutil
import re

import workspace as ws
from fetch_xemu_dsp import (
    SWITCH_DEST, SWITCH_FILES, fetch as fetch_dsp, prepare_switch_interpreter, switch_patches,
)
from game_host import input_inventory, prepare

ROOT = ws.ROOT
BUILD = ROOT / 'build/switch-game'
STEM = 'scrapcomp_switch'
OUTPUTS = (STEM + '.nro', STEM + '.elf', STEM + '.map')


def build_inputs(base, gp_aot=False, runtime_uam=False):
    paths = [ROOT / path for path in (
        'CMakeLists.txt', 'cmake/RealDsp.cmake', 'cmake/SwitchGame.cmake',
        'cmake/SwitchSkinning.cmake', 'cmake/SwitchVertexStreams.cmake',
        'cmake/SwitchGuestFast.cmake', 'cmake/SwitchProfiles.cmake',
        'tools/switch_identity.py', 'tools/scene_catalog.py', 'tools/switch_profiles.py',
        'tools/prepare_deko_replay.py', 'tools/room_geometry.py',
        'config/scrapland/scene_overrides.json', 'original/Default.xbe',
        'original/UDATA/454c0001/TitleImage.xbx', 'original/Data.packed',
        'cmake/switch-toolchain.cmake', 'tools/build-switch.sh',
        'tools/game_switch.py', 'tools/game_host.py', 'tools/workspace.py',
        'tools/fetch_xemu_dsp.py',
        'config/scrapland/image.json',
        'config/dependencies.lock.json', 'config/xemu-dsp.lock.json',
        'runtime/xboxrecomp/.workspace-source.json', 'runtime/xboxrecomp/CMakeLists.txt',
    )]
    paths += [SWITCH_DEST / relative for relative in SWITCH_FILES]
    paths += switch_patches()
    if gp_aot:
        paths += [SWITCH_DEST / 'gp_aot_blocks.inc', ROOT / 'tools/generate_gp_aot.py']
    paths += [path for subtree in ('src/runtime', 'src/audio', 'src/platform/switch',
                                  'runtime/xboxrecomp/src', 'runtime/xboxrecomp/include')
              for path in (ROOT / subtree).rglob('*') if path.is_file()]
    if runtime_uam:
        paths += [ROOT / f'tools/uam/{name}' for name in ('adapt.py', 'build.py')]
        paths.append(ROOT / 'cmake/UamCacheIdentity.cmake')
    strict = base / 'switch-strict'
    prepared = json.loads((strict / 'manifest.json').read_text(encoding='utf-8'))
    paths += [base / 'codegen-manifest.json', strict / 'manifest.json']
    paths += [strict / name for name in prepared['files']]
    return {path.relative_to(ROOT).as_posix(): ws.digest(path) for path in sorted(paths)}


def build_location(environ=os.environ):
    setting = environ.get('SCRAP_SWITCH_RUNTIME_UAM', 'ON')
    if setting not in ('ON', 'OFF'):
        raise ValueError('SCRAP_SWITCH_RUNTIME_UAM must be ON or OFF')
    if setting == 'OFF':
        return False, BUILD, 'switch-game-build'
    name = environ.get('SCRAP_UAM_BUILD_NAME', 'switch-game-uam')
    if not re.fullmatch(r'switch-game-uam(?:-[a-z0-9][a-z0-9-]*)?', name):
        raise ValueError('SCRAP_UAM_BUILD_NAME must start with switch-game-uam and stay in build/')
    return True, ROOT / 'build' / name, name + '-build'


def build():
    runtime_uam, build_dir, build_log = build_location()
    fetch_dsp()
    prepare_switch_interpreter()
    base = prepare('switch')
    gp_aot = os.environ.get('SCRAP_GP_AOT') == 'ON'
    inputs = build_inputs(base, gp_aot, runtime_uam)
    dkp = ws.paths()['dkp'].resolve()
    env = os.environ.copy()
    env['DEVKITPRO'] = dkp.as_posix()
    env['SCRAP_SWITCH_RUNTIME_UAM'] = 'ON' if runtime_uam else 'OFF'
    env['SCRAP_GP_AOT'] = 'ON' if gp_aot else 'OFF'
    trace_xpp = env.get('SCRAP_SWITCH_TRACE_XPP') == '1'
    native_xmv = env.get('SCRAP_SWITCH_NATIVE_XMV') == 'ON'
    env['SCRAP_SWITCH_NATIVE_XMV'] = 'ON' if native_xmv else 'OFF'
    portlibs = dkp / 'portlibs/switch/lib'
    codec_archives = ('avcodec', 'swresample', 'avutil', 'dav1d', 'bz2', 'z') if native_xmv else ()
    codec_inputs = {name: ws.digest(portlibs / f'lib{name}.a') for name in codec_archives}
    uam_receipt = None
    if runtime_uam:
        from uam.build import build as build_uam
        proof = os.environ.get('SCRAP_UAM_VERIFIED_PROBE')
        uam_object = build_uam(dkp, fetch=not proof, reuse_probe=Path(proof).resolve() if proof else None)
        uam_receipt = json.loads(uam_object.with_name('manifest.json').read_text(encoding='utf-8'))
        env['SCRAP_UAM_RUNTIME_OBJECT'] = uam_object.as_posix()
    bash = dkp / 'msys2/usr/bin/bash.exe'
    ws.run([bash, '--noprofile', '--norc', ROOT / 'tools/build-switch.sh',
            base.relative_to(ROOT).as_posix(), 'ON' if trace_xpp else 'OFF'],
           name=build_log, env=env)
    if runtime_uam and ws.digest(uam_object) != uam_receipt['output_sha256']:
        raise RuntimeError('UAM object changed during compilation; rebuild')
    if build_inputs(base, gp_aot, runtime_uam) != inputs:
        raise RuntimeError('Switch inputs changed during compilation; rebuild')
    if any(ws.digest(portlibs / f'lib{name}.a') != digest for name, digest in codec_inputs.items()):
        raise RuntimeError('Native WMV2 libraries changed during compilation; rebuild')
    from switch_identity import verify
    verify(build_dir / (STEM + '.nro'))
    outputs = {name: ws.digest(build_dir / name) for name in OUTPUTS}
    build_id = outputs[STEM + '.nro']
    archive = ROOT / 'artifacts' / 'switch-game' / build_id / outputs[STEM + '.elf']
    archive.mkdir(parents=True, exist_ok=True)
    manifest = {
        'created_utc': datetime.now(timezone.utc).isoformat(),
        'xbe_sha256': ws.IMAGE['sha256'],
        'settings': {'nv2a_backends': ['deko3d', 'OpenGL'], 'default_nv2a_backend': 'deko3d',
                     'trace_xpp': trace_xpp, 'gp_aot': gp_aot, 'native_xmv': native_xmv,
                     'runtime_uam': runtime_uam},
        'codec_inputs': codec_inputs,
        'inputs': inputs,
        'outputs': outputs,
        'devkitpro': dkp.as_posix(),
        'toolchain': ws.capture([bash, '--noprofile', '--norc', '-c',
                                 'rtk proxy pacman -Q devkitA64 libnx switch-cmake switch-sdl2 switch-mesa deko3d']),
        'artifact_directory': archive.relative_to(ROOT).as_posix(),
    }
    for name, expected in outputs.items():
        shutil.copy2(build_dir / name, archive / name)
        if ws.digest(archive / name) != expected:
            raise RuntimeError(f'Artifact changed while archiving: {name}')
    if uam_receipt:
        manifest['uam_runtime'] = uam_receipt
        identity = (build_dir / 'scrap_uam_cache_identity.h').read_text(encoding='ascii')
        manifest['uam_cache_build'] = re.search(r'"([0-9a-f]{64})"', identity)[1]
    shutil.copy2(ROOT / f'build/logs/{build_log}.log', archive / 'build.log')
    ws.write_json(archive / 'manifest.json', manifest)
    ws.write_json(build_dir / 'manifest.json', manifest)
    print(json.dumps(outputs, indent=2))


def stage_emulator():
    base = ROOT / 'generated' / ws.IMAGE['sha256'][:16]
    runtime_uam, build_dir, _ = build_location()
    manifest = json.loads((build_dir / 'manifest.json').read_text(encoding='utf-8'))
    if manifest['inputs'] != build_inputs(base, manifest['settings'].get('gp_aot', False), runtime_uam):
        raise RuntimeError('Switch build inputs changed; run build-game-switch')
    archive = ROOT / manifest['artifact_directory']
    if any(ws.digest(archive / name) != manifest['outputs'][name] for name in OUTPUTS):
        raise RuntimeError('Archived Switch artifacts differ from the build manifest')

    ws.emu_prepare(stage_probes=False)
    destination = ROOT / '.cache/ryubing-workspace/sdcard/switch/scrapcomp-nx'
    game = destination / 'game'
    game.mkdir(parents=True, exist_ok=True)
    inventory = input_inventory()
    xbe = ws.IMAGE['path'].removeprefix('original/')
    if inventory[xbe]['sha256'] != ws.IMAGE['sha256']:
        raise RuntimeError('Original game XBE does not match the built image')
    staged_paths = {p.relative_to(game).as_posix() for p in game.rglob('*') if p.is_file()}
    unexpected = sorted(staged_paths - inventory.keys())
    if unexpected:
        raise RuntimeError('Unexpected files in emulator game directory: ' + ', '.join(unexpected))
    for relative, entry in inventory.items():
        target = game / relative
        expected = entry['sha256']
        if target.is_file() and target.stat().st_size == entry['size'] and ws.digest(target) == expected:
            continue
        target.parent.mkdir(parents=True, exist_ok=True)
        shutil.copy2(ROOT / 'original' / relative, target)
        if ws.digest(target) != expected:
            raise RuntimeError(f'Original data changed while staging: {relative}')

    nro = STEM + '.nro'
    shutil.copy2(archive / nro, destination / nro)
    if ws.digest(destination / nro) != manifest['outputs'][nro]:
        raise RuntimeError('Staged NRO hash mismatch')
    ws.write_json(destination / 'manifest.json', {'build': manifest, 'disc_input': inventory})
