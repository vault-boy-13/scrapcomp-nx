"""Classify geometry at build time. Only bounds and signature flags reach the game."""
import collections
import math
import re
import struct


def mesh(r):
    return r['vertices'], r['indices']


def project(meshes,axis):
 # orthographic bitmaps, indexed geometry only
 u,v=axis
 points=[([(sum(a*b for a,b in zip(u,t)),sum(a*b for a,b in zip(v,t))) for t in verts],idx)for verts,idx in meshes]
 xy=[pts[i]for pts,idx in points for t in idx for i in t]
 x,y=zip(*xy);ox=min(x);oy=min(y);scale=40/max(max(x)-ox,max(y)-oy,1)
 masks=[]
 for pts,idx in points:
  bits=0;ps=[((x-ox)*scale,(y-oy)*scale) for x,y in pts]
  for i,j,k in idx:
   (a,b),(c,d),(e,f)=ps[i],ps[j],ps[k];det=(d-f)*(a-e)+(e-c)*(b-f)
   if abs(det)<1e-8:continue
   for ry in range(int(min(b,d,f)),math.ceil(max(b,d,f))):
    y=ry+.5
    xs=[p+(y-q)*(m-p)/(n-q) for p,q,m,n in ((a,b,c,d),(c,d,e,f),(e,f,a,b)) if (q<=y<n or n<=y<q)]
    if len(xs)==2:
     start=max(0,math.ceil(min(xs)-.5));end=math.ceil(max(xs)-.5)
     if end>start:bits|=((1<<(end-start))-1)<<(ry*41+start)
  masks.append(bits)
 return masks
axes=[((1,0,0),(0,1,0)),((0,1,0),(0,0,1)),((1,0,0),(0,0,1)),((.784,0,-.62),(0,1,0)),((.62,0,.784),(0,1,0)),((1,0,1),(.58,1.15,-.58)),((1,0,-1),(-.58,1.15,-.58))]
def join(m,ids):
 a=0
 for i in ids:a|=m[i]
 return a
def choose(rs,fixed):
 if len(rs)<2:return set(),1
 meshes=list(map(mesh,rs))
 views=[project(meshes,a) for a in axes]
 keep=set(range(len(rs)));total=[join(m,keep).bit_count() for m in views]
 for i in sorted(keep-fixed,key=lambda i:rs[i]['nt'],reverse=True):
  if len(keep)==1:break
  if all(join(m,keep-{i}).bit_count()>=.98*n for n,m in zip(total,views)):keep.remove(i)
 return set(range(len(rs)))-keep,min([join(m,keep).bit_count()/n for n,m in zip(total,views) if n]or[1])

def hangars(dum, rows):
    # A single exported node can cover multiple distant bays. Measure each
    # entrance in its own local frame and reject ambiguous clusters.
    result = []
    for m in re.finditer(rb'DM_Door_CityDoor\w+\0',dum):
        x,y,z,_,a,_ = struct.unpack_from('<6f',dum,m.end())
        s,c = math.sin(a),math.cos(a)
        points = collections.defaultdict(list)
        counts = collections.Counter()
        for r in rows:
            if r['z'] < 0 or b'aparcamiento-' not in r['material']:
                continue
            key = r['z'],r['obj']
            local = []
            for X,Y,Z in r['vertices']:
                X,Y,Z = X-x,Y-y,Z-z
                if max(abs(X),abs(Y),abs(Z)) < 12500:
                    local.append((X*c-Z*s,Y,-X*s-Z*c))
            if local:
                counts[key] += 1
                points[key].extend(local)
        candidates = []
        for key, pts in points.items():
            if counts[key] < 6:
                continue
            box = [(min(axis),max(axis)) for axis in zip(*pts)]
            (l,r),(b,t),(back,front) = box
            if (l < -2000 and r > 2000 and b < -800 and t > 800 and
                back < -4000 and -1000 < front < 1200 and r-l < 14000):
                candidates.append([key[0],x,y,z,s,c,l,r,b,t,back])
        if len(candidates)==1:
            result.extend(candidates)
    return result


def classify_surfaces(rows, outdoor):
    groups = collections.defaultdict(list)
    counts = collections.Counter()
    exterior = {}
    clubs = set()
    for r in rows:
        z,obj = r['z'],r['obj']
        groups[z,obj].append(r)
        counts[z,r['nt'],r['nv']] += 1
        exterior[z] = exterior.get(z,True) and z>=0 and all(
            tag in obj for tag in ('(+out_sector)','(+no_collide)'))
        if z>=0 and ('surtidormercurio' in obj.lower() or
                     b'gambling-suelo' in r['material'] or b'gamblingproyec' in r['material']):
            clubs.add(z)
        r['rank'] = r['shell'] = r['vista'] = r['sky'] = 0

    for (z,obj),group in groups.items():
        if exterior[z]:
            fixed = set()
            for i,r in enumerate(group):
                mat = r['material']
                if (counts[z,r['nt'],r['nv']]!=1 or b'.bmp' not in mat or
                    any(x in mat for x in (b'.000.',b'alpha',b'-a.bmp',b'cielo'))):
                    fixed.add(i)
            drop,_ = choose(group,fixed)
            for rank,i in enumerate(sorted(drop,key=lambda i:(group[i]['nt'],i))):
                group[i]['rank'] = 1+rank*3//len(drop)
        if not outdoor:
            continue
        if z==-1 and '(+no_collide)' in obj and '(+no_sector)' in obj and any(
                'edificioscity' in r['matname'] for r in group):
            for r in group:
                r['sky'] = 1
        for field,cut in [('shell',18000),('vista',30000)]:
            large = [r for r in group if 'alpha' not in r['matname'] and
                     max(y-x for x,y in zip(r['lo'],r['hi']))>=cut]
            if not large:
                continue
            if z==-1 and obj.lower().startswith('exterior mapa'):
                for r in large:
                    r[field] = 1
                continue
            views = [project(list(map(mesh,large)),a) for a in axes[:3]]
            if field=='shell':
                for masks in views:
                    left = join(masks,range(len(masks)))
                    total = left.bit_count()
                    if total<25:
                        continue
                    while left.bit_count()>.04*total:
                        i = max(range(len(masks)),key=lambda i:(left&masks[i]).bit_count())
                        large[i][field] = 1
                        left &= ~masks[i]
            else:
                masks = [a|(b<<1800)|(c<<3600) for a,b,c in zip(*views)]
                left = join(masks,range(len(masks)))
                total = left.bit_count()
                if total<80:
                    continue
                for _ in range(2):
                    i = max(range(len(masks)),key=lambda i:(left&masks[i]).bit_count()/(1+large[i]['nt']/550))
                    if (left&masks[i]).bit_count()<.12*total:
                        break
                    large[i][field] = 1
                    left &= ~masks[i]
    return clubs
