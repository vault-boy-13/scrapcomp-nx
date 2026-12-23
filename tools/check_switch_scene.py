"""Open the Scrapland Continue scene on Switch and monitor it without an agent."""

import argparse
from datetime import datetime, timezone
import json
import math
from pathlib import Path
from statistics import median, quantiles
import subprocess
import time
from urllib.parse import urlencode

ROOT = Path(__file__).resolve().parents[1]
REFERENCES = ROOT / 'runs/switch/20261210-tunnel-smear/20261210T145121Z'
PAUSE_REFERENCE = ROOT / 'runs/switch/20261210-pause-crash/20261210T185811Z/pause-menu.jpg'
TITLE = '05b90bc1ffe0d000'
APP = '/switch/scrapcomp-nx/'
WIDTH, HEIGHT = 320, 180
SCREENS = {
    'title': ('startup.jpg', (68, 150, 247, 158), 0.58),
    'single_player': ('menu-main.jpg', (119, 86, 199, 96), 0.57),
    'continue': ('menu-single.jpg', (120, 97, 200, 107), 0.57),
    'ship_controls': ('continue-030.jpg', (84, 25, 238, 35), 0.60),
    'scene': ('tutorial-dismiss.jpg', (24, 16, 68, 44), 0.65),
}


def gray(jpeg):
    args = ['rtk', 'proxy', 'ffmpeg', '-hide_banner', '-loglevel', 'error', '-i', 'pipe:0',
            '-vf', f'scale={WIDTH}:{HEIGHT}', '-frames:v', '1', '-pix_fmt', 'gray',
            '-f', 'rawvideo', 'pipe:1']
    raw = subprocess.run(args, input=jpeg, stdout=subprocess.PIPE, check=True, timeout=15).stdout
    if len(raw) != WIDTH * HEIGHT:
        raise RuntimeError('Invalid Switch screenshot')
    return raw


def edges(frame, region, dx=0, dy=0):
    x0, y0, x1, y1 = region
    indices = ((y + dy) * WIDTH + x + dx for y in range(y0, y1) for x in range(x0, x1))
    return [4 * frame[i] - frame[i - 2] - frame[i + 2]
            - frame[i - 2 * WIDTH] - frame[i + 2 * WIDTH] for i in indices]


def resemblance(frame, region, expected):
    norm = sum(v * v for v in expected)
    best = 0.0
    for dx, dy in ((0, 0), (-1, 0), (1, 0), (0, -1), (0, 1)):
        observed = edges(frame, region, dx, dy)
        divisor = math.sqrt(norm * sum(v * v for v in observed))
        if divisor:
            best = max(best, sum(a * b for a, b in zip(expected, observed)) / divisor)
    return best


def edge_smear(frame):
    # A sampled edge repeats vertically along the bottom and horizontally
    # at the right. Look beyond the HUD rectangles in the recorded scene.
    bottom = [y * WIDTH + x for y in range(170, 179) for x in range(35, 285)]
    right = [y * WIDTH + x for y in range(64, 124) for x in range(302, 319)]
    return (quantiles((abs(frame[i] - frame[i - WIDTH]) for i in bottom), n=10)[-1] <= 1
            and quantiles((abs(frame[i] - frame[i - 1]) for i in bottom), n=10)[-1] >= 5
            and quantiles((abs(frame[i] - frame[i - 1]) for i in right), n=10)[-1] <= 1
            and median(abs(frame[i] - frame[i - WIDTH]) for i in right) >= 3)


def request(host, endpoint, body=None, timeout=10):
    args = ['rtk', 'proxy', 'curl.exe', '--noproxy', '*', '-fsS', '--max-time', str(timeout)]
    data = None
    if body is None:
        args += ['--retry', '2', '--retry-all-errors']
    else:
        data = json.dumps(body).encode()
        args += ['-H', 'Content-Type: application/json', '--data-binary', '@-']
    return subprocess.run(args + [host + endpoint], input=data, stdout=subprocess.PIPE,
                          check=True, timeout=3 * timeout + 8).stdout


