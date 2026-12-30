#include "common.h"
#include <vector>
#include "client.h"
#include "store.h"

int bench_fd,undo_fd,survivor_fd;
void *lt_store_memory(size_t bytes,int fd) {
    REQUIRE(bytes==aligned_bytes(bytes));
    return bench_mem("store",bytes,fd);
}
ns lock_start,lock_end;
static int logs[4],objfd[3];
static uint8_t *undo[4], *records[3], *base;
static LightningStore *store;
static LightningClient *cl;
static const size_t bytes=5ULL<<30, logsize=10485760, length=OBJECT_LOG_SIZE*sizeof(LogObjectEntry);
static uint64_t oid(int k,int i) { return 1ULL+(k-victims)*(2097152+8192)+i; }
static void setup() {
    store=new LightningStore("unused",bytes);
    bench_fd=store->store_fd_;
    base=(uint8_t*)store->store_header_;
    for(int k=0;k<workers;k++) {
        logs[k]=memfd_create("undo",0);
        REQUIRE(logs[k]>=0 && !ftruncate(logs[k],logsize));
        undo[k]=(uint8_t*)bench_mem("undo",logsize,logs[k]);
        if(k>=victims) {
            survivor_fd=memfd_create("survivor",0);
            REQUIRE(survivor_fd>=0 && !ftruncate(survivor_fd,2*length));
            void *survivor_log=bench_mem("survivor",2*length,survivor_fd);
            REQUIRE(!munmap(survivor_log,2*length));
            continue;
        }
        objfd[k]=memfd_create("counted",0);
        REQUIRE(objfd[k]>=0 && !ftruncate(objfd[k],length));
        records[k]=(uint8_t*)bench_mem("counted",length,objfd[k]);
        REQUIRE(records[k]!=MAP_FAILED && undo[k]!=MAP_FAILED);
    }
}
static void fetch(uint64_t id) {
    uint8_t *ptr=nullptr;
    size_t size=0;
    REQUIRE(!cl->Get(id,&ptr,&size) && ptr && size==64);
}
static void worker_init(int k) {
    undo_fd=logs[k];
    // Replace only the child's own, already reserved object-log mapping.
    if(k<victims) REQUIRE(mmap(base+bytes,length,PROT_READ|PROT_WRITE,
        MAP_FIXED|MAP_SHARED,objfd[k],0)==base+bytes);
    cl=new LightningClient(base,bytes,k<victims?0:1);
    if(k>=victims) {
        while(__atomic_load_n(&s->loaded,__ATOMIC_ACQUIRE)!=k-victims) usleep(100);
        for(int i=NOBJ-1;i>=0;--i) {
            uint8_t *p;
            uint64_t key=oid(k,i);
            REQUIRE(!cl->Create(key,&p,64));
            ((uint64_t*)p)[3]=key; ((uint64_t*)p)[7]=~key;
            REQUIRE(!cl->Seal(key));
            if(i<hot_per_owner()) s->hot[key_at(k,i)]=key;
        }
        __atomic_add_fetch(&s->loaded,1,__ATOMIC_RELEASE);
    } else {
        while(__atomic_load_n(&s->loaded,__ATOMIC_ACQUIRE)!=workers-victims) usleep(100);
        for(int i=0;i<roots_for(k)-BATCH;i++) fetch(s->hot[hot_key(k,i)]);
    }
}
static void prepared() {
    long long n=0;
    for(int i=0;i<HOT;i++) {
        auto j=store->find_object(s->hot[i]);
        REQUIRE(j>=0);
        n+=store->store_header_->object_entries[j].ref_count-1;
    }
    REQUIRE(n==2*ROOTS-BATCH*victims);
}
static void batch(int k,unsigned cursor) {
    if(k==0) {
        const uint64_t tmp=(1ULL<<39)+30000;
        for(int i=0;i<BATCH;i++) {
            uint8_t *p;
            REQUIRE(!cl->Create(tmp+i,&p,64) && !cl->Seal(tmp+i));
        }
        for(int i=0;i<BATCH;i++) REQUIRE(!cl->Release(tmp+i));
    } else {
        uint64_t ids[BATCH];
        for(int i=0;i<BATCH;i++) {
            ids[i]=k<victims?s->hot[hot_key(k,cursor+i)]:oid(k,(cursor+i)&(HOT-1));
            fetch(ids[i]);
        }
        for(auto x:ids) REQUIRE(!cl->Release(x));
    }
}
static void trigger(int k) {
    for(int i=roots_for(k)-BATCH;i<roots_for(k);i++) fetch(s->hot[hot_key(k,i)]);
}
static void recover() {
    for(int k=phase;k<(phase?3:1);k++) {
        REQUIRE(*(uint64_t*)undo[k]==0 && store->store_header_->lock_flag!=pid[k]);
        store->recover(base,undo[k],records[k],pid[k]);
        locked[calls]=lock_start-s->start;
        unlocked[calls]=lock_end-s->start;
        pass_end[calls++]=mono()-s->start;
        retired+=roots_for(k);
    }
}
static void audit_worker(int) {}
static void after_client() {}
static void verify() {
    retired=0;
    for(int k=0;k<victims;k++) {
        auto entries=(LogObjectEntry*)records[k];
        unsigned long n=0, distinct=0;
        for(int i=0;i<OBJECT_LOG_SIZE;i++) if(entries[i].in_use) {
            distinct++; n+=entries[i].in_use;
        }
        REQUIRE(n==(unsigned)roots_for(k) && distinct==HOT);
        retired+=n;
    }
    REQUIRE(retired==2*ROOTS && store->store_header_->lock_flag==0);
    const int n=NOBJ*(workers-victims);
    std::vector<bool> seen(n);
    for(int i=0;i<n;i++) {
        auto &o=store->store_header_->object_entries[i];
        int k=victims;
        uint64_t j=o.object_id-oid(k,0);
        REQUIRE(j<NOBJ && o.ref_count==1 && o.sealed && o.size==64);
        int index=(k-victims)*NOBJ+j;
        REQUIRE(!seen[index]); seen[index]=true;
        auto p=(uint64_t*)(base+o.offset);
        REQUIRE(p[3]==o.object_id && p[7]==~o.object_id);
    }
}
