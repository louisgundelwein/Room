import json, subprocess
from pathlib import Path
from concurrent.futures import ThreadPoolExecutor
R = Path('/home/louis/Code/anton-review'); XS = R/'xschem-install/bin/xschem'
def one(d):
    s = Path(json.loads((d/'meta.json').read_text())['sch'])
    env = {'PATH': '/usr/bin', 'HOME': str(d/'home'), 'LC_ALL': 'C'}
    (d/'net').mkdir(exist_ok=True)
    r = subprocess.run([str(XS), '-x', '-q', '-r', '-s', '-n', '--rcfile', str(d/'rc'), '-o', str(d/'net'), '-N', 'x.spice', str(s)], cwd=s.parent, env=env, capture_output=True, text=True, errors='replace', timeout=120)
    (d/'netlist.log').write_text(r.stdout + r.stderr)
with ThreadPoolExecutor(16) as ex: list(ex.map(one, sorted((R/'runs').iterdir())))
