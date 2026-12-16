"""Replay a known-good capture, then break its producer and packet links."""
from pathlib import Path
import json
import shutil
import sys
import tempfile

from analyze_switch_chain import analyze, span, MS


def check(source):
    assert span([(0, 3*MS), (MS, 2*MS), (4*MS, 6*MS)], MS, 5*MS) == 3
    with tempfile.TemporaryDirectory() as name:
        d = Path(name)
        (d/'control').mkdir()
        for key in ('control/window', 'window', 'frames', 'losses', 'scrap_hitch_cpu',
                    'scrap_hitch_thread_frames', 'scrap_hitch_gpu', 'scrap_gil_profile'):
            shutil.copyfile(source/(key+'.json'), d/(key+'.json'))
        s = analyze(d)
        assert s['joined'] == s['expected'] > 2 and s['offset_consistent']
        assert s['lists'] == s['gpu'] == s['fences'] > 0
        rows = json.loads((d/'joined.json').read_bytes())
        path = d/'scrap_hitch_cpu.json'
        events = json.loads(path.read_bytes())
        swap = next(x for x in events if x[4] == 4 and x[2] == rows[0]['swap_id'])
        swap[5] ^= 4
        scan = next(x for x in events if x[4] == 1 and x[2] == rows[1]['packet'])
        events.remove(scan)
        path.write_text(json.dumps(events))
        damaged = analyze(d)
        assert damaged['joined'] == s['joined'] - 2
        assert damaged['skipped'] == {'swap_count': 1, 'packet': 1}
        print('OK: interval union, complete links, wrong PUT, missing packet')


if __name__ == '__main__':
    check(Path(sys.argv[1]))
