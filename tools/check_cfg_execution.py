"""Compile/execute independently constructed x86 CFG recovery on the host."""
import argparse
import json
from pathlib import Path
import subprocess
import sys
import tempfile
import workspace as ws

ROOT = Path(__file__).resolve().parents[1]
sys.path.insert(0, str(ROOT / 'runtime/xboxrecomp'))
from tools.recomp import config
from tools.recomp.translator import FunctionTranslator


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--plan', type=Path, help='JSON recovery plan for the synthetic fixture')
    args = parser.parse_args()
    base = 0x10000
    # xor eax,eax; loop: test ecx,ecx; jne valid; int3;
    # valid: add eax,ecx; dec ecx; jne loop; ret
    raw = bytes.fromhex('31c085c97501cc01c84975f6c3')
    split, end = base + 7, base + len(raw)
    config._SECTIONS = [config.Section('.text', base, 0x100, 0, 0x100, True)]
    database = {start: {'_addr': start, 'start': hex(start), 'end': upper,
                        'size': upper - start, 'section': '.text'}
                for start, upper in [(base, split), (split, end)]}
    output_root = ROOT / 'build/tests/cfg-execution'
    output_root.mkdir(parents=True, exist_ok=True)
    directory = Path(tempfile.mkdtemp(prefix='run-', dir=output_root))
    manifest = directory / 'manifest.json'
    report = {'scope': 'Synthetic CPU/CFG fixture', 'x86_hex': raw.hex(), 'passed': False}
    print(f'CFG manifest: {manifest}', flush=True)
    ws.write_json(manifest, report)
    try:
        plan = {'owner': base, 'end': end, 'interiors': [split]}
        if args.plan is not None:
            plan = json.loads(args.plan.read_text(encoding='utf-8-sig'))
        if plan is not None and plan != {'owner': base, 'end': end, 'interiors': [split]}:
            raise ValueError('Recovery plan disagrees with the fixture bounds or entry census')
        translator = FunctionTranslator(raw.ljust(0x100, b'\xcc'), database)
        if plan is not None:
            translator.coalesce_function(plan['owner'], plan['end'], plan['interiors'])
        body = translator.translate_function(base, translator.func_db[base])
        report.update(check_native(directory, body))
    except Exception as error:
        report['failure'] = str(error)
        ws.write_json(manifest, report)
        raise
    report['passed'] = True
    ws.write_json(manifest, report)


def check_native(directory, body):
    source = directory / 'cfg_loop.c'
    preamble = '''#define RECOMP_GENERATED_CODE
#include "recomp_types.h"
#include <stdio.h>
#include <stdlib.h>
RECOMP_TLS uint32_t g_eax,g_ecx,g_edx,g_esp,g_ebx,g_esi,g_edi,g_ebp,g_seh_ebp;
volatile int g_gil_contended;
void recomp_preempt(void) { abort(); }
void recomp_unimpl(const char *text, uint32_t va) {
    fprintf(stderr, "strict stop: %s at %08x\\n", text, (unsigned)va);
    exit(77);
}
'''
    driver = '''
int main(int argc, char **argv) {
    (void)argv;
    if (argc == 2) {
        g_ecx = 0;
        g_esp = 0x10000;
        sub_00010000();
        return 1;
    }
    const unsigned cases[] = {1,2,13,127};
    for(unsigned i=0;i<4;i++) {
        unsigned n=cases[i];
        g_ecx=n; g_esp=0x10000; g_ebx=0x12345678;
        g_esi=0x24681357; g_edi=0x87654321;
        sub_00010000();
        if(g_eax!=n*(n+1)/2 || g_ecx!=0 || g_esp!=0x10004 ||
           g_ebx!=0x12345678 || g_esi!=0x24681357 || g_edi!=0x87654321) {
            fprintf(stderr,"CFG execution failed for n=%u\\n",n); return 1;
        }
    }
    puts("CFG execution: PASS (loop backedge, flags, stack, preserved registers)");
    return 0;
}
'''
    source.write_text(preamble + body + driver, encoding='utf-8', newline='\n')
    tools = ws.paths()
    env = ws.vs_environment(tools)
    executable = directory / 'cfg_loop.exe'
    ws.run([tools['host_compiler'], '/nologo', '/TC', '/Od', '/we4013',
            '/I' + str(ROOT / 'runtime/xboxrecomp/templates/runtime'), str(source),
            '/Fo' + str(directory / 'cfg_loop.obj'), '/Fe' + str(executable)],
           name=f'cfg-execution-build-{directory.name}', env=env)
    normal = execute(directory, executable)
    trap = execute(directory, executable, 'trap')
    if normal.returncode != 0 or 'CFG execution: PASS' not in normal.stdout:
        raise RuntimeError('Recovered CFG failed native execution')
    if trap.returncode != 77 or 'strict stop: int3 at 00010006' not in trap.stdout:
        raise RuntimeError('Reachable INT3 did not produce the expected strict stop')
    print(normal.stdout.strip())
    print(trap.stdout.strip())
    return {'source_sha256': ws.digest(source), 'executable_sha256': ws.digest(executable),
            'normal_exit': normal.returncode, 'trap_exit': trap.returncode}


def execute(directory, executable, *args):
    result = subprocess.run(['rtk', 'proxy', str(executable), *args], cwd=directory,
                            stdout=subprocess.PIPE, stderr=subprocess.STDOUT,
                            text=True, encoding='utf-8', errors='replace', timeout=30)
    (directory / ('trap.log' if args else 'normal.log')).write_text(result.stdout, encoding='utf-8')
    return result


if __name__ == '__main__':
    main()
