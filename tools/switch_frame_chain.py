"""Short paired capture for check_switch_perf. Replay with analyze_switch_chain.py."""
import json
from pathlib import Path
import struct
import subprocess
import time
from urllib.request import build_opener, ProxyHandler, Request


def trace_request(host, endpoint, body=None, timeout=10):
    # Retry only reads and idempotent writes of the same diagnostic flag.
    http = build_opener(ProxyHandler({}))
    data = json.dumps(body).encode() if body is not None else None
    request = Request(host+endpoint, data=data, headers={'Content-Type': 'application/json'})
    for attempt in range(12):
        try:
            with http.open(request, timeout=timeout) as response:
                return response.read()
        except OSError:
            if attempt == 11 or (body is not None and endpoint not in ('/memory/peek', '/memory/poke')):
                raise
            time.sleep(1)

# sequence field, payload (all buffers have an 8-byte header)
RINGS = {'scrap_hitch_cpu': (3, '<3Q4I'), 'scrap_hitch_gpu': (4, '<4Q4I'),
         'scrap_hitch_thread_frames': (4, '<4Q2I'), 'scrap_gil_profile': (2, '<2Q4I')}
FLAGS = ['scrap_hitch_chain', 'scrap_gil_profile_enable', 'scrap_hitch_trace']


def capture_chain(p, host, out, manifest, nro, symbol, active, seconds, stream_ranges=False):
    rings, flags = RINGS.copy(), FLAGS.copy()
    if stream_ranges:
        rings.update(scrap_vb_locks=(2, '<2Q10I'), scrap_vb_reads=(2, '<2Q6I'))
        flags.insert(-1, 'scrap_vb_trace')
    nm = Path(manifest['devkitpro']) / 'devkitA64/bin/aarch64-none-elf-nm.exe'
    lines = subprocess.check_output(['rtk', 'proxy', str(nm), '-S', '--defined-only',
                                     '--format=posix', str(nro.with_suffix('.elf'))], text=True)
    base = p.locate_buffer(host, nro, symbol, active) - symbol[0]
    syms = {a: (base + int(b, 16), int(c, 16)) for line in lines.splitlines()
            if len(fields := line.split()) == 4 for a, _, b, c in [fields]}

    def read(key, n):
        addr, size = syms[key]
        if n > size:
            raise RuntimeError(key)
        return p.peek(host, addr, n)

    def toggle(key, on):
        addr, size = syms[key]
        if size not in (1, 4) or p.get(host, '/process') != active:
            raise RuntimeError('Trace target changed')
        data = int(on).to_bytes(size, 'little')
        if not p.get(host, '/memory/poke', dict(address=hex(addr), base='absolute',
                                                data=data.hex()))['ok'] or read(key, size) != data:
            raise RuntimeError('Failed setting ' + key)

    def header(key):
        return struct.unpack('<II', read(key, 8))

    if any(any(read(k, syms[k][1])) for k in flags):
        raise RuntimeError('Trace already running')
    if not all(read(k, 1) == bytes([1]) for k in ('scrap_streaming', 'scrap_gpu_skinning')):
        raise RuntimeError('Unexpected geometry settings')
    ctrl = out / 'control'
    ctrl.mkdir()
    audio = []

    def boundary(on):
        audio.append(struct.unpack('<5Q', read('g_sdla_stats', 40)))

    def sample(folder, hook):
        audio.clear()
        report = p.measure(host, folder, nro, symbol, active, seconds, p.STOCK_CLOCKS, hook)
        report['audio'] = dict(zip(('submitted', 'dropped', 'underruns', 'clipped', 'samples'),
                                   [b-a for a, b in zip(*audio)]))
        report['nro_sha256'] = manifest['outputs'][nro.name]
        p.save_json(folder / 'window.json', report)
        return report

    sample(ctrl, boundary)
    initial = {k: header(k) for k in rings}
    enabled = []

    def trace(on):
        if on:
            for k in flags:
                enabled.append(k)
                toggle(k, True)
            boundary(True)
        else:
            boundary(False)
            if not any(read(FLAGS[-1], 1)):
                raise RuntimeError('Trace watchdog expired')
            while enabled:
                toggle(enabled[-1], False)
                enabled.pop()
    try:
        report = sample(out, trace)
    finally:
        errors = []
        for k in reversed(enabled):
            try:
                toggle(k, False)
            except Exception as exc:
                errors.append(str(exc))
        if errors:
            raise RuntimeError('Check trace flags: ' + str(errors))

    time.sleep(.25)  # allow the in-flight slices to retire before reading the rings
    losses = {}
    for key, (seq, fmt) in rings.items():
        addr, size = syms[key]
        row = struct.Struct(fmt)
        capacity, remainder = divmod(size-8, row.size)
        start, old = initial[key]
        stop, count = header(key)
        if remainder or stop < start or p.get(host, '/process') != active:
            raise RuntimeError('Invalid ring or process: ' + key)
        losses[key] = dict(overwritten=max(0, stop-start-capacity), errors=count-old)
        result = []
        pos = max(start, stop-capacity)
        while pos < stop:
            index = pos % capacity
            batch = min(stop-pos, capacity-index, p.READ_LIMIT // row.size)
            data = p.peek(host, addr+8+index*row.size, batch*row.size)
            for record in row.iter_unpack(data):
                pos += 1
                if record[seq] != pos:
                    raise RuntimeError('Torn record: ' + key)
                result.append(record)
        p.save_json(out / (key+'.json'), result)
    p.save_json(out / 'losses.json', losses)
    report['frame_chain'] = True
    from analyze_switch_chain import analyze
    analyze(out)
    return report
