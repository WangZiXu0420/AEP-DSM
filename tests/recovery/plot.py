import csv
import json
import sys
from pathlib import Path

import matplotlib as mpl
import numpy as np

mpl.use('Agg')
from matplotlib import pyplot as plt
from matplotlib.lines import Line2D
from matplotlib.ticker import NullFormatter

from run import rows, systems

colors = {'aep': '#007F70', 'cxl': '#0065AB', 'lightning': '#D74714'}
names = {'aep': 'AEP-DSM', 'cxl': 'CXL-SHM with CLWB', 'lightning': 'Lightning (counted log)'}
ink = '#142E44'
mpl.rcParams.update({'font.family': 'DejaVu Sans', 'font.size': 12, 'text.color': ink,
                     'axes.labelcolor': ink, 'axes.edgecolor': '#496179', 'pdf.fonttype': 42,
                     'xtick.color': '#405970', 'ytick.color': '#405970', 'svg.fonttype': 'none',
                     'axes.spines.top': False, 'axes.spines.right': False, 'axes.axisbelow': True,
                     'path.simplify': False, 'lines.solid_capstyle': 'butt'})


def save(path, data):
    with path.open('w', newline='') as f:
        writer = csv.DictWriter(f, fieldnames=data[0])
        writer.writeheader()
        writer.writerows(data)


def export(fig, path, keys):
    handles = [Line2D([], [], color=colors[k], lw=3) for k in keys]
    fig.legend(handles, [names[k] for k in keys], loc='upper center', ncol=len(keys),
               frameon=False, fontsize=13)
    for ext in ('svg', 'pdf', 'png'):
        fig.savefig(path.with_suffix('.'+ext), dpi=160)
    plt.close(fig)


def trials(root, system):
    return sorted(p.parent for p in (root/system).glob('*/accepted'))


def durations(paths):
    return np.array([[(int(e['end_ns'])-int(e['start_ns']))/1e6
                      for e in rows(p/'events.csv')] for p in paths])


def curve(path, events, grid, lightning):
    t = np.fromfile(path/'c4.bin', dtype='<u4').astype('int64')
    if not len(t) or np.any(np.diff(t) <= 0):
        raise ValueError(path)
    lo, hi = grid-1500000, grid+1500000
    if lightning:
        for e in events:
            a, b = int(e['exit_ns']), int(e['end_ns'])
            if t.searchsorted(a) != t.searchsorted(b):
                continue
            lo[(grid >= b) & (lo < b)] = b
            hi[(grid < a) & (hi > a)] = a
            mask = (grid >= a) & (grid < b)
            lo[mask] = np.maximum(lo[mask], a)
            hi[mask] = np.minimum(hi[mask], b)
    return (t.searchsorted(hi)-t.searchsorted(lo))*512000./(hi-lo)


def timeline(root, out):
    out.mkdir(parents=True, exist_ok=True)
    chosen, stats = {}, []
    layout = set()
    for system in systems:
        paths = trials(root, system)
        if not paths:
            continue
        for p in paths:
            cfg = json.loads((p/'config.json').read_text())
            layout.add(tuple(cfg[k] for k in ('single_node','hot','roots','objects','shared')))
        times = durations(paths)
        median = np.median(times, axis=0)
        index = np.argmin(np.abs(times/median-1).sum(axis=1))
        path = paths[index]
        events = rows(path/'events.csv')
        chosen[system] = path, events
        for i, e in enumerate(events):
            stats.append(dict(system=system, level=e['level'], runs=len(paths), trial=path.name,
                              plotted_ms=times[index,i], median_ms=median[i],
                              min_ms=times[:,i].min(), max_ms=times[:,i].max()))
    if len(layout) != 1:
        raise ValueError(root)
    single, hot, roots, objects, shared = layout.pop()
    save(out/'summary.csv', stats)
    stop = 2 if single else 4
    grid = np.arange(1500000, stop*10**9-1499999, 100000, dtype='int64')
    if 'lightning' in chosen:
        edges = [int(e[k]) for e in chosen['lightning'][1] for k in ('exit_ns','end_ns')]
        grid = np.union1d(grid, edges)
    x = grid/1e9
    rates = {k: curve(p, events, grid, k == 'lightning') for k, (p, events) in chosen.items()}
    header = 'time_s,' + ','.join(k+'_mops' for k in rates)
    np.savetxt(out/'throughput.csv', np.column_stack([x, *rates.values()]),
               fmt='%.9f', delimiter=',', header=header, comments='')
    fig, ax = plt.subplots(figsize=(13,6.5))
    fig.subplots_adjust(left=.095, right=.98, bottom=.135, top=.68)
    panel = fig.add_axes([.095,.68,.885,.20], sharex=ax)
    panel.set_ylim(-.6, len(chosen)+.65)
    panel.set_axis_off()
    panel.axhspan(-.6, len(chosen)+.65, color='#F5F8FA')
    if not single:
        panel.text(.04, len(chosen)+.24, 'C4   50% private / 50% shared', fontsize=10, weight='bold')
        panel.text(.04, len(chosen)-.24, f'{shared}% shared refs / {roots*(100-shared)/2e8:g}M private objects',
                   fontsize=9, color='#48637A')
    for i, k in enumerate(chosen):
        panel.text(.04, len(chosen)-1-i, names[k], color=colors[k], fontsize=10.5,
                   weight='bold', va='center')
    for j in range(1 if single else 2):
        left = j+1
        for axis in (ax, panel):
            axis.axvspan(left, left+.5, color='#EDF2F7')
        for pos, label in ((left, 'C1 exits' if j == 0 else 'C2 and C3 exit'), (left+.5, 'Recovery starts')):
            ax.axvline(pos, ls='--', color='#526880', lw=.85)
            panel.vlines(pos, -.6, len(chosen)-.55, ls='--', color='#526880', lw=.85)
            panel.text(pos, len(chosen), label, ha='center', va='center', fontsize=10.5)
        panel.text(left+.25, (len(chosen)-1)/2, '500 ms', ha='center', va='center',
                   fontsize=10, color='#576E84')
        for i, (k, (_, events)) in enumerate(chosen.items()):
            e = events[j]
            a, b = int(e['start_ns'])/1e9, int(e['end_ns'])/1e9
            inside = b-a > .22
            y = len(chosen)-1-i
            panel.barh(y, b-a, left=a, height=.76 if inside else .43, color=colors[k])
            panel.text((a+b)/2 if inside else b+.02, y, f'{1000*(b-a):.1f} ms',
                       color='white' if inside else colors[k], fontsize=9.2,
                       ha='center' if inside else 'left', weight='bold', va='center')
    floor = 10**-1.34
    ax.set_yscale('log', base=10)
    ax.set_ylim(floor, 400)
    ax.set_yticks([floor,.1,1,10,100], ['0',r'$10^{-1}$',r'$10^0$',r'$10^1$',r'$10^2$'])
    ax.yaxis.set_minor_formatter(NullFormatter())
    ax.grid(axis='y', color='#D4DFEA', lw=.8)
    ax.set_xlim(0, stop)
    ax.set_xticks(np.arange(0, stop+.1, .5))
    ax.set_xlabel('Time (s)', fontsize=14)
    ax.set_ylabel('C4 throughput (MOPS)', fontsize=14)
    for k, y in rates.items():
        ax.step(x, np.maximum(y, floor), where='post', color=colors[k], lw=1.15, clip_on=False)
    export(fig, out/'Figure13', chosen)


if __name__ == '__main__':
    timeline(*map(Path, sys.argv[1:3]))
