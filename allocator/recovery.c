#include <stdio.h>
#include <stdbool.h>
#include <stdatomic.h>
#include <string.h>

#include "aeplib.h"
#include "recovery.h"
#include "tool.h"

void aep_recovery_clear_stats(aep_recovery_stats_t *stats)
{
    if (stats)
        memset(stats, 0, sizeof(*stats));
}

void aep_recovery_print_stats(const aep_recovery_stats_t *stats)
{
    if (!stats)
        return;
    printf("AEP recovery: redo_logs=%lu redo_refs=%lu mailbox_cells=%lu mailbox_refs=%lu "
           "segments=%lu abandoned=%lu chunks=%lu chunk_released=%lu invalid=%lu retired=%lu\n",
           (unsigned long)stats->redo_logs_checked,
           (unsigned long)stats->redo_refs_replayed,
           (unsigned long)stats->mailbox_cells_scanned,
           (unsigned long)stats->mailbox_refs_released,
           (unsigned long)stats->segments_scanned,
           (unsigned long)stats->segments_abandoned,
           (unsigned long)stats->chunks_scanned,
           (unsigned long)stats->chunks_released,
           (unsigned long)stats->invalid_lanes,
           (unsigned long)stats->node_refs_retired);
}

static void mark_segment_state(segment_allocation_state_t *sas, uint64_t state)
{
    struct state_free_info info=state_pair_load(&sas->info);
    while (!state_pair_cas(&sas->info, &info,
                           (struct state_free_info){state, info.node_free})) {}
}

static bool repair(int src, int dst, enum lane_repair mode, aep_recovery_stats_t *stats)
{
    bool changed;
    if (stats) stats->redo_logs_checked++;
    if (!replay_lane(src, dst, mode, &changed)) {
        if (stats) stats->invalid_lanes++;
        return false;
    }
    if (changed && stats) stats->redo_refs_replayed++;
    return true;
}

static void drain(int src, int dst, aep_recovery_stats_t *stats)
{
    aep_lane_t *q = mail_lane(src, dst);
    const uint64_t end = atomic_load_explicit(&q->tail, memory_order_acquire);
    uint64_t pos = atomic_load_explicit(&q->head, memory_order_relaxed);
    for (; pos != end; pos++) {
        if (CLIENT_TOPO[src] == CLIENT_TOPO[dst]) {
            local_drop(dst, dsm_to_local((void *)q->slots[pos & LANE_MASK]), 1);
            lane_advance(q, pos);
        } else {
            acknowledge_record(q, pos);
        }
        if (stats) {
            stats->mailbox_cells_scanned++;
            stats->mailbox_refs_released++;
        }
    }
}

static bool recover_node_mailbox_for_client(int id, aep_recovery_stats_t *stats)
{
    for (int peer = 1; peer < NUM_CLIENT; peer++) {
        if (CLIENT_TOPO[peer] == CLIENT_TOPO[id]) continue;
        if (!repair(id, peer, LIVE_PEER, stats) ||
            !repair(peer, id, LOCAL_RECEIVER, stats)) return false;
    }
    for (int src = 1; src < NUM_CLIENT; src++) drain(src, id, stats);
    return true;
}

bool aep_recover_node_mailboxes(int node, aep_recovery_stats_t *stats)
{
    if (NUM_NODE != 2 || node < 0 || node >= NUM_NODE) return false;
    for (int id = 1; id < NUM_CLIENT; ++id) {
        if (CLIENT_TOPO[id] != node) continue;
        for (int peer = 1; peer < NUM_CLIENT; ++peer) {
            if (CLIENT_TOPO[peer] == node) continue;
            if (!repair(id, peer, LOCAL_RECEIVER, stats) ||
                !repair(peer, id, LOST_RECEIVER, stats)) return false;
        }
    }
    // Every old inbound record is now behind a durable reset frontier.
    // A second failure during retirement can leave only extra pins.
    uint64_t n = retire_failed_node(node);
    if (stats) stats->node_refs_retired += n;
    return true;
}

bool aep_recover_node(int failed, aep_recovery_stats_t *stats)
{
    if (!aep_recover_node_mailboxes(failed, stats)) return false;
    // Never walk the lost node's mirror. Shared roots can own subtrees
    // spanning chunks, so a live or in-flight root protects the entire set.
    chunk_list_t *chunks = return_chunk_list();
    unsigned owned = 0;
    bool pinned = false;
    for (int i = 0; i < TOTAL_CHUNK_NUMBER; i++) {
        if (stats) stats->chunks_scanned++;
        if (atomic_load_explicit(&chunks->list[i].node_id, memory_order_acquire)
            != (uint32_t)failed + 1) continue;
        owned |= 1u << i;
        if (node_has_chunk_refs(1 - failed, i)) pinned = true;
    }
    if (pinned) {
        if (stats) stats->chunks_deferred += __builtin_popcount(owned);
        return true;
    }
    for (int i = 0; i < TOTAL_CHUNK_NUMBER; i++) {
        if (!(owned & (1u << i))) continue;
        if (!level1_chunk_free(failed, i)) return false;
        if (stats) stats->chunks_released++;
    }
    return true;
}

