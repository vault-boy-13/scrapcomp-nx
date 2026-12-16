"""Audit observed VB consumers. Missing observations never authorize a nonblocking lock."""
from collections import Counter
from bisect import bisect_right
import json
from pathlib import Path
from statistics import median
import sys

MS = 19200
MASK = 0x0fffffff


def analyze(folder):
    def read(name):
        return json.loads((folder / (name+'.json')).read_bytes())
    locks, reads = read('scrap_vb_locks'), read('scrap_vb_reads')
    cpu = read('scrap_hitch_cpu')
    waits = [x for x in cpu if x[4] == 5 and x[2] >> 32 == 0x241ec7]
    scans = {x[2]: x for x in cpu if x[4] == 1}
    # Match exact extents only. Record unknowns for partial spans and capture edges.
    by_range = {}
    for lock in locks:
        key = ((lock[4] & MASK) + lock[5]*32, lock[6]*32)
        by_range.setdefault(key, []).append((lock[1], lock[2]))
    links = []
    for start, end, seq, addr, size, payload, packet, _ in reads:
        candidates = by_range.get((addr & MASK, size), [])
        i = bisect_right(candidates, (start, 1 << 32)) - 1
        if i >= 0:
            links.append((candidates[i][1], seq, packet, bool(payload)))
    (folder/'vb-links.json').write_text(json.dumps(links))
    wraps = []
    for a,b,seq,resource,base,first,count,wrap,target,before,after,result in locks:
        if not wrap:
            continue
        lo = (base & MASK) + first*32
        hi = lo + count*32
        pending = [x for x in reads if x[1] >= a and x[0] <= b]
        hits = [x for x in pending if (x[3]&MASK) < hi and lo < (x[3]&MASK)+x[4]]
        bank = [x for x in pending if 0 <= (x[3]&MASK)-(base&MASK) < 32768*32]
        cv = sum(min(b,x[1])-max(a,x[0]) for x in waits if a<x[1] and x[0]<b)
        wraps.append(dict(seq=seq, tick=a, vb=resource, start=lo, end=hi,
                          target=target, before=before, after=after,
                          lock_ms=(b-a)/MS, sleep_ms=cv/MS, observed=len(bank),
                          overlap=len(hits), source_overlap=sum(not x[5] for x in hits),
                          bank_cpu=sum(not x[5] for x in bank),
                          matched_progress=before < target <= after,
                          scans=sorted({x[6] for x in bank}),
                          last_ms=(max(x[1] for x in bank)-a)/MS if bank else None))
    def summarize(items):
        return dict(n=len(items), samples=sum(x['sleep_ms']>0 for x in items),
                    lock_median=median(x['lock_ms'] for x in items) if items else None,
                    sleep_total=sum(x['sleep_ms'] for x in items),
                    read_overlap=sum(x['overlap']>0 for x in items),
                    source_overlap=sum(x['source_overlap']>0 for x in items),
                    bank_cpu=sum(x['bank_cpu']>0 for x in items),
                    progress=sum(x['matched_progress'] for x in items),
                    bank_busy=sum(x['observed']>0 for x in items))
    summary = dict(locks=len(locks), reads=len(reads), exact_ranges=len(links),
                   distinct_requests=len({x[0] for x in links}), losses=read('losses'),
                   source_counts=Counter(hex(x[4]) for x in locks),
                   aliases=Counter(hex(x[3]>>28) for x in reads),
                   adjusted_lock_pointer=sum((x[4]|0x80000000)!=x[11] for x in locks),
                   compute=sum(bool(x[5]) for x in reads),
                   scans_matched=sum(x[6] in scans and scans[x[6]][0]<=x[0]<=x[1]<=scans[x[6]][1] for x in reads),
                   wraps=summarize(wraps), waited=summarize([x for x in wraps if x['sleep_ms']>0]))
    (folder/'wraps.json').write_text(json.dumps(wraps, indent=2))
    (folder/'ranges.json').write_text(json.dumps(summary, indent=2))
    return summary


if __name__ == '__main__':
    print(analyze(Path(sys.argv[1])))
