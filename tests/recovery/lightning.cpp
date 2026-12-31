#include "common.h"
#include <vector>
#include "client.h"
#include "store.h"

extern unsigned long releases, frees, replayed;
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
static const size_t bytes=9ULL<<30, logsize=10485760, length=OBJECT_LOG_SIZE*sizeof(LogObjectEntry);
extern int log_capacity;
extern void mpk_unlock();

LightningClient::LightningClient(uint8_t *base, size_t size, int slot) {
    pid_=getpid();
    size_=size;
    base_=base;
    log_capacity=slot?2097152:OBJECT_LOG_SIZE;
    size_t log_bytes=log_capacity*sizeof(LogObjectEntry);
    if(slot) {
        base_=(uint8_t*)aep_reserve_dram(size+log_bytes);
        REQUIRE(base_!=MAP_FAILED);
        REQUIRE(mmap(base_,size,PROT_READ|PROT_WRITE,MAP_SHARED|MAP_FIXED,bench_fd,0)==base_);
        REQUIRE(mmap(base_+size,log_bytes,PROT_READ|PROT_WRITE,MAP_SHARED|MAP_FIXED,survivor_fd,0)==base_+size);
        REQUIRE(!munmap(base,size+length));
    }
    header_=(LightningStoreHeader*)base_;
    object_log_base_=base_+size;
    disk_=new UndoLogDisk(logsize,base_,size+log_bytes);
    object_log_=new ObjectLog(object_log_base_,size_,disk_);
    allocator_=new MemAllocator(header_,disk_);
    init_mpk();
}

void LightningClient::ExitGet(uint64_t key, long long *stamp, long long t0) {
    mpk_unlock();
    const timespec zero{};
    while(!__sync_bool_compare_and_swap(&header_->lock_flag,0,pid_))
        nanosleep(&zero,nullptr);
    disk_->BeginTx();
    sm_offset offset;
    size_t size;
    REQUIRE(!get_internal(key,&offset,&size) && size==64 && header_->lock_flag==getpid());
    *stamp=mono()-t0;
    _exit(77);
}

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
            REQUIRE(survivor_fd>=0 && !ftruncate(survivor_fd,length/2));
            void *survivor_log=bench_mem("survivor",length/2,survivor_fd);
            REQUIRE(!munmap(survivor_log,length/2));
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
        while(__atomic_load_n(&s->allocated,__ATOMIC_ACQUIRE)!=2-k) usleep(100);
        for(int i=private_for(k)-1;i>=0;--i) {
            uint64_t key=((uint64_t)(k+1)<<32)+(i/64000)*65536+1536+i%64000;
            uint8_t *p=nullptr;
            REQUIRE(!cl->Create(key,&p,64) && p);
            ((uint64_t*)p)[3]=key; ((uint64_t*)p)[7]=~key;
            REQUIRE(!cl->Seal(key));
            for(int j=1;j<aliases;j++) fetch(key);
        }
        for(int i=0;i<shared_for(k);i++) fetch(s->hot[hot_key(k,i)]);
        __atomic_add_fetch(&s->allocated,1,__ATOMIC_RELEASE);
    }
}
static void prepared() {
    long long n=0;
    for(int i=0;i<HOT;i++) {
        auto j=store->find_object(s->hot[i]);
        REQUIRE(j>=0);
        n+=store->store_header_->object_entries[j].ref_count-1;
    }
    REQUIRE(n==2*shared_for(0));
}
static void batch(int k,unsigned cursor) {
    const uint64_t tmp=(1ULL<<39)+2035000;
    for(int i=0;i<HALF;i++) {
        uint8_t *p=nullptr;
        REQUIRE(!cl->Create(tmp+i,&p,64) && p && !cl->Seal(tmp+i));
    }
    for(int i=0;i<HALF;i++) fetch(oid(k,(cursor+i)&(HOT-1)));
    for(int i=0;i<HALF;i++) REQUIRE(!cl->Release(tmp+i));
    for(int i=0;i<HALF;i++) REQUIRE(!cl->Release(oid(k,(cursor+i)&(HOT-1))));
}
static void trigger(int k) {
    if(k==2) __atomic_store_n(&s->peer_ready,1,__ATOMIC_RELEASE);
}
static void held_exit(int k) {
    if(k==1) {
        while(!__atomic_load_n(&s->peer_ready,__ATOMIC_ACQUIRE)) __asm__ volatile("pause");
    }
    cl->ExitGet(s->hot[hot_key(k,shared_for(k)-1)],&s->c[k].finish,s->start);
    _exit(90);
}
static ns first_release[2];
static int owner_detect[2], owner_recover[2];
static void confirm_owner(int k) {
    owner_detect[k]=__atomic_load_n(&store->store_header_->lock_flag,__ATOMIC_ACQUIRE);
    REQUIRE(owner_detect[k]==pid[k]);
    REQUIRE(mmap(base+bytes,length,PROT_READ|PROT_WRITE,MAP_FIXED|MAP_SHARED,objfd[k],0)==base+bytes);
    REQUIRE(*(uint64_t*)undo[k]==2);
}
static void recover() {
    for(int k=phase;k<(phase?3:1);k++) {
        REQUIRE(*(uint64_t*)undo[k]==(uint64_t)(k==phase?2:0));
        if(k==phase) {
            owner_recover[k]=__atomic_load_n(&store->store_header_->lock_flag,__ATOMIC_ACQUIRE);
            REQUIRE(owner_recover[k]==pid[k]);
        }
        store->recover(base,undo[k],records[k],pid[k]);
        locked[calls]=lock_start-s->start;
        unlocked[calls]=lock_end-s->start;
        if(!calls) first_release[phase]=unlocked[calls];
        pass_end[calls++]=mono()-s->start;
        REQUIRE(replayed==(unsigned)(phase+1)*2);
        REQUIRE(releases==phase*ROOTS+retired+roots_for(k));
        retired+=roots_for(k);
    }
    REQUIRE(frees==(unsigned long)(phase+1)*private_for(0));
}
static void audit_worker(int) {}
static void after_client() {}
static void verify() {
    FILE *owners=output("owners.csv");
    fprintf(owners,"level,client,pid,owner_at_detection,owner_at_recovery,exit_ns,release_ns\n");
    for(int i=0;i<2;i++)
        fprintf(owners,"%s,%d,%d,%d,%d,%lld,%lld\n",i?"node":"client",i+1,pid[i],owner_detect[i],owner_recover[i],s->c[i].finish,first_release[i]);
    REQUIRE(!fclose(owners));
    retired=0;
    for(int k=0;k<victims;k++) {
        auto entries=(LogObjectEntry*)records[k];
        unsigned long n=0, distinct=0;
        for(int i=0;i<OBJECT_LOG_SIZE;i++) if(entries[i].in_use) {
            distinct++; n+=entries[i].in_use;
            if(entries[i].object_id>HOT) REQUIRE(entries[i].in_use==(unsigned)aliases && (entries[i].object_id>>32)==k+1);
        }
        REQUIRE(n==(unsigned)roots_for(k) && distinct==(unsigned)(HOT+private_for(k)));
        retired+=n;
    }
    REQUIRE(retired==2*ROOTS && store->store_header_->lock_flag==0);
    const int n=NOBJ*(workers-victims);
    for(int i=n;i<n+2*private_for(0);i++) REQUIRE(!store->store_header_->object_entries[i].ref_count);
    FILE *mix=output("replay.csv");
    fprintf(mix,"undo_entries,releases,freed_objects\n%lu,%lu,%lu\n",replayed,releases,frees);
    REQUIRE(!fclose(mix));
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
