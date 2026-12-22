"""Build, deploy, open Continue, and capture Scrapland frame times on Switch."""

import argparse
from datetime import datetime, timezone
import json
import msvcrt
import os
from pathlib import Path
from statistics import median
import struct
import subprocess
import sys
import time
from urllib.parse import urlencode

import check_switch_scene as scene
from game_switch import ROOT, STEM, build_inputs, build_location, ws

RUNTIME_UAM, BUILD, _ = build_location()

REFERENCE = ROOT / 'runs/switch/20261210-stock-heavy/20261210T195013Z/scene.jpg'
RUNS = ROOT / 'runs/switch/performance'
FRAME_HEADERS = (8, 16, 24)
FRAME = struct.Struct('<QQIIIHH')
TICKS_PER_SECOND = 19_200_000
READ_LIMIT = 4096
NO_ALPHA_FILE = 'deko-fragments-no-alpha.bin'
STOCK_CLOCKS = {'cpuHz': 1_020_000_000, 'gpuHz': 307_200_000, 'emcHz': 1_331_200_000}


class ClockMismatch(RuntimeError):
    pass


def read_json(path):
    return json.loads(path.read_bytes())


def save_json(path, value):
    path.write_text(json.dumps(value, indent=2) + '\n', encoding='utf-8')


def artifact(manifest_path, live):
    manifest = read_json(manifest_path) if manifest_path.is_file() else {}
    if manifest_path == BUILD / 'manifest.json' and not live:
        settings = {'gp_aot': True, 'native_xmv': True, 'trace_xpp': False,
                    'runtime_uam': RUNTIME_UAM}
        base = ROOT / 'generated' / ws.IMAGE['sha256'][:16]
        try:
            reusable = (all(manifest.get('settings', {}).get(key) == value
                            for key, value in settings.items())
                        and manifest['inputs'] == build_inputs(base, gp_aot=True, runtime_uam=RUNTIME_UAM))
        except FileNotFoundError:
            reusable = False
        if not reusable:
            print('Building changed Switch inputs.', flush=True)
            env = {**os.environ, 'SCRAP_GP_AOT': 'ON', 'SCRAP_SWITCH_NATIVE_XMV': 'ON',
                   'SCRAP_SWITCH_TRACE_XPP': '0'}
            subprocess.run(['rtk', 'proxy', sys.executable, '-B', '-u',
                            'tools/workspace.py', 'build-game-switch'],
                           cwd=ROOT, env=env, check=True)
            manifest = read_json(manifest_path)
    if not manifest:
        raise RuntimeError(f'Missing build manifest: {manifest_path}')
    archive = ROOT / manifest['artifact_directory']
    nro, elf = (archive / (STEM + suffix) for suffix in ('.nro', '.elf'))
    for file in (nro, elf):
        if ws.digest(file) != manifest['outputs'][file.name]:
            raise RuntimeError(f'Artifact hash mismatch: {file}')
    nm = Path(manifest['devkitpro']) / 'devkitA64/bin/aarch64-none-elf-nm.exe'
    lines = subprocess.check_output(
        ['rtk', 'proxy', str(nm), '-S', '--defined-only', '--format=posix', str(elf)],
        text=True,
    ).splitlines()
    for line in lines:
        fields = line.split()
        if len(fields) == 4 and fields[0] == 'deko_frame_timings':
            symbol = tuple(int(value, 16) for value in fields[2:])
            break
    else:
        raise RuntimeError('This NRO has no frame timing buffer')
    return manifest, nro, symbol


def sd_url(endpoint, name):
    return endpoint + '?' + urlencode({'path': scene.APP + name})


def get(host, endpoint, body=None, timeout=8):
    return json.loads(scene.request(host, endpoint, body, timeout=timeout))


def optional_file_hash(host, name):
    result = subprocess.check_output(
        ['rtk', 'proxy', 'curl.exe', '--noproxy', '*', '-sS', '--max-time', '40',
         '-w', '\n%{http_code}', host + sd_url('/files/hash', name)],
        timeout=45,
    )
    body, status = result.rsplit(b'\n', 1)
    if status == b'404':
        return None
    if status != b'200':
        raise RuntimeError(f'Cannot verify {name} on the Switch: HTTP {status.decode()}')
    return json.loads(body)


