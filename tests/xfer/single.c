#include <assert.h>
#include <pthread.h>
#include <stdio.h>
#include <unistd.h>
#include "init.h"
#include "single.h"

enum { ROUNDS = 20000 };
static void *producer(void *arg)
{
    int id = (int)(intptr_t)arg;
    for (int i = 0; i < ROUNDS; i++) {
        uint64_t *p = level2_malloc(id, 64, 0);
        assert(p);
        p[0] = id;
        p[7] = i;
        while (!level2_send_to(id, 39, p))
            __asm__ volatile("pause");
        level2_free(id, false, p);
    }
    return NULL;
}

int main(void)
{
    alarm(60);
    assert(init_aep_dsm_simulated());
    uint64_t *p = level2_malloc(1, 64, 0);
    assert(p);
    p[7] = 99;
    for (int i = 0; i < SINGLE_MAIL; i++)
        assert(level2_send_to(1, 2, p));
    assert(!level2_send_to(1, 2, p) && !level2_recv_from(2, 3));
    assert(level2_recv_from(2, 0) == p);
    single_stats_t st;
    assert(single_recover(2, &st) == 1 && st.held == 1 && st.pending == SINGLE_MAIL - 1);
    assert(!level2_send_to(1, 2, p) && single_refs(p) == 1);
    assert(!single_recover(2, &st) && !st.pending && !st.held);
    assert(single_resume(2) == 1 && !level2_recv_from(2, 0));
    assert(level2_send_to(1, 2, p));
    assert(single_recover(1, &st) == 1 && !st.pages);
    assert(level2_recv_from(2, 1) == p && p[7] == 99 && single_refs(p) == 1);
    assert(single_resume(1) == 1);
    uint64_t *fresh = level2_malloc(1, 64, 0);
    assert(fresh && fresh != p);
    fresh[7] = 42;
    level2_free(2, false, p);
    assert(level2_malloc(3, 64, 0) == p && fresh[7] == 42);
    assert(single_recover(3, &st) == 1 && st.pages == 1);
    pthread_t a, b;
    assert(!pthread_create(&a, NULL, producer, (void *)(intptr_t)1));
    assert(!pthread_create(&b, NULL, producer, (void *)(intptr_t)20));
    unsigned n[NUM_CLIENT] = {0};
    for (int i = 0; i < 2 * ROUNDS; i++) {
        while (!(p = level2_recv_from(39, 0)))
            __asm__ volatile("pause");
        assert((p[0] == 1 || p[0] == 20) && p[7] == n[p[0]]++);
        level2_free(39, false, p);
    }
    assert(!pthread_join(a, NULL) && !pthread_join(b, NULL));
    assert(n[1] == ROUNDS && n[20] == ROUNDS);
    assert(single_recover(1, &st) == 1 && st.pages && !st.held);
    assert(single_recover(20, &st) == 1 && st.pages && !st.held);
    puts("PASS single-node inbox, sender exit and concurrent returns");
}
