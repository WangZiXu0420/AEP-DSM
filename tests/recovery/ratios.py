import argparse
from pathlib import Path

from run import rows, run, systems


def plot(root):
    from plot import colors, durations, export, np, plt, save, trials
    data = []
    shares = (25, 50, 75)
    for share in shares:
        for system in systems:
            paths = trials(root/str(share), system)
            if not paths:
                raise ValueError((share, system))
            for p in paths:
                audit = rows(p/'audit.csv')[0]
                if int(audit['shared_refs']) != 8000000*share//100 or int(audit['private_objects']) != 4000000*(100-share)//100:
                    raise ValueError(p)
            for level, times in zip(('client', 'node'), durations(paths).T):
                data.append(dict(shared_pct=share, system=system, level=level,
                                 runs=len(times), median_ms=np.median(times),
                                 min_ms=times.min(), max_ms=times.max()))
    save(root/'ratios.csv', data)
    fig, axes = plt.subplots(1, 2, figsize=(12.5, 4.9), sharey=True)
    fig.subplots_adjust(left=.08, right=.985, bottom=.2, top=.77, wspace=.08)
    limit = 50*np.ceil((max(r['median_ms'] for r in data)+35)/50)
    for ax, level, title in zip(axes, ('client', 'node'), ('Client failure', 'Simulated node failure')):
        ax.set_title(title, fontsize=13.5, weight='bold', loc='left', pad=12)
        ax.grid(axis='y', color='#D8E1EA', lw=.65)
        ax.set_ylim(0, limit)
        ax.set_xticks(range(len(shares)), [f'{s}%' for s in shares])
        for j, system in enumerate(systems):
            values = [r['median_ms'] for r in data if r['level'] == level and r['system'] == system]
            bars = ax.bar(np.arange(len(shares))+(j-1)*.265, values, .235, color=colors[system])
            ax.bar_label(bars, fmt='%.1f', padding=3, color=colors[system], fontsize=9.7, weight='bold')
    axes[0].set_ylabel('Recovery time (ms)', fontsize=13)
    fig.text(.53, .045, 'Shared references per fault (8 million total, 2 references per private object)',
             ha='center', fontsize=12)
    export(fig, root/'ratios', systems)


if __name__ == '__main__':
    parser = argparse.ArgumentParser()
    parser.add_argument('--runs', type=int, default=1)
    parser.add_argument('--bin-dir', type=Path, default=Path(__file__).resolve().parent)
    parser.add_argument('--out', type=Path, default=Path('runs/ratios'))
    mode = parser.add_mutually_exclusive_group()
    mode.add_argument('--plot-only', action='store_true')
    mode.add_argument('--data-only', action='store_true')
    args = parser.parse_args()
    if args.runs < 1:
        parser.error('--runs')
    if not args.plot_only:
        for share in (25, 50, 75):
            run(argparse.Namespace(bin_dir=args.bin_dir, runs=args.runs, system='all',
                                   out=args.out/str(share), shared=share, hot=1024,
                                   roots=8000000, objects=2000000))
    if not args.data_only:
        plot(args.out)
