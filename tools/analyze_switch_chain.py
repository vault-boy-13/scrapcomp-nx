"""Link guest, executor and queue events from check_switch_perf --frame-chain."""
from collections import Counter
import json
from pathlib import Path
from statistics import median
import sys

MS = 19200
MASK = 0xffffffff


def span(events, lo, hi):
    """Union clipped to interval, also for nested waits."""
    total = 0
    for a, b, *_ in sorted(events):
        total += max(0, min(b, hi) - max(a, lo))
        lo = max(lo, b)
    return total / MS


def stats(values):
    v = sorted(values)
    return [round(median(v), 3), round(v[(95*len(v)-1)//100], 3)] if v else None


def analyze(out):
    def read(name):
        return json.loads((out / (name+'.json')).read_bytes())

    cpu = read('scrap_hitch_cpu')
    gpu = read('scrap_hitch_gpu')
    gil = read('scrap_gil_profile')
    threads = read('scrap_hitch_thread_frames')
    frames = read('frames')
    kinds = {k: sorted(x for x in cpu if x[4] == k) for k in range(1, 11)}
    presents = {x[5]: x for x in kinds[6]}
    flip_counts = Counter(x[5] for x in kinds[6])
    scans = {(x[6], x[2]): x for x in kinds[1]}
    rows = []
    skipped = Counter()
    for prev, cur in zip(threads, threads[1:]):
        flip = cur[5]
        if prev[0] < frames[0][0]:
            continue
        if cur[0] > frames[-1][0] + MS:
            continue
        if flip != prev[5]+1 or flip_counts[flip] != 1 or flip_counts[flip-1] != 1:
            skipped['flip_gap'] += 1
            continue
        present = presents[flip]
        lo, hi = presents[flip-1][1], present[1]
        tid, packet = present[6], present[2] >> 32
        scan = scans.get((tid, packet))
        if not scan or not scan[0] <= present[0] <= hi <= scan[1]:
            skipped['packet'] += 1
            continue
        swaps = [x for x in kinds[4] if lo < x[0] <= x[1] <= hi and x[5] == scan[5]]
        if len(swaps) != 1:
            skipped['swap_count'] += 1
            continue
        swap = swaps[0]
        waits = [x for x in kinds[2] if x[6] == tid and x[2] >> 32 == packet
                 and x[2] & MASK > 1 and scan[0] <= x[0] < x[1] <= present[0]]
        retires = [x for x in kinds[7] if any(w[0] <= x[0] <= w[1] for w in waits)]
        locks = [x for x in gil if x[5] == 1 and lo < x[1] and x[0] < hi]
        lists = [x for x in kinds[9] if x[5] == flip]
        keys = {(flip, x[2] & MASK) for x in lists}
        linked = [x for x in gpu if (x[5], x[2] & MASK) in keys]
        fences = [x for x in kinds[8] if (x[5], x[2] & MASK) in keys]
        def rel(t):
            return round((t-lo)/MS, 4)
        row = dict(flip=flip, tick=lo, packet=packet, put=scan[5], swap_id=swap[2],
                   swap_put=swap[5], offset=flip-swap[2], wall=rel(hi),
                   game_cpu=(cur[1]-prev[1])/MS, pfifo_cpu=(cur[2]-prev[2])/MS,
                   swap=rel(swap[0]), swap_end=rel(swap[1]), scan=rel(scan[0]),
                   pfifo_wall=span(kinds[1], lo, hi), gil=span(locks, lo, hi),
                   holders=sorted({x[3] for x in gil if x[5] == 2 and x[0]<hi and x[1]>lo}),
                   guest_cv=span(kinds[5], lo, hi), stall=span(waits, lo, hi),
                   wake=[(rel(x[0]), rel(x[1]), x[6], x[5]) for x in retires],
                   waits=[(rel(x[0]), rel(x[1]), x[5]) for x in waits],
                   acquire=span(kinds[10], lo, hi), fence_wait=span(kinds[8], lo, hi),
                   submits=[(rel(x[0]), rel(x[1]), x[2] >> 32) for x in lists],
                   fence_observed=[rel(x[1]) for x in fences],
                   gpu_lists=len(linked), gpu_ms=sum(x[1]-x[0] for x in linked)/1e6
                   if len(linked) == len(lists) and lists else None,
                   present=rel(present[0]), present_call=(hi-present[0])/MS,
                   driver_wait=span([x for x in kinds[2] if x[6] == tid and x[2] & MASK == 1], lo, hi),
                   retire_tail=rel(hi)-rel(retires[-1][0]) if retires else None,
                   last_submit=rel(lists[-1][0]) if lists else None,
                   wait_start=rel(waits[0][0]) if waits else None,
                   wait_end=rel(waits[-1][1]) if waits else None)
        # Bound only. CPU ticks sampled just after Present include work for subsequent flips.
        row['overlap_min'] = max(0, row['game_cpu'] + row['stall'] - row['wall'])
        row['stall_exposed_max'] = row['stall'] - row['overlap_min']
        row['deadline_gap'] = max(0, row['wait_start'] - 100/3) if waits else None
        row['pre_swap_cv'] = span(kinds[5], lo, swap[0])
        row['wrap_cv'] = span([x for x in kinds[5] if x[2] >> 32 == 0x241ec7], lo, swap[0])
        rows.append(row)
    (out/'joined.json').write_text(json.dumps(rows, indent=1))
    offsets = Counter(x['offset'] for x in rows)
    def group(part):
        metrics = ('wall game_cpu pfifo_cpu swap swap_end scan pfifo_wall gil guest_cv stall '
                   'driver_wait retire_tail last_submit wait_start wait_end overlap_min stall_exposed_max deadline_gap '
                   'pre_swap_cv wrap_cv '
                   'acquire fence_wait gpu_ms present present_call').split()
        return dict(n=len(part), swap_late=sum(x['swap'] > 100/3 for x in part),
                    late_without_cv=sum(x['swap']-x['pre_swap_cv'] > 100/3 for x in part),
                    wrap_hits=sum(x['wrap_cv']>0 for x in part),
                    wrap_mean=round(sum(x['wrap_cv'] for x in part)/len(part), 3) if part else None,
                    retire_in_wait=sum(bool(x['wake']) for x in part),
                    **{k: stats(x[k] for x in part if x[k] is not None) for k in metrics})
    result = dict(losses=read('losses'), offsets=dict(offsets), skipped=dict(skipped),
                  expected=len(frames)-1, joined=len(rows), same_put=sum(x['put']==x['swap_put'] for x in rows),
                  lists=sum(len(x['submits']) for x in rows), gpu=sum(x['gpu_lists'] for x in rows),
                  fences=sum(len(x['fence_observed']) for x in rows),
                  retire_in_wait=sum(bool(x['wake']) for x in rows),
                  normal=group([x for x in rows if x['gil'] < 1 and x['wall'] <= 55]),
                  near50=group([x for x in rows if x['gil'] < 1 and 45 <= x['wall'] <= 55]),
                  near33=group([x for x in rows if x['gil'] < 1 and 28 <= x['wall'] <= 38]),
                  contended=group([x for x in rows if x['gil'] >= 1]),
                  other_long=group([x for x in rows if x['gil'] < 1 and x['wall'] > 55]))
    result['control'] = read('control/window')
    result['trace'] = read('window')
    result['offset_consistent'] = len(offsets) == 1
    result['fps_delta_pct'] = round((result['trace']['metrics']['fps'] /
                                     result['control']['metrics']['fps'] - 1)*100, 2)
    (out/'joined-summary.json').write_text(json.dumps(result, indent=2))
    lines = ['# Continue · CPU / PFIFO / deko3d', '', result['trace']['nro_sha256'],
             str(result['trace']['clocks']), 'Camera evidence in control/before.jpg and before.jpg.',
             '', '|Window|FPS|p50 ms|p95 ms|draws/frame|visual check|audio underruns|',
             '|---|---:|---:|---:|---:|---|---:|']
    for key in ('control', 'trace'):
        run = result[key]
        m = run['metrics']
        lines.append(f"|{key}|{m['fps']:.2f}|{m['median_ms']:.2f}|{m['p95_ms']:.2f}|"
                     f"{m['draws_per_frame']:.1f}|{run['check']}|{run['audio']['underruns']}|")
    lines += ['', f"Linked {len(rows)}/{len(frames)-1} intervals by Swap DMA_PUT and packet ID. "
              f"Flip minus Swap IDs {dict(offsets)}. Skipped {dict(skipped)}.",
              f"Lists {result['lists']}, GPU matches {result['gpu']}, observed fences {result['fences']}.",
              str(result['losses']), '', 'Milliseconds, p50 / p95. Origin = prior host Present return.',
              '|Metric|28–38 ms|45–55 ms|GIL ≥1 ms|Other >55 ms|', '|---|---|---|---|---|']
    for k in result['normal']:
        cells = [result[g][k] for g in ('near33','near50','contended','other_long')]
        lines.append('|'+k+'|'+'|'.join(' / '.join(map(str,c)) if isinstance(c,list)
                                       else str(c) if c is not None else '—' for c in cells)+'|')
    lines += ['', 'Guest 002A6100 → nv2a_pb_scan → NV097_FLIP_STALL (nv2a_pb_exec.c) → '
              'handler_end (d3d_hooks.c) → submit / present (nv2a_deko.c).',
              'See joined.json for packet, waits and retire thread. PUT sampled at Swap exit, '
              'not the exact store. CPU counters span adjacent flip samples. Times overlap.',
              'GPU list durations use GPU clock. Fence return bounds completion from above. '
              'Physical scanout, idle scheduling and exact CV notifier are unknown.',
              'Losses or inconsistent offsets require checking raw data before drawing conclusions.']
    (out/'chain.md').write_text('\n'.join(lines)+'\n', encoding='utf-8')
    return result


if __name__ == '__main__':
    print(json.dumps(analyze(Path(sys.argv[1]))))
