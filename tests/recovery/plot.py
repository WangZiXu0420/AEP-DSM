"""Figure 13. All time axes use the same clock within a run."""
import csv
import json
import sys
from pathlib import Path
import numpy as np
import matplotlib as mpl
mpl.use('Agg')
from matplotlib import pyplot as plt
from matplotlib.lines import Line2D
from matplotlib.ticker import FixedLocator, NullFormatter

src, out = map(Path, sys.argv[1:3])
out.mkdir(exist_ok=True,parents=True)
colors={'aep':'#007F70','cxl':'#7246B5','lightning':'#D74714'}
names={'aep':'AEP-DSM','cxl':'CXL-SHM without CLWB','lightning':'Lightning · counted log'}
ink='#142E44'
mpl.rcParams.update({'font.family':'DejaVu Sans','font.size':12,'text.color':ink,'axes.labelcolor':ink,
    'axes.edgecolor':'#496179','xtick.color':'#405970','ytick.color':'#405970','pdf.fonttype':42,
    'svg.fonttype':'none','axes.linewidth':.85,'axes.spines.top':False,'axes.spines.right':False,
    'axes.axisbelow':True,'path.simplify':False,'lines.solid_capstyle':'butt'})
levels=['client','node']
if any(cfg.exists() and json.loads(cfg.read_text()).get('single_node') for cfg in
       (x.parent/'config.json' for x in (src/'aep').glob('*/accepted'))):
    levels=['client']
    names['aep']='AEP-DSM (single node)'
duration=len(levels)+1
M=10**6
S=1000*M
floor=10**-1.34
def rows(path):
    with path.open() as f:
        return list(csv.DictReader(f))
def save(name,data):
    with (out/name).open('w',newline='') as f:
        w=csv.DictWriter(f,fieldnames=list(data[0]))
        w.writeheader()
        w.writerows(data)
def trace(path,k):
    t=np.fromfile(path/f'c{k}.bin',dtype='<u4').astype('int64')
    assert len(t)==int(rows(path/'clients.csv')[k-1]['batches']) and np.all(np.diff(t)>0)
    return t
def rate(t,a,b):
    return (np.searchsorted(t,b)-np.searchsorted(t,a))*512000./(b-a)
def record(path):
    t=trace(path,4)
    clients=rows(path/'clients.csv')
    e=rows(path/'events.csv')
    if [row['level'] for row in e]!=levels:
        raise ValueError('Mixed failure scenarios')
    result=[]
    for i,x in enumerate(e):
        assert x['level']==levels[i]
        a,b=int(x['start_ns']),int(x['end_ns'])
        exits=[int(c['finish_ns']) for c in (clients[:1] if i==0 else clients[1:3])]
        base=rate(t,a-100*M,a)
        during=rate(t,a,b)
        held=sum(int(p['unlock_ns'])-int(p['lock_ns']) for p in rows(path/'passes.csv') if p['level']==levels[i])
        result.append(dict(system=path.parent.name,level=x['level'],trial=path.name,
            exit_ms=max(exits)/M,skew_us=(max(exits)-min(exits))/1000,detect_ms=(int(x['detected_ns'])-max(exits))/M,
            begin_ms=a/M,end_ms=b/M,recovery_ms=(b-a)/M,baseline_mops=base,during_mops=during,
            post_mops=rate(t,b,b+100*M),change_pct=(during/base-1)*100,lock_ms=held/M,
            calls=int(x['calls']),cas_retries=int(x['cas_retries']),retired=int(x['retired_units']),
            released_segments=int(x['segments_returned']),released_chunks=int(x['chunks_returned']),
            residual=int(rows(path/'audit.csv')[0]['residual'])))
    return result
