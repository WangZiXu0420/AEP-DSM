#include <stdio.h>
#include <stdatomic.h>
#include "cxlmalloc-nodelevel.h"
#include "tool.h"

// Allocate a segment from the shm, return a chunk index
static int cxl_chunk_alloc(int node_id)
{
    chunk_list_t *lt = return_chunk_list();
    struct cxl_chunk_allocation_state* data;
    uint32_t sas_no_use;
    uint64_t count;

    for (count = 0; count < TOTAL_CHUNK_NUMBER; count++) {
        sas_no_use = 0;
        data = &lt->list[count];
        if (atomic_compare_exchange_strong_explicit(&data->node_id, &sas_no_use,
                node_id + 1, memory_order_acq_rel, memory_order_relaxed))
            break;
    }
    if (count == TOTAL_CHUNK_NUMBER) {
        printf("memory alloc fail for no more chunk\n");
        return -1;
    }

    data->ver = NORMAL;
    struct state_free_info info = {0, 0};
    state_pair_store(&data->info, info);

    FLUSH(data);
    FENCE;

    return (int)count;
}

int level1_chunk_alloc(int node_id)
{
    if (node_id < 0 || node_id >= NUM_NODE) return -1;
    return cxl_chunk_alloc(node_id);
}

// Called only under the owning cell lock or after fencing the failed node.
// Do not spin on a stale owner or touch the payload after releasing the slot.
bool level1_chunk_free(int node_id, int idx)
{
    if (node_id < 0 || node_id >= NUM_NODE || idx < 0 || idx >= TOTAL_CHUNK_NUMBER)
        return false;
    struct cxl_chunk_allocation_state *cell = &return_chunk_list()->list[idx];
    uint32_t expected = node_id + 1;
    if (!atomic_compare_exchange_strong_explicit(&cell->node_id, &expected, 0,
            memory_order_acq_rel, memory_order_acquire))
        return false;
    FLUSH(cell);
    FENCE;
    return true;
}
