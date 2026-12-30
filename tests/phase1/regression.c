#define _GNU_SOURCE
#include <assert.h>
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <sys/wait.h>
#include <unistd.h>
#include "init.h"
#include "dram.h"
#include "tool.h"
#include "recovery.h"

static CXLObj_mirror_t *mirror(void *p)
{
    return (void *)((obj_block_t *)dsm_to_local(p) - 1);
}

static uint64_t *allocate(int id)
{
    uint64_t *p = level2_malloc(id, 64, 0);
    assert(p);
    return p;
}

static void *wait_for(int id, int src)
{
    void *p;
    while (!(p = level2_recv_from(id, src)))
        __asm__ volatile ("pause");
    return p;
}

// Two independent mirrors and different DSM virtual addresses. Keep the
// backing store shared, but fork before allocating any user object.
static void separate_mappings(void)
{
    int fd = memfd_create("aep-test", 0);
    assert(fd >= 0 && !ftruncate(fd, TOTAL_MEM_SIZE));
    void *shared = aep_new_fd_dram(TOTAL_MEM_SIZE, true, fd);
    assert(shared != MAP_FAILED);
    struct cxl_shm_root *saved = cxl_shm_root_start;
    char *original = local_image;
    pid_t pid = fork();
    assert(pid >= 0);
    if (!pid) {
        void *other = mmap(NULL, TOTAL_MEM_SIZE, PROT_READ|PROT_WRITE, MAP_SHARED, fd, 0);
        assert(other != MAP_FAILED && other != shared);
        assert(!munmap(shared, TOTAL_MEM_SIZE));
        cxl_shm_root_start = other;
        local_image = aep_new_dram(TOTAL_MEM_SIZE, false);
        assert(local_image != MAP_FAILED && local_image != original);
        l2d_offset = (uintptr_t)other - (uintptr_t)local_image;
        for (unsigned i = 0; i < 2048; ++i) {
            uint64_t *p = wait_for(20, 1);
            assert(p[2] == i && mirror(p)->sent);
            p[2] ^= 0xface;
            assert(level2_send_to(20, 1, p));
        }
        _exit(0);
    }
    cxl_shm_root_start = shared;
    l2d_offset = (uintptr_t)shared - (uintptr_t)local_image;
    uint64_t *p = allocate(1);
    for (unsigned i = 0; i < 2048; ++i) {
        p[2] = i;
        assert(level2_send_to(1, 20, p));
        assert(wait_for(1, 20) == p && p[2] == (i ^ 0xface));
    }
    int status;
    assert(waitpid(pid, &status, 0) == pid && WIFEXITED(status) && WEXITSTATUS(status) == 0);
    assert(node_ref_present(1, local_to_dsm(mirror(p))));
    assert(node_ref_present(0, local_to_dsm(mirror(p))));
    level2_free(1, false, p);
    close(fd);
    munmap(shared, TOTAL_MEM_SIZE);
    cxl_shm_root_start = saved;
    l2d_offset = (uintptr_t)saved - (uintptr_t)local_image;
    memset(node_all, 0, sizeof(node_all));
    puts("PASS separate local mirrors, different DSM bases, 2048 round trips");
}

static void allocation(void)
{
    assert(!level2_malloc(0, 64, 0) && !level2_malloc(NUM_CLIENT, 64, 0));
    assert(!level2_malloc(1, UINT64_MAX, 0) && !level2_malloc(1, 1, UINT32_MAX));
    assert(!level2_malloc(1, 1001, 0));
    uint64_t *p = level2_malloc(1, 1000, 0);
    assert(p);
    level2_free(1, false, p);
    void *objects[4096];
    for (int i = 0; i < 4096; i++) {
        uint64_t *q = allocate(1);
        assert(!mirror(q)->sent && !mirror(q)->ref && !q[0]);
        q[2] = i;
        objects[i] = q;
    }
    for (int i = 0; i < 4096; i++) {
        assert(((uint64_t *)objects[i])[2] == (unsigned)i);
        level2_free(1, false, objects[i]);
    }
    puts("PASS allocation limits, reuse and page boundaries");
}

