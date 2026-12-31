#include "tool.h"

// Each SPSC slot is its own redo record. An aligned 8-byte write commits
// both the generation and the root offset. Zero means unused. Only the
// receiver's AEP context owns consumption. On its node's death the global
// service retires the old inbox, including any messages still in flight.
enum { OFFSET_BITS = TOTAL_CHUNK_NUMBER > 4 ? 29 : 28 };
#define INDEX_MASK ((UINT64_C(1) << OFFSET_BITS) - 1)
#define LAST_ERA (UINT64_MAX >> OFFSET_BITS)
_Static_assert((TOTAL_MEM_SIZE - SEGMENTS_AREA_START) / 16 <= INDEX_MASK + 1,
               "offset field too narrow");
_Static_assert(offsetof(aep_lane_t, slots) % 8 == 0, "unaligned slot");
_Static_assert(MAILBOX_SIZE <= (UINT64_C(1) << OFFSET_BITS), "cursor overflow");

static inline uint64_t generation(uint64_t pos)
{
    return pos / MAILBOX_SIZE + 1;
}

static inline CXLObj *decode(uint64_t record)
{
    uint64_t off = (record & INDEX_MASK) << 4;
    if ((off & SEGMENT_MASK) < PAGE_SIZE ||
        off > TOTAL_MEM_SIZE - SEGMENTS_AREA_START - sizeof(CXLObj))
        return NULL;
    return (void *)((char *)cxl_shm_root_start + SEGMENTS_AREA_START + off);
}

static inline void commit_record(aep_lane_t *q, uint64_t pos, uint64_t index)
{
    uint64_t *slot = &q->slots[pos & LANE_MASK];
    uint64_t entry = (generation(pos) << OFFSET_BITS) | index;
    __atomic_store_n(slot, entry, __ATOMIC_RELEASE);
    FLUSH(slot);
    FENCE;
}

bool level1_send_to(int src, int dst, CXLObj *obj)
{
    aep_lane_t *q = mail_lane(src, dst);
    uint64_t pos;
    if (!lane_reserve(q, &pos) || generation(pos) > LAST_ERA) return false;
    uint64_t off = (uintptr_t)obj - (uintptr_t)cxl_shm_root_start - SEGMENTS_AREA_START;
    if ((off & 15) || off > TOTAL_MEM_SIZE - SEGMENTS_AREA_START - sizeof(*obj) ||
        (off & SEGMENT_MASK) < PAGE_SIZE) return false;
    node_ref_register(CLIENT_TOPO[dst], obj);
    commit_record(q, pos, off >> 4);
    lane_publish(q, pos);
    return true;
}

void acknowledge_record(aep_lane_t *q, uint64_t pos)
{
    // A client crash preserves this AEP-local field. The shared head
    // advertises capacity only. It is never our sole witness after node loss.
    aep_lane_t *receipt = dsm_to_local(q);
    atomic_store_explicit(&receipt->head, pos + 1, memory_order_release);
    lane_advance(q, pos);
}

CXLObj *level1_recv_from(int dst, int src)
{
    uint64_t pos;
    aep_lane_t *q = mail_lane(src, dst);
    if (!lane_peek(q, &pos)) return NULL;
    uint64_t record = __atomic_load_n(&q->slots[pos & LANE_MASK], __ATOMIC_ACQUIRE);
    if (record >> OFFSET_BITS != generation(pos)) return NULL;
    CXLObj *obj = decode(record);
    if (!obj || !node_ref_present(CLIENT_TOPO[dst], obj)) return NULL;
    CXLObj_mirror_t *local = dsm_to_local(obj);
    local_share(local);
    local_retain(local);
    acknowledge_record(q, pos);
    return obj;
}

// Both endpoints must be fenced or quiescent during repair. For client
// failure the remote consumer and its coherent capacity hint survive.
// After sender-node failure, run here on the surviving receiver node.
// After receiver-node failure, never deliver an old message to its successor.
bool replay_lane(int src, int dst, enum lane_repair mode, bool *changed)
{
    aep_lane_t *q = mail_lane(src, dst);
    aep_lane_t *receipt = dsm_to_local(q);
    uint64_t end = 0;
    for (unsigned i = 0; i < MAILBOX_SIZE; ++i) {
        uint64_t x = q->slots[i];
        if (!x) continue;
        uint64_t era = x >> OFFSET_BITS;
        if (!era || !decode(x)) return false;
        uint64_t next = (era - 1) * MAILBOX_SIZE + i + 1;
        if (next > end) end = next;
    }
    uint64_t first = end > MAILBOX_SIZE ? end - MAILBOX_SIZE : 0;
    uint64_t head;
    if (mode == LOST_RECEIVER) {
        head = end;
    } else if (mode == LOCAL_RECEIVER) {
        head = atomic_load_explicit(&receipt->head, memory_order_acquire);
    } else {
        head = atomic_load_explicit(&q->head, memory_order_acquire);
    }
    if (head < q->reset) head = q->reset;
    if (head < first || head > end) return false;
    for (uint64_t p = first; p < end; ++p) {
        uint64_t x = q->slots[p & LANE_MASK];
        if (x >> OFFSET_BITS != generation(p)) return false;
        if (p >= head && !node_ref_present(CLIENT_TOPO[dst], decode(x)))
            return false;
    }
    *changed = atomic_load(&q->head) != head || atomic_load(&q->tail) != end;
    // A failed producer can leave a visible store before its writeback.
    // Complete that record before repairing hints or retiring references.
    if (end) {
        FLUSH(&q->slots[(end - 1) & LANE_MASK]);
        FENCE;
    }
    if (mode == LOST_RECEIVER && end) {
        q->reset = end;
        FLUSH(&q->reset);
        FENCE;
    }
    if (mode == LOCAL_RECEIVER)
        atomic_store_explicit(&receipt->head, head, memory_order_release);
    atomic_store_explicit(&q->head, head, memory_order_release);
    atomic_store_explicit(&q->tail, end, memory_order_release);
    return true;
}
