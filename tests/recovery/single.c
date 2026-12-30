#include "common.h"
#include "init.h"
#include "single.h"
#include "aep_dsm_client.h"

extern unsigned long aep_entry(int, ...);
static aep_dsm_client_t api;
static uint64_t **keep, **slots;
static single_stats_t stats;

static void setup(void)
{
    api = aep_dsm_client_at((uintptr_t)aep_entry);
    REQUIRE(init_aep_dsm_simulated());
    audit_map("single", single_pool(), SINGLE_BYTES);
    keep = bench_mem("keep", NOBJ * sizeof(*keep), -1);
    slots = bench_mem("slots", ROOTS * sizeof(*slots), -1);
    for (int i = 0; i < NOBJ; i++) {
        uint64_t *p = keep[i] = aep_dsm_malloc(&api, 4, 64, 0);
        REQUIRE(p && !((uintptr_t)p & 63));
        p[3] = i;
        p[7] = ~p[3];
        if (i < HOT)
            s->hot[i] = (uintptr_t)p;
    }
    for (int i = 0; i < ROOTS; i += 8) {
        uint64_t *p = aep_dsm_malloc(&api, 1, 64, 0);
        REQUIRE(p);
        for (int j = 0; j < 8; j++)
            slots[i + j] = p + j;
    }
}

static void worker_init(int k)
{
    if (k == 3) {
        for (int i = 0; i < HOT; i++)
            for (int dst = 1; dst <= 3; dst++)
                while (!aep_dsm_send(&api, 4, dst, keep[i]))
                    __asm__ volatile("pause");
        return;
    }
    for (int i = 0; i < HOT; i++) {
        void *p;
        while (!(p = aep_dsm_recv(&api, k + 1, 4)))
            __asm__ volatile("pause");
        REQUIRE(p == keep[i]);
        if (!k)
            *slots[i] = (uintptr_t)p - 8;
    }
    if (!k)
        for (int i = HOT; i < ROOTS - BATCH; i++)
            aep_dsm_link(&api, 1, slots[i], *slots[i % HOT]);
}

static void prepared(void)
{
    for (int i = 0; i < HOT; i++) {
        unsigned n = ROOTS - BATCH;
        REQUIRE(single_refs(keep[i]) == 3 + n / HOT + (i < (int)(n % HOT)));
    }
}
static void batch(int k, unsigned cursor)
{
    uint64_t refs[BATCH];
    if (!k) {
        for (int j = 0; j < BATCH; j++) {
            refs[j] = (uintptr_t)aep_dsm_malloc(&api, 1, 64, 0);
            REQUIRE(refs[j]);
        }
        for (int j = 0; j < BATCH; j++)
            aep_dsm_free(&api, 1, (void *)refs[j]);
        return;
    }
    for (int j = 0; j < BATCH; j++) {
        uint64_t h = s->hot[(cursor + j) & (HOT - 1)] - 8;
        refs[j] = 0;
        aep_dsm_link(&api, k + 1, &refs[j], h);
        REQUIRE(refs[j] == h);
    }
    for (int j = 0; j < BATCH; j++)
        aep_dsm_unlink(&api, k + 1, &refs[j], refs[j]);
}
static void trigger(int k)
{
    REQUIRE(!k);
    for (int i = ROOTS - BATCH; i < ROOTS; i++)
        aep_dsm_link(&api, 1, slots[i], *slots[i % HOT]);
}
static void recover(void)
{
    REQUIRE(single_recover(1, &stats) == 1);
    pass_end[calls++] = mono() - s->start;
    retired = stats.held;
}
static void after_client(void)
{
    REQUIRE(retired == (unsigned)ROOTS && stats.rows == (unsigned)HOT && stats.pages &&
            !stats.pending);
}
static void audit_worker(int k)
{
    if (k == 3)
        for (int i = 0; i < NOBJ; i++)
            REQUIRE(keep[i][3] == (unsigned)i && keep[i][7] == ~keep[i][3]);
}
static void verify(void)
{
    for (int i = 0; i < NOBJ; i++)
        REQUIRE(single_refs(keep[i]) == (i < HOT ? 3U : 1U));
    for (int id = 2; id <= 3; id++) {
        REQUIRE(single_recover(id, &stats) == 1 && stats.held == (unsigned)HOT);
    }
    for (int i = 0; i < HOT; i++)
        REQUIRE(single_refs(keep[i]) == 1);
    REQUIRE(single_recover(4, &stats) == 1 && stats.pages && stats.held == (unsigned)HOT);
}
