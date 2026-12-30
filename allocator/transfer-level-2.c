#include <stdio.h>
#include <stdbool.h>
#include <stdatomic.h>
#include <string.h>
#include "cxlmalloc-nodelevel.h"
#include "malloc-clientlevel.h"
#include "tool.h"

static inline bool valid_id(int id)
{
    return id > 0 && id < NUM_CLIENT;
}

bool level2_send_to(int src, int dst, void *obj)
{
    if (!valid_id(src) || !valid_id(dst) || !obj) return false;
    CXLObj *header = (void *)((obj_block_t *)obj - 1);
    CXLObj_mirror_t *local = dsm_to_local(header);
    if (CLIENT_TOPO[src] != CLIENT_TOPO[dst]) {
        // ref_info is managed by L1. Never copy the mirror over it.
        local_share(local);
        return level1_send_to(src, dst, header);
    }
    uint64_t pos;
    aep_lane_t *q = mail_lane(src, dst);
    if (!lane_reserve(q, &pos)) return false;
    local_share(local);
    local_retain(local);
    q->slots[pos & LANE_MASK] = (uintptr_t)header;
    lane_publish(q, pos);
    return true;
}

static void *receive(int dst, int src)
{
    CXLObj *header;
    if (CLIENT_TOPO[src] != CLIENT_TOPO[dst]) {
        header = level1_recv_from(dst, src);
        if (!header) return NULL;
    } else {
        aep_lane_t *q = mail_lane(src, dst);
        uint64_t pos;
        if (!lane_peek(q, &pos)) return NULL;
        header = (CXLObj *)q->slots[pos & LANE_MASK];
        lane_advance(q, pos);
    }
    return (obj_block_t *)header + 1;
}

void *level2_recv_from(int dst, int src)
{
    if (!valid_id(dst)) return NULL;
    if (src != 0) return valid_id(src) ? receive(dst, src) : NULL;
    // PageRank uses source zero for any sender.
    unsigned *cursor = &cls_all[dst].recv_cursor;
    for (int i = 1; i < NUM_CLIENT; i++) {
        *cursor = *cursor % (NUM_CLIENT - 1) + 1;
        void *obj = receive(dst, *cursor);
        if (obj) return obj;
    }
    return NULL;
}

cxl_message_queue_t* level2_create_msg_queue(uint16_t client_id, uint16_t dst_id)
{
    cxl_message_queue_t* q = msg_queue_alloc(client_id, client_id, dst_id);
    client_local_state_t *cls = &cls_all[client_id];
    if (!q) return NULL;
    q->sender_next = cls->sender_queue;
    cls->sender_queue = (uint64_t)q;
    if (CLIENT_TOPO[client_id] != CLIENT_TOPO[dst_id])
        q = local_to_dsm(q); 
    return q;
}

