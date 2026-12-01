#!/usr/bin/env python3
import json, collections, sys, re
from pathlib import Path
R = Path('/home/louis/Code/anton-review/runs')
def unhex(h): return bytes.fromhex(h).decode('utf-8', 'replace')
def xs_pins(d):
    pins = []
    for line in (d/'xschem.tsv').read_text().splitlines():
        i, typ, name, p, pin, net, x, y = line.split('\t')
        pins.append(dict(inst=int(i), type=unhex(typ), name=unhex(name), p=int(p), pin=unhex(pin), net=unhex(net), x=x, y=y))
    return pins
def room_nets(f):
    at = collections.defaultdict(set); names = {}
    for line in f.read_text().splitlines():
        i, name, x, y = line.split('\t')
        names[int(i)] = unhex(name)
        if x != '-': at[(int(x), int(y))].add(int(i))
    return at, names
import os
BYOBJ = bool(os.environ.get('BYOBJ')); HYBRID = bool(os.environ.get('HYBRID'))
LABELS = {'label','ipin','opin','iopin'}
def dbu(v): return round(float(v) * 1000)
def partition(keys, label):
    groups = collections.defaultdict(set)
    for k in keys: groups[label[k]].add(k)
    return {k: frozenset(groups[label[k]]) for k in keys}
def compare(d, tag):
    pins = xs_pins(d)
    at, names = room_nets(d/f'{tag}.nets')
    xl, rl, info = {}, {}, {}
    ambiguous = 0; lone = []
    for q in pins:
        k = (q['inst'], q['p'])
        if q['net'] in ('', '?PARSE', '{}') or q['x'] == '': continue
        xl[k] = q['net']
        nets = at.get((dbu(q['x']), dbu(q['y'])), set())
        if not nets and q['type'] in LABELS:
            lone.append(q); del xl[k]; continue
        if len(nets) > 1: ambiguous += 1
        # by name: ROOM nets of the same name are one net
        rnames = {names[n] for n in nets}
        if not rnames: rl[k] = ('SINGLE', k)
        elif BYOBJ: rl[k] = ('OBJ', min(nets))
        elif HYBRID and all(n.startswith('#') or n.startswith('N$') for n in rnames): rl[k] = ('OBJ', min(nets))
        else: rl[k] = ('NAME', min(r for r in rnames if not (HYBRID and (r.startswith('#') or r.startswith('N$')))) if HYBRID else min(rnames))
        info[k] = q
    if not xl: return 'nopins', {}
    px, pr = partition(xl, xl), partition(xl, rl)
    bad = [k for k in xl if px[k] != pr[k]]
    detail = {'pins': len(xl), 'bad': len(bad), 'ambiguous': ambiguous, 'lone': len(lone),
              'lone_missing_name': sorted({q['net'] for q in lone if not q['net'].startswith('#') and q['net'] not in set(names.values())})}
    # name check: pins whose Xschem net is named (not #net) get that ROOM name?
    named_bad = [k for k in xl if not xl[k].startswith('#') and not (rl[k][0] == 'NAME' and rl[k][1] == xl[k])]
    detail['named'] = sum(1 for k in xl if not xl[k].startswith('#'))
    detail['named_bad'] = len(named_bad)
    detail['examples'] = [(info[k]['name'], info[k]['pin'], xl[k], rl[k][1] if rl[k][0]!='SINGLE' else None, sorted((info[j]['name'],info[j]['pin']) for j in px[k])[:6], sorted((info[j]['name'],info[j]['pin']) for j in pr[k])[:6]) for k in bad[:4]]
    detail['name_examples'] = [(info[k]['name'], info[k]['pin'], xl[k], rl[k][1] if rl[k][0]=='NAME' else None) for k in named_bad[:4]]
    return ('agree' if not bad else 'disagree'), detail
if __name__ == '__main__':
    tags = sys.argv[1:] or ['main-nolib', 'pr2-lib', 'pr3-lib']
    out = {}
    for d in sorted(R.iterdir()):
        meta = json.loads((d/'meta.json').read_text()); rc = json.loads((d/'rc.json').read_text())
        row = {}
        for t in tags:
            if rc.get(t) != 0 or not (d/f'{t}.nets').exists(): row[t] = ('refused', {'log': [l for l in (d/f'{t}.log').read_text().splitlines() if l.startswith('error')][:1]}); continue
            row[t] = compare(d, t)
        out[meta['sch']] = row
    json.dump(out, open('/home/louis/Code/anton-review/compare' + ('-obj' if BYOBJ else '-hyb' if HYBRID else '') + '.json', 'w'), indent=1)
    for t in tags:
        c = collections.Counter(v[t][0] for v in out.values())
        nb = sum(1 for v in out.values() if v[t][0] in ('agree','disagree') and v[t][1]['named_bad'])
        print(t, dict(c), 'files with name mismatches:', nb)
