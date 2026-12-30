#include "tool.h"

// One durable NodeRef per (node, root). 01 is a conservative pin, 11
// makes its completed writeback visible to other publishers. A helper
// observing 01 must complete that writeback before publishing anything.
// 00 -> 01 -> 11 is monotone until a quiescent release.
#define ROOT_BASE (UINT64_C(1) << 27)
#define ROOT_BYTES ((TOTAL_MEM_SIZE - SEGMENTS_AREA_START) / 16 / 4)
_Static_assert(ROOT_BASE + NUM_NODE * ROOT_BYTES <= HASH_TABLE_START, "node root maps");
_Static_assert(LANE_START + sizeof(aep_lane_t)*NUM_CLIENT*NUM_CLIENT <= ROOT_BASE,
               "mailbox/root overlap");
_Static_assert(ATOMIC_LONG_LOCK_FREE == 2 && sizeof(long) == 8, "64-bit atomics required");

static _Atomic uint64_t *map(int node)
{
    return (void *)((char *)cxl_shm_root_start + ROOT_BASE + node * ROOT_BYTES);
}

static size_t index_of(CXLObj *obj)
{
    return ((uintptr_t)obj - (uintptr_t)cxl_shm_root_start - SEGMENTS_AREA_START) >> 4;
}

bool node_ref_present(int node, CXLObj *obj)
{
    size_t i = index_of(obj);
    uint64_t mask = UINT64_C(1) << (2 * (i % 32));
    return (atomic_load_explicit(&map(node)[i / 32], memory_order_acquire) & mask) != 0;
}

void node_ref_register(int node, CXLObj *obj)
{
    size_t i = index_of(obj);
    uint64_t pin = UINT64_C(1) << (2 * (i % 32));
    _Atomic uint64_t *word = &map(node)[i / 32];
    uint64_t old = atomic_load_explicit(word, memory_order_acquire);
    if (old & (pin << 1)) return;
    while (!(old & pin)) {
        if (atomic_compare_exchange_weak_explicit(word, &old, old | pin,
                memory_order_acq_rel, memory_order_acquire)) break;
    }
    __atomic_store_n(&obj->exported, 1, __ATOMIC_RELEASE);
    FLUSH(&obj->exported);
    FLUSH(word);
    FENCE;
    // This hint need not persist. Losing it causes one helping flush.
    atomic_fetch_or_explicit(word, pin << 1, memory_order_release);
}

// Owner-only, after all peers, deliveries and pending sends have quiesced.
// Persist removal before the address can identify another allocation.
void node_ref_retire(CXLObj *obj)
{
    size_t i = index_of(obj);
    uint64_t mask = UINT64_C(3) << (2 * (i % 32));
    for (int node = 0; node < NUM_NODE; node++) {
        _Atomic uint64_t *word = &map(node)[i / 32];
        if (atomic_fetch_and_explicit(word, ~mask, memory_order_acq_rel) & mask)
            FLUSH(word);
    }
    FENCE;
}

// Only the fenced node's incoming messages can refer to these pins.
// Drain those records durably before entering this step. Restartable.
uint64_t retire_failed_node(int node)
{
    _Atomic uint64_t *words = map(node);
    uint64_t removed = 0;
    for (size_t j = 0; j < ROOT_BYTES / sizeof(*words); ++j) {
        uint64_t value = atomic_load_explicit(&words[j], memory_order_relaxed);
        if (!value) continue;
        removed += __builtin_popcountll(value & UINT64_C(0x5555555555555555));
        atomic_store_explicit(&words[j], 0, memory_order_release);
        FLUSH(&words[j]);
    }
    FENCE;
    return removed;
}

// A missing or invalid range is never evidence of quiescence. Include
// incomplete registrations and any unexpected confirmation-only bits.
bool node_has_chunk_refs(int node, int chunk)
{
    if (node < 0 || node >= NUM_NODE || chunk < 0 || chunk >= TOTAL_CHUNK_NUMBER)
        return true;
    const size_t words = CHUNK_SIZE / 16 / 32;
    _Atomic uint64_t *start = map(node) + chunk * words;
    for (size_t i = 0; i < words; i++)
        if (atomic_load_explicit(&start[i], memory_order_acquire)) return true;
    return false;
}