static void queues(int dst)
{
    uint64_t *x = allocate(1), *y = allocate(2);
    assert(!level2_recv_from(dst, 1));
    for (int i = 0; i < MAILBOX_SIZE; i++) assert(level2_send_to(1, dst, x));
    assert(!level2_send_to(1, dst, x));
    assert(!level2_recv_from(dst, 2));
    assert(level2_send_to(2, dst, y));
    assert(level2_recv_from(dst, 2) == y);
    for (int i = 0; i < MAILBOX_SIZE; i++) assert(level2_recv_from(dst, 1) == x);
    assert(!level2_recv_from(dst, 1));
    assert(level2_send_to(1, dst, x));
    assert(level2_recv_from(dst, 0) == x);
    assert(level2_send_to(1, dst, x));
    assert(level2_send_to(2, dst, y));
    assert(level2_send_to(1, dst + 1, y));
    aep_recovery_stats_t stats = {0};
    aep_recover_client(dst, &stats);
    assert(stats.mailbox_refs_released == 2);
    assert(!level2_recv_from(dst, 0) && level2_recv_from(dst + 1, 1) == y);
    aep_recover_client(dst, &stats);
    assert(stats.mailbox_refs_released == 2);
    assert(level2_send_to(1, dst, x) && level2_recv_from(dst, 1) == x);
    if (CLIENT_TOPO[dst] != CLIENT_TOPO[1])
        assert(node_ref_present(CLIENT_TOPO[dst], local_to_dsm(mirror(x))));
    printf("PASS dst %d full/empty, source filtering, wrap, recovery and reuse\n", dst);
}

enum { HOT = 1024, ROOTS = 1000000 };
static uint64_t *hot[HOT], anchors[HOT], roots[ROOTS], *slots[ROOTS];
static aep_root_bucket_t table[2 * HOT];

static void *churn(void *arg)
{
    int id = (intptr_t)arg;
    for (int i = 0; i < 500000; i++) {
        uint64_t tmp = 0;
        uint64_t v = anchors[i % HOT];
        level2_link_reference(id, &tmp, v);
        level2_unlink_reference(id, &tmp, v);
    }
    return NULL;
}

static void aggregation(void)
{
    for (int i = 0; i < HOT; i++) {
        hot[i] = allocate(5);
        uint64_t v = (uintptr_t)mirror(hot[i]);
        level2_link_reference(5, &anchors[i], v);
        assert(!mirror(hot[i])->sent && mirror(hot[i])->ref == 1);
        assert(level2_send_to(5, 6, hot[i]));
        assert(level2_recv_from(6, 5) == hot[i]);
        roots[i] = v;
    }
    for (int i = 0; i < ROOTS; i++) {
        slots[i] = &roots[i];
        if (i >= HOT) level2_link_reference(6, slots[i], anchors[i % HOT]);
    }
    aep_recovery_stats_t stats = {0};
    assert(!aep_recover_with_roots(6, slots, ROOTS, table, HOT, &stats));
    assert(roots[0] && !stats.local_roots_released);
    pthread_t a, b;
    assert(!pthread_create(&a, NULL, churn, (void *)7));
    assert(!pthread_create(&b, NULL, churn, (void *)8));
    assert(aep_recover_with_roots(6, slots, ROOTS, table, 2 * HOT, &stats));
    assert(!pthread_join(a, NULL) && !pthread_join(b, NULL));
    assert(stats.local_roots_released == ROOTS && stats.local_root_groups == HOT);
    for (int i = 0; i < ROOTS; i++) assert(!roots[i]);
    for (int i = 0; i < HOT; i++) assert(mirror(hot[i])->ref == 1);
    puts("PASS 1000000 failed roots, 1024 grouped drops, 0 residual, 2 concurrent readers");
}

static void *producer(void *arg)
{
    int src = (intptr_t)arg;
    uint64_t *p = allocate(src);
    p[2] = src;
    for (int i = 0; i < 30000; ++i)
        while (!level2_send_to(src, 12, p))
            __asm__ volatile ("pause");
    return p;
}

static void concurrent_lanes(void)
{
    pthread_t a, b;
    assert(!pthread_create(&a, NULL, producer, (void *)10));
    assert(!pthread_create(&b, NULL, producer, (void *)11));
    int count[2] = {0};
    for (int i = 0; i < 60000; ++i) {
        uint64_t *p = wait_for(12, 0);
        assert(p[2] == 10 || p[2] == 11);
        ++count[p[2] - 10];
    }
    void *x, *y;
    assert(!pthread_join(a, &x) && !pthread_join(b, &y));
    assert(count[0] == 30000 && count[1] == 30000);
    assert(mirror(x)->ref == 30000 && mirror(y)->ref == 30000);
    puts("PASS 60000 concurrent local sends, no loss or duplicate");
}

