"""Opt-in final lowering pass over strict xboxrecomp C. Does not edit its input."""
import re
from collections import defaultdict

# Only exact, non-device-aware scalar macros from recomp_types.h.
TYPES = {'8': ('uint8_t', 1), '16': ('uint16_t', 2), '32': ('uint32_t', 4),
         'F': ('float', 4), 'D': ('double', 8)}
MEM = re.compile(r'\bMEM(32|16|8|F|D)\((e(?:[abcd]x|[sd]i|[sb]p))(?: \+ (-?(?:0x[\dA-Fa-f]+|\d+)))?\)')
REG = re.compile(r'\b(?:g_)?(e(?:[abcd]x|[sd]i|[sb]p))\b')
FUN = re.compile(r'^void sub_([A-F0-9]{8})\(void\)\n\{\n(.*?)^\}', re.M | re.S)
CALL = re.compile(r'\b([a-zA-Z_]\w*)\s*\(')
SAFE = {'MEM8','MEM16','MEM32','MEMF','MEMD','fp_push','fp_pop','fp_top','fp_st','fp_st1',
        'ZX8','ZX16','SX8','SX16','SET_LO8','SET_LO16','SET_HI8','RECOMP_FCMP','XMM_SCALAR'}
HEADER = """extern volatile unsigned scrap_ram_ranges;
extern unsigned scrap_ram_hits, scrap_ram_fallbacks;
"""
OWNER = """volatile unsigned scrap_ram_ranges;
unsigned scrap_ram_hits, scrap_ram_fallbacks;
"""


def blocks(lines):
    """No entry points, calls, preemption, multi-line macros, or escaping declarations."""
    run = []
    for i, line in enumerate(lines + ['']):
        code = line.partition('/*')[0].strip()
        good = (code.endswith((';', '}')) and ':' not in code and
                code.count('{') == code.count('}') and
                not re.search(r'\b(if|goto|return|switch|do|while|asm|for|else|volatile|sizeof)\b|#|\\|//|g_xbox_mem_offset', code)
                and not (code.startswith(('_', 'g_')) and 'recomp_' in code)
                and (code.startswith('{') or not re.match(r'\w+\s+\w', code))
                and all(k in SAFE for k in CALL.findall(code)))
        if good:
            run.append((i, code))
        else:
            if run:
                yield run
            run = []


def spans(run, locals_):
    """Select non-overlapping windows. Only constant MEM references to
    an otherwise untouched local qualify. Even another read of the base
    ends its window, as do partial writes through e.g. SET_LO8.
    """
    refs = []
    for i, line in run:
        blocked = set(REG.findall(MEM.sub('', line)))
        loads = [(reg, int(off or '0', 0), TYPES[ty][1])
                 for ty, reg, off in MEM.findall(line) if reg in locals_]
        if blocked or loads:
            refs.append((i, blocked, loads))
    # Prefer sharing one range test across more operations. This is a
    # static selection heuristic, not a CPU time estimate.
    best = [(0, [])]
    for j, (right, _, loads) in enumerate(refs):
        choice = best[-1]
        if loads:
            invalid = set()
            offsets = defaultdict(dict)
            count = defaultdict(int)
            for k in range(j, -1, -1):
                left, blocked, uses = refs[k]
                if right-left > 96:
                    break
                invalid.update(blocked)
                for reg, d, w in uses:
                    if reg not in invalid:
                        offsets[reg][d] = max(w, offsets[reg].get(d, 0))
                        count[reg] += 1
                if not uses:
                    continue
                bases = {}
                for reg, fields in offsets.items():
                    if reg in invalid or len(fields) < 4:
                        continue
                    lo = min(0, min(fields))
                    hi = max(1, max(d+w for d,w in fields.items()))
                    if hi-lo <= 4096:
                        bases[reg] = (lo, hi, count[reg])
                if not bases:
                    continue
                score = best[k][0] + sum(4*len(offsets[r])+count[r]-12 for r in bases) - 3
                if score > choice[0]:
                    choice = score, best[k][1] + [(left,right,bases)]
        best.append(choice)
    return best[-1][1]


def lower(body, name, stats):
    if any(t in body for t in ('RECOMP_SEH', 'setjmp', 'longjmp', 'MMIO', 'asm(', 'asm ')):
        return body
    locals_ = set(re.findall(r'uint32_t g_(e\w\w) = recomp_leaf_ld_\1\(\);',body))
    if 'uint32_t ebp = 0;' in body:
        locals_.add('ebp')
    lines = body.splitlines()
    edits = [edit for run in blocks(lines) for edit in spans(run,locals_)]
    for a,b,bases in sorted(edits,reverse=True):
        original='\n'.join(lines[a:b+1])
        guards=[]
        for reg,(lo,hi,count) in bases.items():
            # Only [64 KiB,64 MiB) and its regular +0x80000000 bank.
            # Check the whole interval, including negative offsets and
            # the final access width, by unsigned subtraction.
            start=0x10000-lo
            span=0x4000000-hi-start
            guards.append(f'(((uint32_t){reg} & 0x7fffffffu) - {start}u <= {span}u)')
        def direct(m):
            ty,reg,off=m.groups()
            if reg not in bases:
                return m[0]
            ctype=TYPES[ty][0]
            return f'(*(RECOMP_MEM_VOLATILE {ctype} *)((uintptr_t)(uint32_t)({reg} + ({off or "0"})) + g_xbox_mem_offset))'
        fast=MEM.sub(direct,original)
        check=' && '.join(guards)
        lines[a:b+1]=[f"""    if (__builtin_expect({check}, 1)) {{
        if (__builtin_expect(ram_profile,0)) __atomic_fetch_add(&scrap_ram_hits,1u,__ATOMIC_RELAXED);
{fast}
    }} else {{
        if (__builtin_expect(ram_profile,0)) __atomic_fetch_add(&scrap_ram_fallbacks,1u,__ATOMIC_RELAXED);
{original}
    }}"""]
        stats.append(dict(function=name,line=a+1,bases=bases,refs=sum(v[2] for v in bases.values())))
    return '\n'.join(lines)+'\n' if edits else body


def generate(src, selected, owner=False):
    stats=[]
    def rewrite(m):
        name,body=m.groups()
        if name not in selected:
            return m[0]
        fast=lower(body,name,stats)
        if fast==body:
            return m[0]
        # Keep the original symbol/address for all guest dispatch and
        # the exact original path in mode 0. No extra TLS or guest writes.
        return (f'static __attribute__((noinline)) void range_{name}(int ram_profile)\n{{\n'+fast+'}\n'
                +f'void sub_{name}(void)\n{{\n    unsigned mode = scrap_ram_ranges;\n'
                +f'    if (mode==1 || mode==2) {{ range_{name}(mode==2); return; }}\n'+body+'}')
    out=FUN.sub(rewrite,src)
    return ((OWNER if owner else HEADER)+out if stats else src),stats
