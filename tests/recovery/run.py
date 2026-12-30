"""Run a client exit then a node exit in one pool, one system at a time."""
import argparse
import csv
import json
import hashlib
import os
from pathlib import Path
import subprocess
import time

here = Path(__file__).resolve().parent
p = argparse.ArgumentParser()
p.add_argument('--runs', type=int, default=5)
p.add_argument('--system', choices=['aep','cxl','lightning'], default='aep')
p.add_argument('--out', type=Path, default=Path('runs'))
p.add_argument('--bin-dir',type=Path,default=here)
p.add_argument('--hot',type=int,default=1024)
p.add_argument('--roots',type=int,default=1000000)
p.add_argument('--objects',type=int,default=2000000)
args = p.parse_args()
if not 1 <= args.hot <= 65536 or args.hot & (args.hot-1):
    p.error('--hot must be a power of two from 1 to 65536')
if args.roots % 16 or not 2*(args.hot+256) <= args.roots <= 1000000:
    p.error('--roots must be a multiple of 16 in [2*(hot+256),1000000]')
if not args.hot <= args.objects <= 2000000:
    p.error('--objects must be in [hot,2000000]')
if not __debug__:
    p.error('validation requires Python assertions')
exe=(args.bin_dir/args.system).resolve(strict=True)
env=dict(os.environ,FIG13_HOT=str(args.hot),FIG13_ROOTS=str(args.roots),FIG13_OBJECTS=str(args.objects))
if args.runs < 1:
    p.error('runs must be positive')
base = int(os.getenv('FIG13_CPU', '44'))
cpus = set(range(base, base+5))
siblings = set()
nodes = set()
for i in cpus:
    cpu = Path(f'/sys/devices/system/cpu/cpu{i}')
    nodes.update(x.name for x in cpu.glob('node[0-9]*'))
    assert i in os.sched_getaffinity(0)
    assert i not in siblings
    for entry in (cpu/'topology/thread_siblings_list').read_text().strip().split(','):
        a, b = int(entry.split('-')[0]), int(entry.split('-')[-1])
        siblings.update(set(range(a,b+1))-{i})
assert not cpus.intersection(siblings) and len(nodes)==1
args.out.mkdir(parents=True, exist_ok=True)

def utilization():
    return {int(t[0][3:]): int(t[7]) for t in
            map(str.split, Path('/proc/schedstat').read_text().splitlines())
            if t and t[0].startswith('cpu')}

def rows(path):
    with path.open() as f:
        return list(csv.DictReader(f))

system = args.system
for r in range(args.runs):
    for attempt in range(1,5):
        path = args.out/system/f'r{r+1}-{attempt}'
        path.mkdir(parents=True)
        print(path, flush=True)
        before = utilization()
        ts = time.monotonic_ns()
        with (path/'run.log').open('w') as f:
            subprocess.run([exe], env=env, cwd=path, stdout=f,
                           stderr=subprocess.STDOUT, timeout=120, check=True)
        dt = time.monotonic_ns()-ts
        after = utilization()
        busy = max([0]+[(after[j]-before[j])/dt for j in siblings if j in after])
        c = rows(path/'clients.csv')
        ev = rows(path/'events.csv')
        assert len(c)==len({row['pid'] for row in c})==4
        single=system=='aep' and any(line.startswith('MAP,single,') for line in
                                     (path/'run.log').read_text().splitlines())
        secondary=0 if single else args.roots//2
        assert [int(row['roots']) for row in c]==[args.roots,secondary,secondary,0]
        assert [int(row['cpu']) for row in c]==[base,base+1,base+2,base+4]
        assert [x['level'] for x in ev]==(['client'] if single else ['client','node'])
        assert len({x['t0_ns'] for x in ev})==1
        audit=rows(path/'audit.csv')[0]
        assert [int(audit[k]) for k in ('objects_checked','residual','hot_objects','roots_per_fault')]==[args.objects,0,args.hot,args.roots]
        cfg=next(line.split(',') for line in (path/'run.log').read_text().splitlines() if line.startswith('CONFIG,'))
        assert list(map(int,cfg[2:]))==[args.hot,args.roots,args.objects,256]
        info=dict(system=system,single_node=single,mode=cfg[1],cpu=base,hot=args.hot,roots=args.roots,objects=args.objects,
                  binary=hashlib.sha256(exe.read_bytes()).hexdigest())
        flags=exe.parent/'.build'/cfg[1]/'flags'
        if cfg[1]=='shared':
            info['library']=hashlib.sha256((exe.parent/'libaep-fig13.so').read_bytes()).hexdigest()
        if flags.is_file():
            info['build']=flags.read_text().strip()
        (path/'config.json').write_text(json.dumps(info,indent=2))
        good = busy<.005 and max(int(x['first_ns']) for x in c)<1000000
        for i,e in enumerate(ev):
            target = (i+1)*10**9
            assert target<=int(e['exit_ns'])<=int(e['detected_ns'])<int(e['start_ns'])<int(e['end_ns'])<target+10**9
            assert int(e['calls'])==(2 if i and system!='aep' else 1)
            assert int(e['retired_units'])==(args.hot if i and system=='aep' else args.roots)
            good &= (int(e['start_ns'])-target-500000000<1000000 and int(e['exit_ns'])-target<1000000)
        (path/'smt.txt').write_text(str(busy))
        print('ok' if good else 'retry',round(busy,5),
              [(int(x['end_ns'])-int(x['start_ns']))/1e6 for x in ev],flush=True)
        if good:
            (path/'accepted').touch()
            break
    else:
        raise RuntimeError(f'no quiet trial for {path}')