static void remote_free(void)
{
    enum { COUNT = PAGE_SIZE / 96 };
    void *items[COUNT];
    for (int i = 0; i < COUNT; ++i) items[i] = allocate(13);
    level2_free(14, false, items[0]);
    assert(allocate(13) == items[0]);
    for (int i = 0; i < COUNT; ++i) level2_free(13, false, items[i]);

    // The original owner can fail while an unread message is live.
    uint64_t *p = allocate(23);
    p[2] = 0x1a2b;
    assert(level2_send_to(23, 15, p));
    aep_recovery_stats_t stats = {0};
    aep_recover_client(23, &stats);
    assert(stats.segments_abandoned == 1 && !stats.chunks_released);
    assert(level2_recv_from(15, 23) == p && p[2] == 0x1a2b);
    puts("PASS owner-side return drain, surviving exported object");
}

static void exhausted(void)
{
    // Simulate an out-of-chunks return in an isolated child.
    pid_t child = fork();
    assert(child >= 0);
    if (child == 0) {
        memset(node_all, 0, sizeof(node_all));
        for (int i = 0; i < TOTAL_CHUNK_NUMBER; i++)
            atomic_store(&return_chunk_list()->list[i].node_id, 2);
        assert(!level2_malloc(16, 64, 0));
        _exit(0);
    }
    int status;
    assert(waitpid(child, &status, 0) == child && WIFEXITED(status) && WEXITSTATUS(status) == 0);
    puts("PASS simulated exhaustion without invalid page access");
}

static void replay(void)
{
    uint64_t *p = allocate(9);
    assert(level2_send_to(9, 22, p));
    aep_lane_t *q = mail_lane(9, 22);
    // Lose the tail hint after committing the self-contained slot.
    assert(q->slots[0] && node_ref_present(1, local_to_dsm(mirror(p))));
    atomic_store(&q->tail, 0);
    aep_recovery_stats_t stats = {0};
    aep_recover_client(9, &stats);
    assert(stats.redo_refs_replayed == 1 && level2_recv_from(22, 9) == p);
    aep_recover_client(9, &stats);
    assert(stats.redo_refs_replayed == 1 && !level2_recv_from(22, 9));
    // Receiver acknowledgment has committed but head has not reached persistence.
    atomic_store(&q->head, 0);
    aep_recover_client(22, &stats);
    assert(stats.redo_refs_replayed == 2 && !level2_recv_from(22, 9));
    assert(node_ref_present(1, local_to_dsm(mirror(p))));
    assert(!stats.mailbox_refs_released && !stats.invalid_lanes);
    puts("PASS send and recv record replay once, no resurrection or double drop");
}

// Exercise both halves of a state/return-list pair under interprocess contention.
static void atomic_pair(void)
{
    state_pair_t *cell=aep_new_dram(AEP_HUGE_BYTES, true);
    assert(cell!=MAP_FAILED);
    state_pair_store(cell, (struct state_free_info){0,UINT64_MAX});
    struct state_free_info old={7,8};
    assert(!state_pair_cas(cell,&old,(struct state_free_info){9,10}));
    assert(old.state==0 && old.node_free==UINT64_MAX);
    pid_t pid=fork();
    assert(pid>=0);
    for (int i=0; i<50000; ++i) {
        old=state_pair_load(cell);
        for (;;) {
            assert(old.state==~old.node_free);
            uint64_t n=old.state+1;
            if (state_pair_cas(cell,&old,(struct state_free_info){n,~n})) break;
        }
    }
    if (!pid) _exit(0);
    int status;
    assert(waitpid(pid,&status,0)==pid && WIFEXITED(status) && !WEXITSTATUS(status));
    old=state_pair_load(cell);
    assert(old.state==100000 && old.node_free==~old.state);
    assert(!munmap(cell,AEP_HUGE_BYTES));
    puts("PASS 100000 interprocess state-pair updates with no torn values");
}

int main(void)
{
    alarm(60);
    atomic_pair();
    init_aep_dsm();
    separate_mappings();
    allocation();
    queues(3);
    queues(20);
    aggregation();
    replay();
    concurrent_lanes();
    remote_free();
    exhausted();
    return 0;
}