def file_hash(host, name):
    return get(host, sd_url('/files/hash', name), timeout=40)


def upload(host, local_path, name, expected):
    address = host + sd_url('/files', name)
    cmd = ['rtk', 'proxy', 'curl.exe', '--noproxy', '*', '--fail-with-body',
           '-sS', '--max-time', '180', '-T', str(local_path), address]
    for attempt in range(2):
        result = subprocess.run(cmd, capture_output=True, timeout=185)
        receipt = optional_file_hash(host, name)
        if receipt and receipt['hash'] == expected:
            return receipt
        if attempt:
            raise RuntimeError(f'Switch upload did not verify: {result.stderr!r}')


def close_game(host, active, references, out):
    if get(host, '/process') != active or active.get('titleId') != scene.TITLE:
        raise RuntimeError('The active title changed before closing Scrapland')
    scene.tap(host, 'HOME')
    time.sleep(2)
    jpeg = scene.request(host, '/screenshot')
    (out / 'home-before-close.jpg').write_bytes(jpeg)
    region = (33, 66, 84, 92)
    template = scene.edges(scene.gray((references / 'home-before-launch.jpg').read_bytes()), region)
    if scene.resemblance(scene.gray(jpeg), region, template) < 0.88:
        raise RuntimeError('The Scrapland HOME tile could not be verified')
    scene.tap(host, 'X')
    time.sleep(1)
    scene.tap(host, 'A')
    time.sleep(3)
    if get(host, '/process')['running']:
        raise RuntimeError('Closing Scrapland through HOME did not finish')


def peek(host, address, size):
    if not 0 < size <= READ_LIMIT:
        raise ValueError(f'Invalid memory read size: {size}')
    body = {'address': hex(address), 'base': 'absolute', 'size': size}
    reply = get(host, '/memory/peek', body)
    if not reply.get('ok'):
        raise RuntimeError(f'Frame timing read failed: {reply}')
    data = bytes.fromhex(reply.get('data') or reply['hex'])
    if len(data) != size:
        raise RuntimeError('Frame timing read returned a short buffer')
    return data


def query(host, address):
    return get(host, '/memory/query?' + urlencode({'address': hex(address), 'base': 'absolute'}))


def locate_buffer(host, nro, symbol, active):
    with nro.open('rb') as binary:
        header = binary.read(128)
    text_size = struct.unpack_from('<I', header, 36)[0]
    layout = get(host, '/memory/layout')
    if layout['pid'] != active['pid']:
        raise RuntimeError('The running title changed before measuring')
    heap = int(layout['heapBase'], 16)
    heap_end = heap + layout['heapSize']
    for address, limit in ((heap_end, 1 << 39), (int(layout['mainBase'], 16), heap)):
        for _ in range(192):
            if address >= limit:
                break
            region = query(host, address)
            start = int(region['regionAddress'], 16)
            size = region['regionSize']
            if region['executable'] and size == text_size and peek(host, start, 128)[16:104] == header[16:104]:
                buffer = start + symbol[0]
                data = query(host, buffer)
                data_end = int(data['regionAddress'], 16) + data['regionSize']
                if not data['readable'] or buffer + symbol[1] > data_end:
                    raise RuntimeError('Timing buffer extends beyond the verified readable mapping')
                return buffer
            address = start + size
    raise RuntimeError('The running executable does not match the selected NRO')


