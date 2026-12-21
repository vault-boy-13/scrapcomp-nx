"""Derive render profiles and bounds locally from Scrapland EMI and SM3."""
from room_geometry import classify_surfaces, hangars
import collections
import json
import math
import re
import struct
from pathlib import Path


def u(buf, at):
    return struct.unpack_from('<I', buf, at)[0]


def name(buf, at):
    return buf[at+4:at+4+u(buf, at)].rstrip(b'\0').decode('latin1')


def surfaces(b):
    mats = {u(b,m.start()-4): (name(b,m.start()+12).lower(),
            b[m.start():m.start()+8+u(b,m.start()+4)].lower())
            for m in re.finditer(rb'MAT\0',b) if m.start()>=4}
    pos = b.index(b'TRI\0')
    for _ in range(u(b, pos-4)):
        if b[pos:pos+4] != b'TRI\0':
            raise ValueError('bad EMI triangle group')
        a = pos + 16 + u(b, pos+12)
        zone = struct.unpack_from('<i', b, a)[0]
        q = a + 4 if u(b, 8) == 104 else a + 8 + u(b, a+4)
        nt = u(b, q+8)
        v = q + 12 + nt*6
        stride, nv = struct.unpack_from('<II', b, v+20)
        if b[v:v+4] != b'LFVF' or stride < 12 or v+28+stride*nv > pos+8+u(b,pos+4):
            raise ValueError('invalid static surface')
        vertices = list(struct.iter_unpack('<fff%dx' % (stride-12), b[v+28:v+28+stride*nv]))
        axes = list(zip(*vertices))
        if not nv or not all(math.isfinite(x) for axis in axes for x in axis):
            raise ValueError('invalid bounds')
        matname, material = mats.get(u(b,q),("",b""))
        yield dict(vertices=vertices,indices=list(struct.iter_unpack("<3H",b[q+12:v])),
                   matname=matname,material=material,z=zone, obj=name(b,pos+12), label=name(b,a+4) if q!=a+4 else '',
                   nt=nt, nv=nv, lo=list(map(min,axes)), hi=list(map(max,axes)))
        pos += 8 + u(b, pos+4)
    if pos != len(b):
        raise ValueError('trailing surface data')


def inventory(root):
    with (root/'original/Data.packed').open('rb') as f:
        def word():
            return struct.unpack('<I', f.read(4))[0]
        f.seek(8)
        files = {}
        for _ in range(word()):
            key = f.read(word()).decode('latin1')
            files[key] = word(), word()
        def get(key):
            size, offset = files[key]
            f.seek(offset)
            return f.read(size)
        for key in sorted(files):
            if re.fullmatch(r'levels/[\w-]+/map/map3d\.emi',key):
                level = key.split('/')[1]
                if level in ('menu','shipedit'):
                    continue
                rows = list(surfaces(get(key)))
                sm = get(key[:-3]+'sm3')
                dum = key[:-3]+"dum"
                yield level, rows, sm, get(dum) if dum in files else b""


def bounds(rows):
    return [math.floor(min(r['lo'][i] for r in rows)) for i in range(3)], [
        math.ceil(max(r['hi'][i] for r in rows)) for i in range(3)]


def classify(rows):
    centers = [[(r['lo'][i]+r['hi'][i])/2 for r in rows
                if r['z'] >= 0 and '(+out_sector)' not in r['obj']] for i in (0,2)]
    if any(v and max(v)-min(v) >= 200000 for v in centers):
        return 'open'
    return 'portal' if len({r['z'] for r in rows if r['z'] >= 0}) >= 5 else 'indoor'


