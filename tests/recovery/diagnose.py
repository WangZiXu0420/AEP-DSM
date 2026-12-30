"""Summarize the backing mappings and monitor faults of accepted trials."""
import csv
from collections import Counter
from pathlib import Path
import sys

expected = {
    'aep': 'trace DSM mirror-B mirror-A groups slots keep anchor',
    'cxl': 'trace CXL keep keep keep keep',
    'lightning': 'trace store undo undo undo undo counted counted counted survivor',
}

def audit(path):
    labels = []
    total = 0
    for line in (path/'run.log').read_text().splitlines():
        if not line.startswith('MAP,'):
            continue
        _, label, size, rss, pmd = line.split(',')
        if not (int(size) > 0 and int(size) % 2048 == 0 and size == rss == pmd):
            raise ValueError(f'{path}: {line}')
        labels.append(label)
        total += int(size)
    layout = expected[path.parent.name]
    if path.parent.name == 'aep' and 'single' in labels:
        layout = 'trace single keep slots'
    if Counter(labels) != Counter(layout.split()):
        raise ValueError(f'{path}: invalid mapping list {labels}')
    return total, 'single' in labels

def main(root, output):
    output.mkdir(exist_ok=True,parents=True)
    accepted = sorted(root.glob('*/*/accepted'))
    if not accepted:
        raise ValueError('No accepted trials')
    with (output/'memory.csv').open('w', newline='') as f:
        w = csv.writer(f)
        w.writerow(['system','trial','initial_MiB','initial_PMD_pct','setup_s','ready_s',
                    'client_minor','client_major','node_minor','node_major','smt_busy_pct'])
        for flag in accepted:
            run = flag.parent
            total, single = audit(run)
            with (run/'faults.csv').open() as events:
                rows = list(csv.DictReader(events))
            if [r['level'] for r in rows] != (['client'] if single else ['client','node']):
                raise ValueError(f'{run}: unexpected recovery sequence')
            c = rows[0]
            n = {'minor':'','major':''} if single else rows[1]
            w.writerow([run.parent.name, run.name, total//1024, 100,
                        int(c['setup_ns'])/1e9, int(c['ready_ns'])/1e9,
                        c['minor'],c['major'],n['minor'],n['major'],
                        100*float((run/'smt.txt').read_text())])

if __name__ == '__main__':
    main(*map(Path, sys.argv[1:3]))