def tool(host, name, arguments):
    body = {'jsonrpc': '2.0', 'id': 1, 'method': 'tools/call',
            'params': {'name': name, 'arguments': arguments}}
    data = request(host, '/mcp', body)
    if data.startswith(b'event:'):
        data = next(line[6:] for line in data.splitlines() if line.startswith(b'data: '))
    response = json.loads(data)
    if 'error' in response or response.get('result', {}).get('isError'):
        raise RuntimeError(f'Switch command {name} failed: {response}')
    return response['result']


def tap(host, button):
    request(host, '/input/tap', {'buttons': [button], 'durationMs': 220})


def launch_from_home(host, references, out):
    alert_region = (74, 77, 245, 87)
    home_region = (33, 66, 84, 92)
    previous_alert = gray((references / 'dot-home.jpg').read_bytes())
    forwarder = gray((references / 'home-before-launch.jpg').read_bytes())
    screen = request(host, '/screenshot')
    if resemblance(gray(screen), alert_region, edges(previous_alert, alert_region)) >= 0.9:
        (out / 'system-alert.jpg').write_bytes(screen)
        tap(host, 'A')
        time.sleep(2)
        screen = request(host, '/screenshot')
    (out / 'home.jpg').write_bytes(screen)
    if resemblance(gray(screen), home_region, edges(forwarder, home_region)) < 0.88:
        raise RuntimeError('The Scrapland forwarder is not in the expected first HOME tile')
    request(host, '/input/touch', {'x': 235, 'y': 320})
    time.sleep(2)
    state = json.loads(request(host, '/process'))
    if not state['running']:
        try:
            screen = gray(request(host, '/screenshot'))
        except subprocess.CalledProcessError:
            return  # The display can be unavailable while a title starts.
        if resemblance(screen, home_region, edges(forwarder, home_region)) < 0.88:
            raise RuntimeError('HOME changed after selecting the forwarder')
        tap(host, 'A')
    elif state['titleId'] != TITLE:
        raise RuntimeError('Another title is running')


def collect_failure(host, out):
    requests = {
        'controlled-crash.log': '/files?' + urlencode({'path': APP + 'diag/crash.log'}),
        'recording-tail.log': '/files?' + urlencode({'path': APP + 'diag/recording.log', 'offset': -65536}),
        'legacy-stderr-tail.log': '/files?' + urlencode({'path': APP + 'stderr.log', 'offset': -65536}),
        'crash.json': '/diagnostics/crash?' + urlencode({'title_id': TITLE}),
        'deko-missing.nvpc': '/files?' + urlencode({'path': APP + 'diag/deko-missing.nvpc.latest'}),
        'uam-misses.nvpc': '/files?' + urlencode({'path': APP + 'diag/deko-uam/misses.nvpc'}),
    }
    for name, endpoint in requests.items():
        try:
            (out / name).write_bytes(request(host, endpoint))
        except (OSError, subprocess.SubprocessError) as error:
            print(f'{name}: {error}', flush=True)


def open_pause(host, reference, out, active, is_scene):
    region = (103, 74, 213, 84)
    expected = edges(gray(reference.read_bytes()), region)
    deadline = time.monotonic() + 45
    while time.monotonic() < deadline:
        state = json.loads(request(host, '/process'))
        if state != active:
            raise RuntimeError(f'Scrapland exited opening pause: {state}')
        jpeg = request(host, '/screenshot')
        raw = gray(jpeg)
        if resemblance(raw, region, expected) >= 0.65:
            (out / 'pause-menu.jpg').write_bytes(jpeg)
            print('Pause menu recognized.', flush=True)
            return
        # The opening dialogue can consume START until the ship is controllable.
        if is_scene(raw):
            tap(host, 'PLUS')
        time.sleep(5)
    (out / 'unmatched-pause.jpg').write_bytes(jpeg)
    raise RuntimeError('The pause menu did not appear')