trials=[]
summary=[]
chosen={}
# Preserve historical directories (without config.json) while preventing
# comparisons across workload sizes or binaries inside one system.
workloads=set()
for sysname in names:
    paths=sorted(x.parent for x in (src/sysname).glob('*/accepted'))
    if not paths:
        continue
    builds=set()
    for path in paths:
        audit=rows(path/'audit.csv')[0]
        shape=tuple(int(audit[k]) for k in ('hot_objects','roots_per_fault','objects_checked'))
        metadata=path/'config.json'
        config=json.loads(metadata.read_text()) if metadata.exists() else {}
        workloads.add((shape,config.get('cpu')))
        builds.add((config.get('mode'),config.get('binary'),config.get('library')))
    if len(workloads)!=1 or len(builds)!=1:
        raise ValueError('Mixed configurations. Plot each workload and build separately.')
    runs=[record(x) for x in paths]
    trials.extend(x for pair in runs for x in pair)
    lengths=np.array([[x['recovery_ms'] for x in pair] for pair in runs])
    # Keep one whole run. Pick the closest to both median durations by relative L1 distance.
    mid=np.median(lengths,axis=0)
    selected=int(np.argmin(np.sum(abs(lengths/mid-1),axis=1)))
    chosen[sysname]=paths[selected]
    for i,level in enumerate(levels):
        row=dict(system=sysname,level=level,runs=len(paths),plotted=paths[selected].name)
        for k in list(runs[0][i])[3:]:
            row[k]=np.median([pair[i][k] for pair in runs])
        summary.append(row)
save('trials.csv',trials)
save('summary.csv',summary)
def publish(f,name):
    for ext in ('svg','pdf','png'):
        f.savefig(out/(name+'.'+ext),dpi=175,facecolor='white')
    plt.close(f)
def style(a):
    a.set_yscale('log',base=10)
    a.set_ylim(floor,1000)
    a.set_yticks([floor,.1,1,10,100,1000],['0','10⁻¹','10⁰','10¹','10²','10³'])
    a.yaxis.set_minor_locator(FixedLocator([v*10.**k for k in range(-1,3) for v in range(2,10)]))
    a.yaxis.set_minor_formatter(NullFormatter())
    a.yaxis.grid(color='#D4DFEA',lw=.8)
    a.set_ylabel('Throughput (MOPS)',fontsize=14)
    a.tick_params(pad=6)
def events(a):
    for i,label in enumerate(('C1 exits','C2 and C3 exit')[:len(levels)]):
        a.axvspan(1+i,1.5+i,color='#EDF2F7',alpha=.78,zorder=0)
        for x,n in ((1+i,label),(1.5+i,'Recovery')):
            a.axvline(x,ymax=.88,ls=(0,(4,3)),color='#526880',lw=.83,zorder=1)
            a.text(x,.957,n,ha='center',va='top',fontsize=10.2,transform=a.get_xaxis_transform(),color='#344C64')
    a.set_xlim(0,duration)
    ticks=np.arange(0,duration+.01,.5)
    a.set_xticks(ticks,[f'{v:g}' for v in ticks])
    a.set_xlabel('Time (s)',fontsize=14,labelpad=8)
def rolling(t,grid,width):
    # Estimate fractional boundary batches by interpolation, with overlapping windows.
    count=np.arange(len(t),dtype=float)
    a,b=grid-width/2,grid+width/2
    return (np.interp(b,t,count)-np.interp(a,t,count))*512000./width
def overview(arms,filename):
    f,a=plt.subplots(figsize=(12,5.35))
    f.subplots_adjust(left=.098,right=.98,top=.858,bottom=.175)
    style(a)
    events(a)
    grid=np.arange(1500000,duration*S-1499999,100000,dtype=np.int64)
    data=[grid/S]
    for j,key in enumerate(arms):
        t=trace(chosen[key],4)
        y=rolling(t,grid,3000000)
        for p in rows(chosen[key]/'passes.csv'):
            if int(p['lock_ns']):
                y[(grid>=int(p['lock_ns']))&(grid<=int(p['unlock_ns']))]=0
        data.append(y)
        a.step(grid/S,np.maximum(y,floor),where='post',color=colors[key],lw=[1.05,.92,.67][list(names).index(key)],zorder=4)
    f.legend([Line2D([],[],color=colors[k],lw=3) for k in arms],[names[k] for k in arms],
             loc='upper center',bbox_to_anchor=(.53,.995),ncol=3,frameon=False,fontsize=14)
    np.savetxt(out/(filename+'.csv'),np.asarray(data).T,fmt='%.6f',delimiter=',',
        header='time_s,'+','.join(k+'_c4_mops' for k in arms),comments='')
    publish(f,filename)
overview(list(chosen),'Figure13')
if len(chosen)>2:
    overview(['aep','cxl'],'Figure13-AEP-CXL')
