"""Build isolated release copies of available versions and measure serial one-way transfers."""
import csv,sys,os,subprocess as sp,re,statistics as st,tempfile,shutil
from pathlib import Path
here=Path(__file__).resolve().parent
repo=here.parent.parent
os.sched_setaffinity(0,{5})
out=sys.argv[1]
# Use the public allocator tree, independent of the importing commit IDs.
versions={'original':'6bf17fcc4bcf000e3301520a319f76c519d3b243'}
phase1=os.getenv('AEP_PHASE1_TREE','aac88be5952c57664320a4a94795b378ae8fe882')
if sp.run(['git','cat-file','-e',phase1+'^{tree}'],cwd=repo,stderr=sp.DEVNULL).returncode==0:
    versions['phase1']=phase1
elif 'AEP_PHASE1_TREE' in os.environ:
    sys.exit('AEP_PHASE1_TREE must identify an available allocator directory tree')
else:
    print('Intermediate tree unavailable. Comparing original and updated only.', file=sys.stderr)
versions['updated']=None
cases={
 'hot20k':['20000','64','4','--mode=single','--dst=20'],
 'hot200k':['200000','64','4','--mode=single','--dst=20'],
 'distinct':[],
 'local':['1000000','64','4','--mode=single','--dst=2']
}
with tempfile.TemporaryDirectory(dir='.') as d:
    d=Path(d).resolve()
    for v,rev in versions.items():
        dest=d/v
        dest.mkdir()
        for sub in ['tests/transfer_bench','tests/aep_dsm_client']:
            shutil.copytree(repo/sub,dest/sub,ignore=shutil.ignore_patterns('*.o','*.a','transfer_bench'))
        if rev:
            ar=sp.check_output(['git','archive','--prefix=allocator/',rev],cwd=repo)
            sp.run(['tar','xf','-','-C',str(dest)],input=ar,check=True)
        else:
            shutil.copytree(repo/'allocator',dest/'allocator',ignore=shutil.ignore_patterns('*.o','*.a','aep-malloc'))
        sp.run(['make','-s','-j4','-C','allocator','DIRECT_LINK=1','CFLAGS=-O3 -g -mcmodel=medium -DAEP_DSM_DIRECT_LINK'],cwd=dest,check=True)
        sp.run(['make','-s','-C','tests/transfer_bench','DIRECT_LINK=1'],cwd=dest,check=True)
        sp.run(['gcc','-O2','-DAEP_DSM_DIRECT_LINK','-Itests/aep_dsm_client',str(here/'distinct.c'),'allocator/libaepmalloc.a','-latomic','-o','distinct'],cwd=dest,check=True)
    with open(out,'x') as f:
        w=csv.writer(f)
        w.writerow(['case','version','trial','ns'])
        for case,args in cases.items():
            data={v:[] for v in versions}
            for i in range(10):
                order=list(versions)
                j=i%len(order)
                for v in order[j:]+order[:j]:
                    exe='tests/transfer_bench/transfer_bench' if args else 'distinct'
                    log=sp.check_output(['taskset','-c','44',str(d/v/exe),*args],text=True,timeout=30)
                    t=float(re.search(r'latency = ([0-9.]+) ns/transfer',log)[1])
                    if i:
                        w.writerow([case,v,i,t]); f.flush()
                        data[v].append(t)
            for v,ts in data.items():
                print(case,v,st.median(ts),min(ts),max(ts),flush=True)