def run(host, references, out, seconds, sleep_on_success, pause_reference=None):
    masks = {name: edges(gray((references / file).read_bytes()), region)
             for name, (file, region, _) in SCREENS.items()}
    screen_for = lambda raw, name: resemblance(raw, SCREENS[name][1], masks[name])
    state = json.loads(request(host, '/process'))
    if not state['running']:
        launch_from_home(host, references, out)
        time.sleep(3)

    active = None
    deadline = time.monotonic() + 180
    completed = set()
    while time.monotonic() < deadline:
        state = json.loads(request(host, '/process'))
        if state['running'] and state['titleId'] != TITLE:
            raise RuntimeError('Another title is running')
        if active and state != active:
            raise RuntimeError(f'Scrapland exited during menu navigation: {state}')
        if not state['running']:
            time.sleep(4)
            continue
        active = state
        try:
            jpeg = request(host, '/screenshot')
        except subprocess.CalledProcessError:
            time.sleep(4)
            continue
        raw = gray(jpeg)
        if 'continue' in completed and screen_for(raw, 'scene') >= SCREENS['scene'][2]:
            (out / 'scene-start.jpg').write_bytes(jpeg)
            break
        for name, button in (('title', 'PLUS'), ('single_player', 'A'),
                             ('continue', 'A'), ('ship_controls', 'A')):
            if name in completed or screen_for(raw, name) < SCREENS[name][2]:
                continue
            if name == 'ship_controls' and 'continue' not in completed:
                continue
            (out / f'{name}.jpg').write_bytes(jpeg)
            tap(host, button)
            completed.add(name)
            print(f'{name}: {button}', flush=True)
            break
        else:
            (out / 'unmatched.jpg').write_bytes(jpeg)
        time.sleep(4)
    else:
        raise RuntimeError('The selected Continue scene was not recognized within 180 seconds')

    if pause_reference:
        open_pause(host, pause_reference, out, active,
                   lambda raw: screen_for(raw, 'scene') >= SCREENS['scene'][2])
    print(f'Monitoring PID {active["pid"]} for {seconds} seconds.', flush=True)
    start = time.monotonic()
    smear = []
    for elapsed in sorted(set(range(0, seconds, 15)) | {seconds}):
        time.sleep(max(0, start + elapsed - time.monotonic()))
        state = json.loads(request(host, '/process'))
        if state != active:
            raise RuntimeError(f'Scrapland exited at {elapsed}s: {state}')
        jpeg = request(host, '/screenshot')
        (out / f'scene-{elapsed:03d}.jpg').write_bytes(jpeg)
        if not pause_reference and edge_smear(gray(jpeg)):
            smear.append(elapsed)
    (out / 'summary.json').write_text(
        json.dumps({'process': active, 'seconds': seconds, 'pause_verified': bool(pause_reference),
                    'edge_smear_seconds': None if pause_reference else smear}, indent=2),
        encoding='utf-8')
    if len(smear) >= 2:
        print(f'Repeated edge smear at {smear}. Switch left awake.', flush=True)
        return 2
    if sleep_on_success:
        receipt = tool(host, 'sleep', {})
        (out / 'sleep.json').write_text(json.dumps(receipt), encoding='utf-8')
        print('Switch sleep command accepted.', flush=True)
    else:
        print('Scene check finished.', flush=True)
    return 0


def add_host_argument(parser):
    local = ROOT / 'config/workspace.local.json'
    config = json.loads(local.read_text(encoding='utf-8')) if local.exists() else {}
    parser.add_argument('--host', default=config.get('switch_host'),
                        help='Switch diagnostic endpoint, e.g. http://switch.local:4150')


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    add_host_argument(parser)
    parser.add_argument('--references', type=Path, default=REFERENCES)
    parser.add_argument('--seconds', type=int, default=180)
    parser.add_argument('--pause', action='store_true', help='Open the pause menu before monitoring')
    parser.add_argument('--pause-reference', type=Path, default=PAUSE_REFERENCE)
    parser.add_argument('--sleep-on-success', action='store_true')
    args = parser.parse_args()
    if not args.host:
        parser.error("--host or switch_host in config/workspace.local.json is required")
    if args.seconds < 60:
        parser.error('--seconds must be at least 60')
    out = ROOT / 'runs/switch/continue-check' / datetime.now(timezone.utc).strftime('%Y%m%dT%H%M%SZ')
    out.mkdir(parents=True)
    print(f'Evidence: {out}', flush=True)
    host = args.host.rstrip('/')
    try:
        return run(host, args.references, out, args.seconds, args.sleep_on_success,
                   args.pause_reference if args.pause else None)
    except (OSError, RuntimeError, subprocess.SubprocessError) as error:
        (out / 'error.txt').write_text(str(error), encoding='utf-8')
        print(error, flush=True)
        collect_failure(host, out)
        return 1


if __name__ == '__main__':
    raise SystemExit(main())