def detail(a,key,stage):
    root=chosen[key]
    ev=rows(root/'events.csv')[stage]
    zero=int(ev['start_ns'])
    end=(int(ev['end_ns'])-zero)/M
    t=trace(root,4)
    t=t[np.searchsorted(t,zero-5*M)-1:np.searchsorted(t,zero+60*M)+2]
    x=(t-zero)/M
    y=512000./np.diff(t)
    xx=np.repeat(x,2)[1:-1]
    yy=np.repeat(y,2)
    # Draw measured lock ownership intervals on the separate zero line.
    for p in rows(root/'passes.csv'):
        if p['level']!=levels[stage] or int(p['lock_ns'])==0:
            continue
        left,right=[(int(p[k])-zero)/M for k in ('lock_ns','unlock_ns')]
        i,j=np.searchsorted(xx,[left,right])
        xx=np.r_[xx[:i],left,left,right,right,xx[j:]]
        yy=np.r_[yy[:i],yy[i-1],floor,floor,yy[j],yy[j:]]
    a.plot(xx,np.maximum(yy,floor),color=colors[key],lw=.48 if key!='lightning' else .8,zorder=4)
    a.hlines(470,0,end,color=colors[key],lw=2.1)
    a.text(end+.7,470,f'{end:.2f} ms',va='center',fontsize=9.5,color=colors[key])
f,axes=plt.subplots(len(chosen),len(levels),figsize=(12,2.55*len(chosen)+.9),squeeze=False)
f.subplots_adjust(left=.112,right=.978,top=.912,bottom=.100,hspace=.28,wspace=.11)
for i,key in enumerate(chosen):
    for j in range(len(levels)):
        a=axes[i,j]
        style(a)
        a.set_xlim(-5,60)
        a.set_xticks(np.arange(0,61,10))
        a.axvline(0,color='#657A90',ls='--',lw=.8)
        if not i:
            a.set_title(['Client recovery','Node recovery'][j],fontsize=15,pad=13)
        if j:
            a.tick_params(labelleft=False)
            a.set_ylabel('')
        else:
            a.set_ylabel(['AEP-DSM','CXL-SHM','Lightning'][list(names).index(key)],fontsize=12)
        if i+1<len(chosen):
            a.tick_params(labelbottom=False)
        a.tick_params(labelsize=10)
        detail(a,key,j)
f.text(.52,.023,'Time from each recovery start (ms)',ha='center',fontsize=14)
f.text(.015,.50,'C4 throughput (MOPS)',ha='center',va='center',rotation=90,fontsize=14)
publish(f,'Figure13-detail')
# Two recovery events in one continuously measured run for each target.
for key,root in chosen.items():
    f,a=plt.subplots(figsize=(10.9,4.75))
    f.subplots_adjust(left=.108,right=.973,top=.84,bottom=.19)
    x=np.arange(-10,60,.025)
    t=trace(root,4)
    c=['#087F76','#7853B7']
    data=[x]
    for i,e in enumerate(rows(root/'events.csv')):
        grid=x*M+int(e['start_ns'])
        y=rolling(t,grid,1000000)
        for r in rows(root/'passes.csv'):
            if int(r['lock_ns']) and r['level']==e['level']:
                y[(grid>=int(r['lock_ns']))&(grid<=int(r['unlock_ns']))]=0
        data.append(y)
        a.step(x,y,where='post',color=c[i],lw=1.2 if not i else 1.07,alpha=.94,
               label=['Client recovery','Node recovery'][i])
    a.axvline(0,color='#526880',lw=.9,ls='--')
    a.grid(axis='y',lw=.7,color='#D4DFEA')
    a.set_xlim(-10,60)
    a.set_ylim(bottom=0,top=max(float(np.max(v)) for v in data[1:])*1.13)
    if key=='aep':
        lo=min(float(np.min(v)) for v in data[1:])
        hi=max(float(np.max(v)) for v in data[1:])
        a.set_ylim(np.floor(lo)-1,np.ceil(hi)+1)
    a.set_xlabel('Time from each recovery start (ms)',fontsize=14)
    a.set_ylabel('C4 throughput (MOPS)',fontsize=14)
    f.legend(loc='upper center',ncol=2,frameon=False,bbox_to_anchor=(.535,.99),fontsize=13)
    a.set_title(names[key],loc='left',fontsize=12,color='#405970',pad=9)
    np.savetxt(out/(key+'-paired.csv'),np.asarray(data).T,fmt='%.6f',delimiter=',',
               header='relative_ms,'+','.join(l+'_recovery_c4_mops' for l in levels),comments='')
    publish(f,key+'-paired')