def generate(root, out, config):
    overrides = json.loads(config.read_text(encoding='utf-8'))
    patterns = ['general','open','portal','indoor']
    table, catalog, report = [], [], {}
    signatures = set()
    for level, rows, sm, dum in inventory(root):
        opts = overrides.get(level,{})
        if set(opts)-{'pattern','detail','traffic','wall','portal_culling','hangars','backdrop','club'}:
            raise ValueError(f'Unsupported override for {level}')
        kind = patterns.index(opts.get('pattern',classify(rows)))
        limits = []
        for field,low,high,step in [('traffic',8,100,2),('detail',12,160,2),('wall',24,260,4)]:
            v = opts.get(field,0)
            if field in opts and (type(v)!=int or not low<=v<=high or v%step):
                raise ValueError(f'Bad {level}.{field} (thousands of game units)')
            limits.append(v)
        if any(type(opts.get(k,True)) is not bool for k in ('portal_culling','hangars','backdrop','club')):
            raise ValueError(level)
        n = max(r['z'] for r in rows)+1
        if n>128 or len(rows)>2048 or (len(rows),n+1) in signatures:
            raise ValueError(f'Unsupported or ambiguous layout {level}')
        signatures.add((len(rows),n+1))
        names = {r['label']:r['z'] for r in rows if r['z']>=0}
        nodes = {}
        for m in re.finditer(rb'([^\x00-\x1f]{1,110})\0\r\0\0\0_raiz_escena\0',sm):
            label = m[1].decode('latin1')
            if label in names:
                nodes[u(sm,m.start()-20)] = names[label]
        edges = [set([i]) for i in range(n)]
        unresolved = set()
        for m in re.finditer(rb'PORT\x14\x00\x00\x00',sm):
            a,b = [nodes.get(u(sm,m.start()+k)) for k in (12,16)]
            if None in (a,b):
                unresolved.update(z for z in (a,b) if z is not None)
            else:
                edges[a].add(b)
                edges[b].add(a)
        def vec(v):
            return '{'+','.join(map(str,v))+'}'
        bays = hangars(dum,rows) if opts.get('hangars', True) else []
        if bays and 'pattern' not in opts:
            kind = 1
        clubs = classify_surfaces(rows,kind==1)
        if not opts.get('club',True):
            clubs.clear()
        if not opts.get('backdrop',True):
            for r in rows:
                r['rank'] = 0
        table.append('static const SceneBay bays_'+level+'[]={')
        table.extend(vec(bay)+',' for bay in bays)
        table.append('{0}};')
        table.append('static const SceneRoom rooms_'+level+'[]={')
        if not n:
            table.append('{0},')
        for z in range(n):
            group = [r for r in rows if r['z']==z]
            if not group:
                table.append('{0},')
                continue
            lo,hi = bounds(group)
            exterior = all('(+out_sector)' in r['obj'] for r in group)
            mask = [sum(1<<(j%32) for j in edges[z] if j//32==k) for k in range(4)]
            known = z in nodes.values() and z not in unresolved and len(edges[z])>1
            table.append('{%s,%s,%s,%d,%d,%d,%d},'%(vec(lo),vec(hi),vec(mask),len(group),exterior,known,z in clubs))
        table.append('};')
        table.append('static const SceneMesh surfaces_'+level+'[]={')
        buckets = collections.defaultdict(list)
        for r in rows:
            buckets[r['z'],r['nt'],r['nv']].append(r)
        for (z,nt,nv),group in sorted(buckets.items()):
            lo,hi = bounds(group)
            tier = 2 if any(r['shell'] for r in group) else 1
            flags = [max(r[k] for r in group) for k in ('vista','sky','rank')]
            table.append('{%d,%d,%d,%s,%s,%d,%d,%d,%d},'%(z,nt,nv,vec(lo),vec(hi),tier,*flags))
        table.append('};')
        catalog.append('{"%s",%d,%d,%d,%d,%s,%d,rooms_%s,surfaces_%s,bays_%s,%d,%d},'%(
            level,len(rows),n,kind,len(buckets),vec(limits),opts.get('portal_culling',True),level,level,level,len(bays),any(r['rank'] for r in rows)))
        report[level] = dict(pattern=patterns[kind],meshes=len(rows),sectors=n,
                             hangars=[b[0] for b in bays],clubs=sorted(clubs),
                             backdrop=sum(bool(r["rank"]) for r in rows),sky=sum(r["sky"] for r in rows),
                             unresolved=sorted(unresolved),overrides=opts)
    if set(overrides)-set(report):
        raise ValueError('Unknown map in overrides')
    table.extend(['static const SceneLayout scene_layouts[]={',*catalog,'};'])
    out.mkdir(exist_ok=True,parents=True)
    (out/'scene_tables.inc').write_text('\n'.join(table)+'\n',encoding='utf-8')
    (out/'scene_report.json').write_text(json.dumps(report,indent=2)+'\n',encoding='utf-8')
    print('Map profiles',collections.Counter(v['pattern'] for v in report.values()),flush=True)
