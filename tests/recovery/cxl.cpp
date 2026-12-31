#include "common.h"
#include <atomic>
#include <new>
#include "cxlmalloc.h"
#include "cxlmalloc-internal.h"
#include "recovery.h"

extern unsigned long rec_fail,unlinks,retained,cas_tries,remote_free;
static constexpr size_t bytes=9ULL<<30;
static void *pool;
static monitor *mon;
static cxl_shm *shm;
static CXLRef *keep;
static uint64_t off(int k) {
    return THREAD_LOCAL_VEC_START+(s->c[k].tls-1)*sizeof(cxl_thread_local_state_t);
}
static uint64_t registration(int k) {
    return ((cxl_thread_local_state_t*)((char*)pool+off(k)))->packed_machine_process_id.load();
}
static unsigned refs(uint64_t addr) {
    return get_ref_cnt_from_info(((CXLObj*)((char*)pool+addr))->ref_info.load());
}
static void setup() {
    pool=bench_mem("CXL",bytes,-1);
    mon=new monitor(bytes,pool);
}
static void take(int k,int i) {
    const int span=4*aliases;
    if(i%4>=quarters && i%span<4) {
        new(keep+i) CXLRef(shm->cxl_malloc(64,0));
        REQUIRE(keep[i].data && keep[i].tbr);
        auto q=(uint64_t*)keep[i].get_addr();
        q[3]=((uint64_t)k<<32)+i; q[7]=~q[3];
        return;
    }
    uint64_t addr=i%4>=quarters?keep[i/span*span+i%4].get_tbr()->pptr:s->hot[hot_key(k,(i/4)*quarters+i%4)];
    new(keep+i) CXLRef(shm->get_ref(addr));
    REQUIRE(keep[i].tbr && keep[i].get_tbr()->pptr==addr && keep[i].data);
}
static void worker_init(int k) {
    shm=new cxl_shm(bytes,pool);
    shm->thread_init();
    s->c[k].tls=shm->get_thread_id();
    s->c[k].reg=registration(k);
    REQUIRE(s->c[k].tls && s->c[k].reg && (uint16_t)s->c[k].reg==(uint16_t)getpid());
    keep=(CXLRef*)bench_mem("keep",(k<victims?roots_for(k):NOBJ)*sizeof(CXLRef),-1);
    REQUIRE(keep);
    if(k<victims) {
        while(__atomic_load_n(&s->loaded,__ATOMIC_ACQUIRE)!=workers-victims) usleep(100);
        for(int i=0;i<roots_for(k)-BATCH;i++) take(k,i);
    } else {
        for(int i=0;i<NOBJ;i++) {
            new(keep+i) CXLRef(shm->cxl_malloc(64,0));
            REQUIRE(keep[i].data && keep[i].tbr);
            auto q=(uint64_t*)keep[i].get_addr();
            q[3]=((uint64_t)k<<32)+i; q[7]=~q[3];
            if(i<hot_per_owner()) s->hot[key_at(k,i)]=keep[i].get_tbr()->pptr;
        }
        __atomic_add_fetch(&s->loaded,1,__ATOMIC_ACQ_REL);
    }
}
static void prepared() {
    unsigned long total=0;
    for(int i=0;i<HOT;i++) {
        REQUIRE(s->hot[i] && refs(s->hot[i])>1);
        total+=refs(s->hot[i])-1;
    }
    REQUIRE(total==2*shared_for(0));
}
static void batch(int k,unsigned cursor) {
    (void)k;
    alignas(CXLRef) unsigned char buf[sizeof(CXLRef)*BATCH];
    CXLRef *v=(CXLRef*)buf;
    for(int j=0;j<HALF;j++) {
        new(v+j) CXLRef(shm->cxl_malloc(64,0));
        REQUIRE(v[j].tbr && v[j].data);
    }
    for(int j=0;j<HALF;j++) {
        new(v+HALF+j) CXLRef(shm->get_ref(keep[(cursor+j)&(HOT-1)].get_tbr()->pptr));
        REQUIRE(v[HALF+j].tbr && v[HALF+j].data);
    }
    for(int j=0;j<BATCH;j++) (v+j)->~CXLRef_s();
}
static void trigger(int k) {
    for(int i=roots_for(k)-BATCH;i<roots_for(k);i++) take(k,i);
    for(int i=0;i<roots_for(k);i+=4*aliases)
        for(int j=quarters;j<=3;j++) REQUIRE(refs(keep[i+j].get_tbr()->pptr)==(unsigned)aliases);
}
static void confirm_owner(int k) { (void)k; }
static void held_exit(int k) { (void)k; }
static void recover() {
    for(int k=phase;k<(phase?3:1);k++) {
        REQUIRE(registration(k)==s->c[k].reg);
        mon->redo_ref_cnt(off(k));
        mon->recovery_garbage_collection(off(k),s->c[k].reg);
        pass_end[calls++]=mono()-s->start;
        REQUIRE(!registration(k));
    }
    static unsigned long previous;
    retries=rec_fail-previous;
    previous=rec_fail;
    retired=unlinks-(phase?ROOTS:0);
    REQUIRE(retired==ROOTS && unlinks-retained==(unsigned long)(phase+1)*private_for(0));
}
static void audit_worker(int k) {
    REQUIRE(registration(k)==s->c[k].reg);
    for(int i=0;i<NOBJ;i++) {
        auto q=(uint64_t*)keep[i].get_addr();
        auto root=keep[i].get_tbr();
        REQUIRE(q[3]==((uint64_t)k<<32)+i && q[7]==~q[3]);
        REQUIRE(root->in_use && keep[i].data==root->pptr+sizeof(CXLObj) && refs(root->pptr)==1);
    }
}
static void verify() {
    REQUIRE(retained==2*(ROOTS-private_for(0)) && unlinks==2*ROOTS && cas_tries==unlinks+rec_fail && !remote_free);
}
static void after_client() {}
