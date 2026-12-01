#!/usr/bin/env python3
"""Run Xschem and ROOM (main, pr2, pr3; with and without library path) on each schematic."""
import os, sys, subprocess, json, hashlib, shutil
from pathlib import Path
from concurrent.futures import ThreadPoolExecutor
R = Path('/home/louis/Code/anton-review')
SRC = Path('/home/louis/Code/ihp-xschem-proto/corpus/sources')
XS = R/'xschem-install/bin/xschem'; SHARE = R/'xschem-install/share/xschem'
OUT = R/'runs'
SHARED = [SHARE/'xschem_library', SHARE/'xschem_library/devices', SRC/'ihp-sg13g2/libs.tech/xschem', SRC/'sky130-symbols', SRC/'cmos5l-pdk/libs.tech/xschem']
symdirs = {}
def libpath(s):
    checkout = SRC/s.relative_to(SRC).parts[0]
    if checkout not in symdirs:
        symdirs[checkout] = sorted({p.parent for p in checkout.rglob('*.sym')})
    return list(dict.fromkeys([s.parent, checkout, *symdirs[checkout], *SHARED]))
def run(cmd, cwd, env, log, timeout=120):
    try:
        r = subprocess.run(cmd, cwd=cwd, env=env, capture_output=True, text=True, timeout=timeout, errors='replace')
        log.write_text(r.stdout + r.stderr); return r.returncode
    except subprocess.TimeoutExpired:
        log.write_text('TIMEOUT'); return 'timeout'
def one(s):
    key = hashlib.sha1(str(s).encode()).hexdigest()[:12]
    o = OUT/key; o.mkdir(parents=True, exist_ok=True)
    lp = libpath(s)
    (o/'meta.json').write_text(json.dumps({'sch': str(s), 'libpath': [str(p) for p in lp]}))
    home = o/'home'; home.mkdir(exist_ok=True)
    env = {'PATH': '/usr/bin', 'HOME': str(home), 'LC_ALL': 'C'}
    rc = o/'rc'
    rc.write_text(f"source [file join $XSCHEM_SHAREDIR xschemrc]\nset XSCHEM_LIBRARY_PATH {{{':'.join(map(str, lp))}}}\n")
    res = {}
    res['xschem'] = run([str(XS), '-x', '-q', '-r', '-s', '--rcfile', str(rc), '--command', f"source {{{R/'tools/dump.tcl'}}}", str(s)],
                        s.parent, {**env, 'PIN_DUMP': str(o/'xschem.tsv')}, o/'xschem.log')
    for b in ['main', 'pr2', 'pr3']:
        variants = [('nolib', [])] + ([('lib', ['--library-path', ':'.join(map(str, lp))])] if b != 'main' else [])
        for v, args in variants:
            tag = f'{b}-{v}'
            room = o/f'{tag}.room'
            res[tag] = run([str(R/f'build-{b}/xschem_to_room'), *args, str(s), str(room), str(o/f'{tag}.rt.sch')], s.parent, env, o/f'{tag}.log')
            if room.exists():
                with open(o/f'{tag}.nets', 'w') as f:
                    subprocess.run([str(R/f'tools/room_nets-{b}'), str(room)], stdout=f, stderr=subprocess.DEVNULL, timeout=60)
    (o/'rc.json').write_text(json.dumps(res))
    return key
if __name__ == '__main__':
    files = [Path(l.strip()) for l in open(sys.argv[1]) if l.strip()]
    with ThreadPoolExecutor(int(sys.argv[2]) if len(sys.argv) > 2 else 8) as ex:
        for i, k in enumerate(ex.map(one, files)):
            if i % 100 == 0: print(i, flush=True)
