import sys, json, hashlib
from pathlib import Path
s = sys.argv[1]; insts = sys.argv[2].split(',')
k = hashlib.sha1(s.encode()).hexdigest()[:12]; d = Path('/home/louis/Code/anton-review/runs')/k
u = lambda h: bytes.fromhex(h).decode()
pts = []
for l in (d/'xschem.tsv').read_text().splitlines():
    i,t,n,p,pin,net,x,y = l.split('\t')
    if u(n) in insts: print(u(n), u(t), u(pin), u(net), x, y); pts.append((float(x), float(y)))
# wires touching those points
import re
for line in open(s):
    if line.startswith('N '):
        m = re.match(r'N (\S+) (\S+) (\S+) (\S+)', line); x1,y1,x2,y2 = map(float, m.groups())
        for (x,y) in pts:
            if min(x1,x2)<=x<=max(x1,x2) and min(y1,y2)<=y<=max(y1,y2) and (x2-x1)*(y-y1)==(y2-y1)*(x-x1):
                print('  wire', line.strip()[:120], 'touches', (x,y)); break
