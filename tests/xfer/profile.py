"""Instrument a disposable build. Never change the measured release binaries."""
from pathlib import Path
import tempfile,shutil,re,subprocess as sp,csv,sys,statistics as st
here=Path(__file__).resolve().parent
root=Path(sys.argv[1]).resolve()
name=sys.argv[2]
def patch(s):
    s=re.sub(r'\bFLUSH\(([^;]*)\);',r'WRITEBACK(\1);',s)
    s=s.replace('FENCE;', 'ORDER();')
    s=re.sub(r'(\*log = \(log_cell_t\)\{[^}]*\});',r'RECORD((\1));',s)
    s=re.sub(r'if \((atomic_compare_exchange_weak_explicit\([^;]*?memory_order_acquire\))\) break;',r'if (ATTEMPT(\1)) break;',s)
    s=re.sub(r'(\*slot = offset|atomic_store\(seen, seq\)|atomic_store_explicit\(era\(id, id\), epoch, memory_order_release\));',r'WITNESS(\1);',s)
    s=re.sub(r'(atomic_store_explicit\(&q->(?:head|tail), pos \+ 1, memory_order_release\));',r'CURSOR(\1);',s)
    s=s.replace('__atomic_store_n(slot, entry, __ATOMIC_RELEASE);',
                'RECORD(__atomic_store_n(slot, entry, __ATOMIC_RELEASE));')
    return s
with tempfile.TemporaryDirectory(dir='.') as directory:
    a=Path(directory).resolve()/'allocator'
    shutil.copytree(root/'allocator',a,ignore=shutil.ignore_patterns('*.o','*.a','aep-malloc'))
    for f in ('mailbox.c','level-1-ref.c','transfer-level-1.c'):
        path=a/f
        path.write_text(patch(path.read_text()))
    flags=['-O3','-g','-mcmodel=medium','-DAEP_DSM_DIRECT_LINK','-include',str(here/'probe.h')]
    sp.run(['make','-s','-C',str(a),'-j4','DIRECT_LINK=1','CFLAGS='+' '.join(flags)],check=True)
    exe=a/'probe'
    sp.run(['gcc',*flags,'-I'+str(a),str(here/'profile.c'),str(a/'libaepmalloc.a'),'-latomic','-pthread','-o',str(exe)],check=True)
    samples={}
    with open(name+'.csv','x') as out, open(name+'.meta','x') as meta:
        wr=csv.writer(out)
        wr.writerow(('run','direction','site','count','raw_ns','corrected_ns'))
        for i in range(7):
            log=sp.check_output(['taskset','-c','44',str(exe)],text=True,timeout=30)
            for line in log.splitlines():
                if line.startswith('META,'): print(line,file=meta)
                if line.startswith('DATA,'):
                    _,d,k,c,r,t=line.split(',')
                    wr.writerow([i,d,k,c,r,t])
                    samples.setdefault((d,k),[]).append((float(c),float(t)))
    for (d,k),v in samples.items():
        print(d,k,st.median(x for x,y in v),round(st.median(y for x,y in v),2))
