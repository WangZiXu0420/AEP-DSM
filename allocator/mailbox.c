#include "tool.h"

// Use a previously unused region of the corresponding mapping. A fresh
// pool is zero-filled. Never clear a live DSM inbox during node attach.
aep_lane_t *mail_lane(int src, int dst)
{
    char *pool = CLIENT_TOPO[src] == CLIENT_TOPO[dst]
               ? local_image : (char *)cxl_shm_root_start;
    return (aep_lane_t *)(pool + LANE_START) + dst * NUM_CLIENT + src;
}

bool lane_reserve(aep_lane_t *q, uint64_t *pos)
{
    *pos = atomic_load_explicit(&q->tail, memory_order_relaxed);
    return *pos - atomic_load_explicit(&q->head, memory_order_acquire) < MAILBOX_SIZE;
}

bool lane_peek(aep_lane_t *q, uint64_t *pos)
{
    *pos = atomic_load_explicit(&q->head, memory_order_relaxed);
    return *pos != atomic_load_explicit(&q->tail, memory_order_acquire);
}

// Hints only. Cross-node records have already been persisted by the
// caller. The peer may use a slot only after acquiring the matching hint.
void lane_publish(aep_lane_t *q, uint64_t pos)
{
    atomic_store_explicit(&q->tail, pos + 1, memory_order_release);
}

void lane_advance(aep_lane_t *q, uint64_t pos)
{
    atomic_store_explicit(&q->head, pos + 1, memory_order_release);
}
