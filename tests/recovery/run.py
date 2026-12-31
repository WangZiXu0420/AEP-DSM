import argparse
import csv
import hashlib
import json
import os
from pathlib import Path
import subprocess
import time

systems = ('aep', 'cxl', 'lightning')


def cpus():
    allowed = os.sched_getaffinity(0)
    bases = [int(os.environ['FIG13_CPU'])] if 'FIG13_CPU' in os.environ else [44, *sorted(allowed)]
    for base in bases:
        cores = set(range(base, base + 5))
        if not cores <= allowed:
            continue
        siblings, nodes = set(), set()
        for i in cores:
            cpu = Path(f'/sys/devices/system/cpu/cpu{i}')
            nodes.update(x.name for x in cpu.glob('node[0-9]*'))
            for entry in (cpu/'topology/thread_siblings_list').read_text().strip().split(','):
                bounds = list(map(int, entry.split('-')))
                siblings.update(set(range(bounds[0], bounds[-1]+1)) - {i})
        if not cores & siblings and len(nodes) == 1:
            return base, siblings
    raise RuntimeError('FIG13_CPU')


def utilization():
    with open('/proc/schedstat') as f:
        return {int(t[0][3:]): int(t[7]) for t in map(str.split, f)
                if t and t[0].startswith('cpu')}


def rows(path):
    with path.open() as f:
        return list(csv.DictReader(f))


def validate(path, args, system, base, busy):
    c = rows(path/'clients.csv')
    ev = rows(path/'events.csv')
    log = (path/'run.log').read_text().splitlines()
    cfg = next(line.split(',') for line in log if line.startswith('CONFIG,'))
    single = any(line.startswith('MAP,single,') for line in log)
    roots = args.roots or (1000000 if single else 8000000)
    assert list(map(int, cfg[2:])) == [args.hot, roots, args.objects, 256]
    assert len(c) == len({row['pid'] for row in c}) == 4
    other = 0 if single else roots//2
    assert [int(row['roots']) for row in c] == [roots, other, other, 0]
    assert [int(row['cpu']) for row in c] == [base, base+1, base+2, base+4]
    assert [x['level'] for x in ev] == (['client'] if single else ['client','node'])
    assert len({x['t0_ns'] for x in ev}) == 1
    shared = roots*args.shared//100
    private = (roots-shared)//2
    audit = [args.objects, 0, args.hot, roots]
    if not single:
        audit.extend([shared, roots-shared, private])
        batches = int(c[3]['batches'])
        assert batches and all(int(x['batches']) == 0 for x in c[:3])
        assert list(map(int, rows(path/'work.csv')[0].values())) == [batches]+[128*batches]*3
        assert (path/'c4.bin').stat().st_size == 4*batches
    assert list(map(int, rows(path/'audit.csv')[0].values())) == audit
    if system == 'lightning':
        assert list(map(int, rows(path/'replay.csv')[0].values())) == [4, 2*roots, 2*private]
        owners = rows(path/'owners.csv')
        assert len(owners) == 2
        for i, row in enumerate(owners):
            assert row['owner_at_detection'] == row['owner_at_recovery'] == c[i]['pid']
    good = busy < .005 and max(int(x['first_ns']) for x in c) < 1000000
    for i, e in enumerate(ev):
        target = (i+1)*10**9
        exit_ns, detected, start, end = (int(e[k]) for k in ('exit_ns','detected_ns','start_ns','end_ns'))
        assert target <= exit_ns <= detected < start < end < (4000000000 if i else 2000000000)
        assert start >= exit_ns + 500000000
        assert int(e['calls']) == (2 if i and system != 'aep' else 1)
        retired = roots if single or system != 'aep' else (args.hot if i else shared)
        assert int(e['retired_units']) == retired
        good &= start-target-500000000 < 1000000
    info = dict(system=system, single_node=single, mode=cfg[1], cpu=base, hot=args.hot,
                roots=roots, objects=args.objects, shared=None if single else args.shared,
                binary=hashlib.sha256((args.bin_dir/system).read_bytes()).hexdigest())
    flags = args.bin_dir/'.build'/cfg[1]/'flags'
    if cfg[1] == 'shared':
        info['library'] = hashlib.sha256((args.bin_dir/'libaep-fig13.so').read_bytes()).hexdigest()
    if flags.is_file():
        info['build'] = flags.read_text().strip()
    (path/'config.json').write_text(json.dumps(info, indent=2))
    (path/'smt.txt').write_text(str(busy))
    times = [(int(x['end_ns'])-int(x['start_ns']))/1e6 for x in ev]
    print(path, 'ok' if good else 'retry', times, flush=True)
    return good


def run(args):
    if not __debug__:
        raise RuntimeError('assertions disabled')
    base, siblings = cpus()
    env = dict(os.environ, FIG13_CPU=str(base), FIG13_HOT=str(args.hot),
               FIG13_SHARED=str(args.shared), FIG13_OBJECTS=str(args.objects))
    if args.roots is not None:
        env['FIG13_ROOTS'] = str(args.roots)
    else:
        env.pop('FIG13_ROOTS', None)
    for system in systems if args.system == 'all' else [args.system]:
        exe = (args.bin_dir/system).resolve(strict=True)
        for r in range(1, args.runs+1):
            for attempt in range(1, 5):
                path = args.out/system/f'r{r}-{attempt}'
                path.mkdir(parents=True)
                before = utilization()
                ts = time.monotonic_ns()
                with (path/'run.log').open('w') as f:
                    subprocess.run([exe], env=env, cwd=path, stdout=f,
                                   stderr=subprocess.STDOUT, timeout=310, check=True)
                dt = time.monotonic_ns()-ts
                after = utilization()
                busy = max([0]+[(after[j]-before[j])/dt for j in siblings if j in after])
                if validate(path, args, system, base, busy):
                    (path/'accepted').touch()
                    break
            else:
                raise RuntimeError(path)


def options():
    p = argparse.ArgumentParser()
    p.add_argument('--runs', type=int, default=5)
    p.add_argument('--system', choices=['all', *systems], default='aep')
    p.add_argument('--out', type=Path, default=Path('runs'))
    p.add_argument('--bin-dir', type=Path, default=Path(__file__).resolve().parent)
    p.add_argument('--hot', type=int, default=1024)
    p.add_argument('--roots', type=int)
    p.add_argument('--objects', type=int, default=2000000)
    p.add_argument('--shared', type=int, choices=(25,50,75), default=25)
    args = p.parse_args()
    if not 1 <= args.hot <= 65536 or args.hot & (args.hot-1):
        p.error('--hot')
    if args.system in ('all', 'lightning') and args.hot > 1024:
        p.error('--hot')
    if args.roots is not None and (args.roots % 16 or not 0 < args.roots <= 8000000):
        p.error('--roots')
    if args.runs < 1 or not args.hot <= args.objects <= 2000000:
        p.error('--runs / --objects')
    return args


if __name__ == '__main__':
    run(options())
