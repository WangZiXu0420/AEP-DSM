#include <assert.h>
#include <stdio.h>
#include <unistd.h>
#include "init.h"
#include "single.h"
#include "../aep_dsm_client/aep_dsm_client.h"

extern unsigned long aep_entry(int, ...);

int main(void)
{
    alarm(60);
    aep_dsm_client_t api = aep_dsm_client_at((uintptr_t)aep_entry);
    for (int i = 1; i < NUM_CLIENT; i++)
        assert(!CLIENT_TOPO[i]);
    assert(!aep_dsm_init(&api));
    void *pool = single_pool();
    assert(pool && !aep_dsm_init(&api) && single_pool() == pool);
    assert(!aep_dsm_malloc(&api, 0, 32, 0));
    assert(!aep_dsm_malloc(&api, NUM_CLIENT, 32, 0));
    assert(!aep_dsm_malloc(&api, 1, UINT64_MAX, 0));
    assert(!aep_dsm_malloc(&api, 1, 1, UINT32_MAX));
    assert(aep_dsm_recover(&api, 0) == (unsigned long)-1);
    uint64_t *p = aep_dsm_malloc(&api, 1, 64, 0);
    assert(p && !((uintptr_t)p & 63));
    p[7] = 1234;
    uint64_t ref = 0;
    aep_dsm_link(&api, 1, &ref, (uintptr_t)p - 8);
    assert(ref == (uintptr_t)p - 8 && single_refs(p) == 2);
    aep_dsm_unlink(&api, 1, &ref, ref);
    assert(!ref && single_refs(p) == 1);
    aep_dsm_free(&api, 1, p);
    assert(aep_dsm_malloc(&api, 1, 64, 0) == p);
    for (int j = 0; j < 100; j++) {
        void *q = aep_dsm_malloc(&api, 2, 48, 2);
        assert(q && !((uintptr_t)q & 15));
        assert(aep_dsm_recover(&api, 2) == 1);
        assert(!single_refs(q) && !level2_send_to(2, 3, q));
        assert(!aep_dsm_recover(&api, 2) && p[7] == 1234);
    }
    enum { N = 4096 };
    void *objects[N];
    for (int j = 0; j < N; j++) {
        objects[j] = level2_malloc(1, 64, 0);
        assert(objects[j] && level2_send_to(1, 20, objects[j]));
        assert(level2_recv_from(20, 1) == objects[j]);
    }
    for (int j = 0; j < N; j += 2)
        level2_free(20, false, objects[j]);
    single_stats_t stats;
    assert(single_recover(20, &stats) == 1 && stats.held == N / 2 && stats.rows == N / 2);
    for (int j = 0; j < N; j++)
        assert(single_refs(objects[j]) == 1);
    assert(single_resume(20) == 1);
    assert(aep_dsm_recover(&api, AEP_DSM_RECOVER_ALL_CLIENTS) > 0);
    assert(!aep_dsm_recover(&api, AEP_DSM_RECOVER_ALL_CLIENTS));
    puts("PASS single-node allocation, ownership and recovery");
}