def read_records(host, address, size, first, last):
    capacity, header = divmod(size, FRAME.size)
    if header not in FRAME_HEADERS or not 1 <= last - first < capacity or first == 0:
        raise RuntimeError(f'Frame counter stalled or exceeded timing retention: {first} → {last}')
    while first <= last:
        slot = (first - 1) % capacity
        count = min(last - first + 1, capacity - slot, READ_LIMIT // FRAME.size)
        data = peek(host, address + header + slot * FRAME.size, count * FRAME.size)
        for record in FRAME.iter_unpack(data):
            if record[2] != first:
                raise RuntimeError('Timing records changed during capture')
            yield record
            first += 1


def summarize(records, wall_seconds):
    intervals = [(b[0] - a[0]) * 1000 / TICKS_PER_SECOND for a, b in zip(records, records[1:])]
    if not intervals or min(intervals) <= 0:
        raise RuntimeError('Frame timestamps are not increasing')
    ordered = sorted(intervals)
    frames = len(intervals)
    first, last = records[0], records[-1]
    return {
        'frames': frames,
        'seconds': sum(intervals) / 1000,
        'wall_seconds': wall_seconds,
        'fps': 1000 * frames / sum(intervals),
        'wall_fps': frames / wall_seconds,
        'median_ms': median(intervals),
        'p95_ms': ordered[(95 * frames + 99) // 100 - 1],
        'p99_ms': ordered[(99 * frames + 99) // 100 - 1],
        'max_ms': ordered[-1],
        'frames_over_100ms': sum(ms > 100 for ms in intervals),
        'frames_over_200ms': sum(ms > 200 for ms in intervals),
        'draws_per_frame': ((last[3] - first[3]) & 0xFFFFFFFF) / frames,
        'submissions_per_frame': ((last[4] - first[4]) & 0xFFFFFFFF) / frames,
        'fence_wait_ms_per_frame': (last[1] - first[1]) * 1000 / TICKS_PER_SECOND / frames,
        'render_sizes': sorted({record[5:] for record in records}),
    }


def wait_for_clocks(host, active, expected):
    deadline = time.monotonic() + 45
    while True:
        telemetry = get(host, '/telemetry')
        if telemetry['process'] != active:
            raise RuntimeError('The game exited before the timed window')
        if expected is None or telemetry['clocks'] == expected:
            return telemetry
        if time.monotonic() >= deadline:
            raise ClockMismatch(f'Stock handheld clocks did not settle: {telemetry["clocks"]}')
        time.sleep(3)


def measure(host, out, nro, symbol, active, seconds, expected_clocks=None, capture=None):
    wait_for_clocks(host, active, expected_clocks)
    address = locate_buffer(host, nro, symbol, active)
    initial = wait_for_clocks(host, active, expected_clocks)
    failures = {}

    def screenshot(label):
        try:
            data = scene.request(host, '/screenshot')
            raw = scene.gray(data)
            (out / f'{label}.jpg').write_bytes(data)
            return raw
        except (OSError, RuntimeError, ValueError, subprocess.CalledProcessError) as error:
            failures[label] = str(error)
            return None

    before = screenshot('before')
    header = symbol[1] % FRAME.size
    if header not in FRAME_HEADERS:
        raise RuntimeError(f'Unsupported frame timing header size: {header}')
    counters = struct.Struct('<' + 'I' * (header // 4))
    if capture:
        capture(True)
    start, no_alpha_before, *before_counters = counters.unpack(peek(host, address, header))
    print(f'Measuring {seconds:g} s on PID {active["pid"]}.', flush=True)
    now = time.monotonic()
    time.sleep(seconds)
    stop, no_alpha_after, *after_counters = counters.unpack(peek(host, address, header))
    elapsed = time.monotonic() - now
    if capture:
        capture(False)
    final = get(host, '/telemetry')
    save_json(out / 'telemetry.json', {'start': initial, 'end': final})
    if final['process'] != active:
        raise RuntimeError('The game exited during the timed window')
    if final['clocks'] != initial['clocks']:
        raise ClockMismatch('Switch clocks changed during the timed window')
    records = list(read_records(host, address, symbol[1], start, stop))
    save_json(out / 'frames.json', records)
    after = screenshot('after')
    smear = [name for name, raw in (('before', before), ('after', after))
             if raw is not None and scene.edge_smear(raw)]
    metrics = summarize(records, elapsed)
    metrics['no_alpha_draws_per_frame'] = ((no_alpha_after - no_alpha_before) & 0xFFFFFFFF) / metrics['frames']
    if after_counters:
        metrics['depth_only_draws_per_frame'] = ((after_counters[0] - before_counters[0]) & 0xFFFFFFFF) / metrics['frames']
        metrics['unchanged_state_skips_per_frame'] = ((after_counters[1] - before_counters[1]) & 0xFFFFFFFF) / metrics['frames']
    if len(before_counters) >= 3:
        metrics['shadow_pairs_per_frame'] = ((after_counters[2] - before_counters[2]) & 0xFFFFFFFF) / metrics['frames']
        metrics['shadow_queued_per_frame'] = ((after_counters[3] - before_counters[3]) & 0xFFFFFFFF) / metrics['frames']
    visual_check = 'unavailable' if failures else 'repeat_edge_smear' if len(smear) == 2 else 'passed'
    return {'metrics': metrics, 'clocks': final['clocks'],
            'process': active, 'edge_smear': smear, 'screenshot_errors': failures,
            'check': visual_check}


def previous_comparable(out, report):
    if report['check'] != 'passed':
        return None
    current = report['metrics']
    # Check architectural landmarks to either side of the animated actors
    # and rotating objective arrow in the Continue view.
    regions = ((64, 25, 118, 62), (205, 22, 279, 70))
    observed = None
    for path in sorted(RUNS.glob('*/report.json'), reverse=True):
        try:
            baseline = read_json(path)
        except (OSError, ValueError):
            continue
        if (baseline.get('frame_chain') or baseline['check'] != 'passed'
                or baseline['nro_sha256'] == report['nro_sha256']
                or baseline['shader_sha256'] != report['shader_sha256']
                or baseline['clocks'] != report['clocks']):
            continue
        old = baseline['metrics']
        if (old['render_sizes'] != [list(size) for size in current['render_sizes']]
                or abs(old['draws_per_frame'] - current['draws_per_frame'])
                > 0.05 * current['draws_per_frame']):
            continue
        if observed is None:
            try:
                observed = scene.gray((out / 'before.jpg').read_bytes())
            except (OSError, RuntimeError, ValueError, subprocess.SubprocessError):
                return None
        try:
            reference = scene.gray((path.parent / 'before.jpg').read_bytes())
        except (OSError, RuntimeError, ValueError, subprocess.SubprocessError):
            continue
        scores = [scene.resemblance(observed, region, scene.edges(reference, region))
                  for region in regions]
        if min(scores) < 0.8:
            continue
        return {'report': path.relative_to(ROOT).as_posix(),
                'landmark_scores': scores,
                'fps_percent': (current['fps'] / old['fps'] - 1) * 100,
                'p95_ms_delta': current['p95_ms'] - old['p95_ms'],
                'p99_ms_delta': current['p99_ms'] - old['p99_ms']}
    return None


def run(args, out):
    host = args.host.rstrip('/')
    manifest, nro, symbol = artifact(args.manifest, args.live)
    expected = manifest['outputs'][nro.name]
    installed = file_hash(host, nro.name)
    no_alpha_receipt = optional_file_hash(host, NO_ALPHA_FILE)
    no_alpha_expected = ws.digest(args.no_alpha_shaders) if args.no_alpha_shaders else None
    no_alpha_changed = no_alpha_expected and (not no_alpha_receipt or no_alpha_receipt['hash'] != no_alpha_expected)
    active = get(host, '/process')
    if active['running'] and active.get('titleId') != scene.TITLE:
        raise RuntimeError('Another title is running on the Switch')
    changed = installed['hash'] != expected
    if args.live and (changed or not active['running']):
        raise RuntimeError('--live requires the selected NRO already running on Switch')
    launch = changed or no_alpha_changed or args.restart or not active['running']
    navigate = launch or args.continue_menu
    if launch and active['running']:
        close_game(host, active, args.references, out)
    if no_alpha_changed:
        print(f'Uploading {NO_ALPHA_FILE} {no_alpha_expected[:12]}.', flush=True)
        no_alpha_receipt = upload(host, args.no_alpha_shaders, NO_ALPHA_FILE, no_alpha_expected)
    if changed:
        print(f'Uploading {expected[:12]}.', flush=True)
        installed = upload(host, nro, nro.name, expected)
    shaders = file_hash(host, 'deko-shaders.bin')
    save_json(out / 'artifacts.json', {'nro': installed, 'elf_sha256': manifest['outputs'][STEM + '.elf'],
                                     'shaders': shaders, 'no_alpha_shaders': no_alpha_receipt})
    if navigate:
        scene.SCREENS['scene'] = (args.scene_reference, (256, 16, 292, 43), 0.60)
        if scene.run(host, args.references, out, 0, False):
            raise RuntimeError('The Continue scene failed its startup check')
        active = get(host, '/process')
        time.sleep(args.settle)
    if not active['running'] or active['titleId'] != scene.TITLE:
        raise RuntimeError('Scrapland is no longer active')
    if args.frame_chain:
        from switch_frame_chain import capture_chain
        report = capture_chain(sys.modules[__name__], host, out, manifest, nro, symbol, active,
                               args.seconds, args.stream_ranges)
    else:
        report = measure(host, out, nro, symbol, active, args.seconds, STOCK_CLOCKS if args.stock else None)
    report.update(nro_sha256=expected, shader_sha256=shaders['hash'],
                  no_alpha_shader_sha256=no_alpha_receipt['hash'] if no_alpha_receipt else None,
                  route='continue' if navigate else 'live')
    report['baseline'] = None if args.frame_chain else previous_comparable(out, report)
    save_json(out / 'report.json', report)
    print(json.dumps(report, indent=2), flush=True)
    return 0 if report['check'] == 'passed' else 2


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    scene.add_host_argument(parser)
    parser.add_argument('--manifest', type=Path, default=BUILD / 'manifest.json')
    parser.add_argument('--references', type=Path, default=scene.REFERENCES)
    parser.add_argument('--scene-reference', type=Path, default=REFERENCE)
    parser.add_argument('--no-alpha-shaders', type=Path, help='Deploy a compiled no-alpha shader library')
    parser.add_argument('--seconds', type=float, default=12)
    parser.add_argument('--settle', type=float, default=5)
    parser.add_argument('--stock', action='store_true', help='Accept only 1020/307.2/1331.2 MHz handheld clocks')
    parser.add_argument('--frame-chain', action='store_true', help='Stock control then linked trace (3–4 s each)')
    parser.add_argument('--stream-ranges', action='store_true', help='Include dynamic VB lock and PFIFO upload ranges')
    mode = parser.add_mutually_exclusive_group()
    mode.add_argument('--live', action='store_true', help='Measure the running NRO without building or sending input')
    mode.add_argument('--restart', action='store_true', help='Reload Continue even if the NRO already matches')
    mode.add_argument('--continue', dest='continue_menu', action='store_true',
                      help='Resume navigating the active title or menu to Continue')
    args = parser.parse_args()
    if not args.host:
        parser.error("--host or switch_host in config/workspace.local.json is required")
    if args.stream_ranges and not args.frame_chain:
        parser.error('--stream-ranges requires --frame-chain')
    if args.frame_chain and not 3 <= args.seconds <= 4:
        parser.error('--frame-chain requires --seconds 3 or 4')
    if args.frame_chain:
        from switch_frame_chain import trace_request
        scene.request = trace_request
    if not 3 <= args.seconds <= 15 or not 0 <= args.settle <= 30:
        parser.error('Use 3–15 seconds for the sample and 0–30 seconds to settle')
    if args.live and args.no_alpha_shaders:
        parser.error('--live cannot deploy a shader library')
    args.manifest = args.manifest.resolve()
    args.scene_reference = args.scene_reference.resolve()
    out = RUNS / datetime.now(timezone.utc).strftime('%Y%m%dT%H%M%S.%fZ')
    out.mkdir(parents=True)
    print(f'Evidence: {out}', flush=True)
    try:
        with (RUNS / '.lock').open('a+b') as lock:
            lock.seek(0)
            try:
                msvcrt.locking(lock.fileno(), msvcrt.LK_NBLCK, 1)
            except OSError as error:
                raise RuntimeError('Another Switch performance cycle is already running') from error
            return run(args, out)
    except (OSError, RuntimeError, subprocess.SubprocessError) as error:
        (out / 'error.txt').write_text(str(error), encoding='utf-8')
        print(str(error), file=sys.stderr, flush=True)
        if (out / 'artifacts.json').exists() and not isinstance(error, ClockMismatch):
            scene.collect_failure(args.host, out)
        return 1


if __name__ == '__main__':
    raise SystemExit(main())

