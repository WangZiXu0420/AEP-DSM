#include <assert.h>
#include <stdio.h>
#include <sys/wait.h>
#include <unistd.h>
#include "init.h"
#include "tool.h"
#include "recovery.h"

static void private_segments(void)
{
    uint64_t *first=level2_malloc(1,64,0);
    uint64_t *second=level2_malloc(2,64,0);
    assert(first && second);
    second[3]=123;
    aep_recovery_stats_t stats={0};
    for(int i=0;i<100;i++) {
        aep_recover_client(1,&stats);
        assert(stats.segments_released==(unsigned)i+1 && !stats.chunks_released);
        assert(level2_malloc(1,64,0)==first && second[3]==123);
    }
    aep_recover_client(1,&stats);
    aep_recover_client(2,&stats);
    assert(stats.chunks_released==1);
    assert(!level1_chunk_free(0,0) && !level1_chunk_free(0,-1));
    puts("PASS 100 private segment reuses in a live chunk and stale release");
}

static void local_root(void)
{
    uint64_t *p=level2_malloc(1,64,0);
    assert(p);
    p[3]=321;
    assert(level2_send_to(1,2,p));
    aep_recovery_stats_t stats={0};
    aep_recover_client(1,&stats);
    assert(!stats.segments_released && !aep_reclaim_quiescent_client(1,&stats));
    assert(level2_recv_from(2,1)==p && p[3]==321);
    uint64_t r=(uintptr_t)dsm_to_local((obj_block_t*)p-1);
    level2_unlink_reference(2,&r,r);
    assert(aep_reclaim_quiescent_client(1,&stats));
    assert(stats.segments_released==1 && stats.chunks_released==1);
    assert(aep_reclaim_quiescent_client(1,&stats) && stats.chunks_released==1);
    assert(level2_malloc(2,64,0)==p);
    puts("PASS unread message retained and quiescent local release is idempotent");
}

static void remote_root(void)
{
    uint64_t *p=level2_malloc(1,64,0);
    assert(p);
    p[3]=456;
    assert(level2_send_to(1,20,p));
    int other=level1_chunk_alloc(0);
    assert(other==1 && !level1_chunk_free(1,other));
    aep_recovery_stats_t stats={0};
    assert(aep_recover_node(0,&stats));
    assert(stats.chunks_deferred==2 && !stats.chunks_released);
    assert(!aep_retire_orphan_root(0,p));
    assert(level2_recv_from(20,1)==p && p[3]==456);
    assert(!aep_retire_orphan_root(0,p));
    uint64_t r=(uintptr_t)dsm_to_local((obj_block_t*)p-1);
    level2_unlink_reference(20,&r,r);
    assert(!aep_retire_orphan_root(1,p) && !aep_retire_orphan_root(0,NULL));
    assert(aep_retire_orphan_root(0,p) && !aep_retire_orphan_root(0,p));
    assert(aep_recover_node(0,&stats) && stats.chunks_released==2);
    assert(level1_chunk_alloc(1)==0);
    assert(aep_recover_node(0,&stats) && stats.chunks_released==2);
    assert(atomic_load(&return_chunk_list()->list[0].node_id)==2);
    puts("PASS cross-chunk protection until final receipt and no double return after reuse");
}

static void damaged(void)
{
    void *p=level2_malloc(1,64,0);
    assert(p && level2_send_to(1,20,p));
    mail_lane(1,20)->slots[0]=1;
    aep_recovery_stats_t stats={0};
    assert(!aep_recover_node(0,&stats));
    assert(stats.invalid_lanes && !stats.chunks_released);
    assert(atomic_load(&return_chunk_list()->list[0].node_id)==1);
    puts("PASS damaged transfer record prevents allocator reuse");
}

int main(void)
{
    void (*tests[])(void)={private_segments,local_root,remote_root,damaged};
    for(unsigned i=0;i<sizeof(tests)/sizeof(*tests);i++) {
        fflush(NULL);
        pid_t pid=fork();
        assert(pid>=0);
        if(!pid) {
            alarm(20);
#if defined(CONFIG_AEP) && defined(AEP_DSM_EMBEDDED)
            assert(init_aep_dsm_simulated());
#else
            init_aep_dsm();
#endif
            tests[i]();
            return 0;
        }
        int status;
        assert(waitpid(pid,&status,0)==pid && WIFEXITED(status) && WEXITSTATUS(status)==0);
    }
    return 0;
}