bool aep_retire_orphan_root(int failed, void *payload)
{
    if (NUM_NODE != 2 || failed < 0 || failed >= NUM_NODE || !payload) return false;
    uintptr_t off = (uintptr_t)payload - (uintptr_t)cxl_shm_root_start;
    if (off < SEGMENTS_AREA_START + sizeof(obj_block_t) || off >= TOTAL_MEM_SIZE)
        return false;
    off -= sizeof(obj_block_t);
    if (off % 16 || (off & SEGMENT_MASK) < PAGE_SIZE ||
        off > TOTAL_MEM_SIZE - sizeof(CXLObj)) return false;
    int n = (off - SEGMENTS_AREA_START) / CHUNK_SIZE;
    if (atomic_load(&return_chunk_list()->list[n].node_id) != (uint32_t)failed + 1)
        return false;
    CXLObj *header = (void *)((char *)cxl_shm_root_start + off);
    CXLObj_mirror_t *local = dsm_to_local(header);
    if (!node_ref_present(1 - failed, header) ||
        __atomic_load_n(&local->ref, __ATOMIC_ACQUIRE)) return false;
    // Reject even unrelated unread messages from that incarnation. Check
    // the receiver's receipt, not just the shared capacity hint.
    for (int src = 1; src < NUM_CLIENT; src++) {
        if (CLIENT_TOPO[src] != failed) continue;
        for (int dst = 1; dst < NUM_CLIENT; dst++) {
            if (CLIENT_TOPO[dst] == failed) continue;
            aep_lane_t *q = mail_lane(src, dst);
            aep_lane_t *r = dsm_to_local(q);
            uint64_t head = atomic_load(&r->head);
            if (head < q->reset) head = q->reset;
            if (head != atomic_load(&q->tail)) return false;
        }
    }
    node_ref_retire(header);
    return true;
}

static void abandon_client_segments(int client_id, aep_recovery_stats_t *stats)
{
    segment_allocation_state_t *start =
        (segment_allocation_state_t *)(void *)(local_image + SEGMENT_ALLOCATION_VEC_START);

    for (uint64_t i = 0; i < TOTAL_SEGMENT_NUMBER; i++) {
        segment_allocation_state_t *sas = &start[i];
        uint32_t owner = atomic_load_explicit(&sas->client_id, memory_order_acquire);
        if (stats)
            stats->segments_scanned++;
        if (owner != (uint32_t)client_id)
            continue;
        mark_segment_state(sas, ABANDON);
        if (stats)
            stats->segments_abandoned++;
    }
}

// Recovery for one identity is serialized with its restart. A private
// segment can be reused even if another client still occupies its chunk.
// A published root may reference private children in other segments.
static bool collect_abandoned(int id, bool quiescent, aep_recovery_stats_t *stats)
{
    int node = CLIENT_TOPO[id];
    segment_allocation_state_t *map = (void *)(local_image + SEGMENT_ALLOCATION_VEC_START);
    bool published = false;
    for (size_t i = 0; i < TOTAL_SEGMENT_NUMBER; ++i) {
        if (atomic_load(&map[i].client_id) != (uint32_t)id) continue;
        if (state_pair_load(&map[i].info).state != ABANDON) return false;
        if (atomic_load(&map[i].exported)) published = true;
    }
    if (published && !quiescent) return true;
    if (published) {
        // A caller's local quiescence proof cannot override remote pins.
        for (int n = 0; n < TOTAL_CHUNK_NUMBER; n++) {
            if (atomic_load(&return_chunk_list()->list[n].node_id) != (uint32_t)node + 1)
                continue;
            for (int peer = 0; peer < NUM_NODE; peer++)
                if (node_has_chunk_refs(peer, n)) return false;
        }
        for (int peer = 1; peer < NUM_CLIENT; ++peer) {
            aep_lane_t *q = mail_lane(id, peer);
            if (atomic_load(&q->head) != atomic_load(&q->tail)) return false;
        }
    }
    for (int i = 0; i < MAX_CHUNK_PER_NODE; i++) {
        local_chunk_cell_t *cell = &node_all[node].chunk_list[i];
        AEP_LOCK(cell->lock);
        if (stats) stats->chunks_scanned++;
        bool ok = true;
        if (cell->in_use) {
            int n = cell->chunk_number;
            ok = n >= 0 && n < TOTAL_CHUNK_NUMBER &&
                atomic_load(&return_chunk_list()->list[n].node_id) == (uint32_t)node + 1;
            bool empty = ok;
            for (size_t j = 0; ok && j < SEGMENT_PER_CHUNK; j++) {
                segment_allocation_state_t *seg = &map[n * SEGMENT_PER_CHUNK + j];
                if (atomic_load(&seg->client_id) == (uint32_t)id &&
                    state_pair_load(&seg->info).state == ABANDON) {
                    state_pair_store(&seg->info, ((struct state_free_info){NORMAL, 0}));
                    atomic_store(&seg->exported, 0);
                    atomic_store_explicit(&seg->client_id, 0, memory_order_release);
                    if (stats) stats->segments_released++;
                }
                if (atomic_load(&seg->client_id)) empty = false;
            }
            if (empty) {
                ok = level1_chunk_free(node, n);
                if (ok) {
                    cell->in_use = 0;
                    if (stats) stats->chunks_released++;
                }
            }
        }
        AEP_UNLOCK(cell->lock);
        if (!ok) return false;
    }
    return true;
}

