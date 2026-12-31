#include "common.h"
#include "init.h"
#include "aep_dsm_client.h"
#include "tool.h"
#include "recovery.h"

static aep_dsm_client_t api;
static uint64_t **slots, **keep[4], *anchor[4];
static char *lost_image,*surviving;
static aep_recovery_stats_t stats;
static aep_root_bucket_t *groups;
static int id(int k) { return k==3?20:k+1; }
static CXLObj *header(void *p) { return (void*)((obj_block_t*)p-1); }
static CXLObj_mirror_t *mirror_of(void *p) { return dsm_to_local(header(p)); }
static void setup(void) {
#ifdef AEP_DSM_DIRECT_LINK
    api=aep_dsm_default_client();
#else
    extern unsigned long aep_entry(int,...);
    api=aep_dsm_client_at((uintptr_t)aep_entry);
#endif
    REQUIRE(init_aep_dsm_simulated());
    REQUIRE(local_image!=MAP_FAILED && cxl_shm_root_start!=MAP_FAILED);
    REQUIRE(CLIENT_TOPO[20]==1 && !CLIENT_TOPO[1] && !CLIENT_TOPO[2] && !CLIENT_TOPO[3]);
    char *pool=(char*)cxl_shm_root_start;
    audit_map("DSM",pool,TOTAL_MEM_SIZE);
    audit_map("mirror-B",local_image,TOTAL_MEM_SIZE);
    surviving=local_image;
    lost_image=bench_mem("mirror-A",TOTAL_MEM_SIZE,-1);
    groups=bench_mem("groups",(8*HOT)*sizeof(*groups),-1);
    local_image=lost_image;
    l2d_offset=(uintptr_t)pool-(uintptr_t)local_image;
    slots=bench_mem("slots",2*ROOTS*sizeof(*slots),-1);
    REQUIRE(slots);
    for(int k=0;k<victims;k++) {
        int first=k?ROOTS+(k-1)*(ROOTS/2):0;
        for(int i=0;i<roots_for(k);i+=8) {
            uint64_t *p=aep_dsm_malloc(&api,id(k),64,0);
            REQUIRE(p);
            for(int j=0;j<8;j++) slots[first+i+j]=p+j;
        }
        for(int i=0;i<private_for(k);i++) {
            uint64_t *q=aep_dsm_malloc(&api,id(k),64,0);
            REQUIRE(q);
            q[3]=((uint64_t)k<<32)+i; q[7]=~q[3];
            CXLObj_mirror_t *obj=mirror_of(q);
            for(int j=0;j<aliases;j++) aep_dsm_link(&api,id(k),slots[first+shared_for(k)+i*aliases+j],(uintptr_t)obj);
            REQUIRE(!obj->sent && obj->ref==(unsigned)aliases);
        }
    }
    local_image=surviving;
    l2d_offset=(uintptr_t)pool-(uintptr_t)local_image;
    for(int k=victims;k<workers;k++) {
        keep[k]=bench_mem("keep",NOBJ*sizeof(*keep[k]),-1);
        anchor[k]=bench_mem("anchor",NOBJ*sizeof(*anchor[k]),-1);
        REQUIRE(keep[k] && anchor[k]);
        for(int i=0;i<NOBJ;i++) {
            uint64_t *q=keep[k][i]=aep_dsm_malloc(&api,id(k),64,0);
            REQUIRE(q);
            q[3]=((uint64_t)k<<32)+i; q[7]=~q[3];
            aep_dsm_link(&api,id(k),&anchor[k][i],(uintptr_t)mirror_of(q));
            if(i<hot_per_owner()) s->hot[key_at(k,i)]=(uintptr_t)q;
        }
    }
}
static void worker_init(int k) {
    {
        if(k<victims) {
            REQUIRE(!munmap(local_image,TOTAL_MEM_SIZE));
            local_image=lost_image;
            l2d_offset=(uintptr_t)cxl_shm_root_start-(uintptr_t)local_image;
        } else REQUIRE(!munmap(lost_image,TOTAL_MEM_SIZE));
    }
    if(k>=victims) {
        for(int i=0;i<hot_per_owner();i++)
            for(int v=1;v<victims;v++)
                while(!aep_dsm_send(&api,id(k),id(v),keep[k][i])) __asm__ volatile("pause");
        return;
    }
    slots+=k?ROOTS+(k-1)*(ROOTS/2):0;
    for(int i=0;i<HOT;i++) {
        void *q;
        int src=k?3:1;
        while(!(q=aep_dsm_recv(&api,id(k),id(src)))) __asm__ volatile("pause");
        REQUIRE((uintptr_t)q==s->hot[i]);
        if(k==1) while(!aep_dsm_send(&api,2,1,q)) __asm__ volatile("pause");
        uint64_t ref=(uintptr_t)mirror_of(q);
        *slots[(i+HOT-hot_key(k,0))%HOT]=ref;
    }
    for(int i=HOT;i<shared_for(k)-BATCH;i++) {
        uint64_t *dst=slots[i];
        aep_dsm_link(&api,id(k),dst,*slots[i%HOT]);
    }
}
static void prepared(void) {
    for(int i=0;i<HOT;i++) {
        void *p=(void*)s->hot[i];
        REQUIRE(mirror_of(p)->sent);
        {
            REQUIRE(node_ref_present(0,header(p)) && mirror_of(p)->ref==1);
            CXLObj_mirror_t *a=(void*)(lost_image+((char*)header(p)-(char*)cxl_shm_root_start));
            unsigned count=0;
            for(int k=0;k<victims;k++) {
                int n=shared_for(k);
                count+=n/HOT+((i+HOT-hot_key(k,0))%HOT<n%HOT);
            }
            REQUIRE(a->ref==count);
        }
    }
    local_image=lost_image;
    l2d_offset=(uintptr_t)cxl_shm_root_start-(uintptr_t)local_image;
}
static void after_client(void) {
    REQUIRE(retired==(unsigned)shared_for(0) && stats.local_root_groups==(unsigned)HOT && stats.segments_released>0);
    segment_allocation_state_t *m=(void*)(lost_image+SEGMENT_ALLOCATION_VEC_START);
    for(size_t i=0;i<TOTAL_SEGMENT_NUMBER;i++) REQUIRE(atomic_load(&m[i].client_id)!=1);
    for(int i=0;i<shared_for(0);i++) REQUIRE(!*slots[i]);
    REQUIRE(!munmap(lost_image,TOTAL_MEM_SIZE));
    local_image=surviving;
    l2d_offset=(uintptr_t)cxl_shm_root_start-(uintptr_t)local_image;
    memset(&node_all[0],0,sizeof(node_all[0]));
    for(int k=1;k<=3;k++) memset(&cls_all[k],0,sizeof(cls_all[k]));
    REQUIRE(!munmap(slots,aligned_bytes(2*ROOTS*sizeof(*slots)))); slots=NULL;
    memset(&stats,0,sizeof(stats));
}
static void batch(int k,unsigned cursor) {
    uint64_t v[HALF];
    void *tmp[HALF];
    for(int j=0;j<HALF;j++) {
        tmp[j]=aep_dsm_malloc(&api,id(k),64,0);
        REQUIRE(tmp[j]);
    }
    for(int j=0;j<HALF;j++) aep_dsm_link(&api,id(k),&v[j],anchor[k][(cursor+j)&(HOT-1)]);
    for(int j=0;j<HALF;j++) aep_dsm_free(&api,id(k),tmp[j]);
    for(int j=0;j<HALF;j++) aep_dsm_unlink(&api,id(k),&v[j],v[j]);
}
static void trigger(int k) {
    for(int i=shared_for(k)-BATCH;i<shared_for(k);i++)
        aep_dsm_link(&api,id(k),slots[i],*slots[i%HOT]);
}
static void confirm_owner(int k) { (void)k; }
static void held_exit(int k) { (void)k; }
static void recover(void) {
    if(phase) REQUIRE(aep_recover_node(0,&stats));
    else REQUIRE(aep_recover_with_roots(1,slots,shared_for(0),groups,(8*HOT),&stats));
    pass_end[calls++]=mono()-s->start;
    segments_returned=stats.segments_released;
    chunks_returned=stats.chunks_released;
    retired=phase?stats.node_refs_retired:stats.local_roots_released;
}
static void audit_worker(int k) {
    for(int i=0;i<NOBJ;i++) {
        uint64_t *p=keep[k][i];
        REQUIRE(p[3]==((uint64_t)k<<32)+i && p[7]==~p[3]);
        REQUIRE(mirror_of(p)->ref==1 && mirror_of(p)->sent==(i<hot_per_owner()));
    }
}
static void verify(void) {
    REQUIRE(!stats.invalid_lanes);
    {
        REQUIRE(retired==(unsigned)HOT && stats.chunks_released==1 && !stats.chunks_deferred);
        int n=level1_chunk_alloc(1);
        REQUIRE(n==0 && level1_chunk_free(1,n));
        for(int i=0;i<HOT;i++) REQUIRE(!node_ref_present(0,header((void*)s->hot[i])));
        for(int i=2;i<=3;i++) {
            aep_lane_t *q=mail_lane(20,i);
            REQUIRE(q->head==(unsigned)HOT && q->tail==(unsigned)HOT && q->reset==(unsigned)HOT);
        }
    }
}