bool aep_reclaim_quiescent_client(int id, aep_recovery_stats_t *stats)
{
    return id > 0 && id < NUM_CLIENT && collect_abandoned(id, true, stats);
}

void aep_recover_client(int client_id, aep_recovery_stats_t *stats)
{
    if (client_id <= 0 || client_id >= NUM_CLIENT) {
        printf("AEP recovery: invalid client_id %d\n", client_id);
        return;
    }

    if (!recover_node_mailbox_for_client(client_id, stats)) return;
    abandon_client_segments(client_id, stats);
    init_client_state(&cls_all[client_id], client_id);
    (void)collect_abandoned(client_id, false, stats);
}

// Only enumerable, local, previously published references can be batched.
// Do not merge DSM log entries or infer application roots by scanning RAM.
bool aep_recover_with_roots(int id, uint64_t **slots, size_t n,
                            aep_root_bucket_t *scratch, size_t capacity,
                            aep_recovery_stats_t *stats)
{
    if (id <= 0 || id >= NUM_CLIENT || !slots || !scratch || !capacity ||
        (capacity & (capacity - 1)) || capacity > SIZE_MAX / sizeof(*scratch))
        return false;
    memset(scratch, 0, capacity * sizeof(*scratch));
    size_t groups = 0, total = 0;
    for (size_t i = 0; i < n; i++) {
        if (!slots[i]) return false;
        uint64_t v = *slots[i];
        if (!v) continue;
        uintptr_t off = v - (uintptr_t)local_image;
        if (off < SEGMENTS_AREA_START || off > TOTAL_MEM_SIZE - sizeof(CXLObj_mirror_t)
                || off % 16 || (off & SEGMENT_MASK) < PAGE_SIZE)
            return false;
        CXLObj_mirror_t *object = (void *)v;
        if (__atomic_load_n(&object->sent, __ATOMIC_ACQUIRE) != 1) return false;
        size_t j = ((off >> 4) * UINT64_C(11400714819323198485)) & (capacity - 1);
        while (scratch[j].object && scratch[j].object != object)
            j = (j + 1) & (capacity - 1);
        if (!scratch[j].object) {
            if (++groups > capacity / 2) return false;
            scratch[j].object = object;
        }
        scratch[j].count++;
        total++;
    }
    // Preflight failures leave the original slots and counts unchanged.
    for (size_t j = 0; j < capacity; j++)
        if (scratch[j].object && scratch[j].count >
            __atomic_load_n(&scratch[j].object->ref, __ATOMIC_ACQUIRE))
            return false;
    for (size_t i = 0; i < n; i++) *slots[i] = 0;
    for (size_t j = 0; j < capacity; j++)
        if (scratch[j].object)
            local_drop(id, scratch[j].object, scratch[j].count);
    if (stats) {
        stats->local_roots_released += total;
        stats->local_root_groups += groups;
    }
    aep_recovery_stats_t scratch_stats = {0};
    if (!stats) stats = &scratch_stats;
    uint64_t invalid = stats->invalid_lanes;
    aep_recover_client(id, stats);
    return stats->invalid_lanes == invalid;
}

void aep_recover_all(aep_recovery_stats_t *stats)
{
    for (int client_id = 1; client_id < NUM_CLIENT; client_id++)
        aep_recover_client(client_id, stats);
}
