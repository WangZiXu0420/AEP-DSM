#include "tool.h"

// Before first publication there is exactly one owner. This flag never
// returns to zero until the allocator reinitializes the block.
void local_share(CXLObj_mirror_t *object)
{
    if (!__atomic_load_n(&object->sent, __ATOMIC_ACQUIRE)) {
        segment_allocation_state_t *seg = get_sas(object);
        if (!atomic_load_explicit(&seg->exported, memory_order_relaxed))
            atomic_store_explicit(&seg->exported, 1, memory_order_release);
        __atomic_store_n(&object->sent, 1, __ATOMIC_RELEASE);
    }
}

void local_retain(CXLObj_mirror_t *object)
{
    if (__atomic_load_n(&object->sent, __ATOMIC_ACQUIRE))
        __atomic_fetch_add(&object->ref, 1, __ATOMIC_RELAXED);
    else
        ++object->ref;
}

void local_drop(int id, CXLObj_mirror_t *object, uint64_t count)
{
    uint64_t old;
    if (__atomic_load_n(&object->sent, __ATOMIC_ACQUIRE)) {
        old = __atomic_fetch_sub(&object->ref, count, __ATOMIC_ACQ_REL);
    } else {
        old = object->ref;
        object->ref -= count;
    }
    if (old == count) {
        CXLObj *dsm = local_to_dsm(object);
        if (!__atomic_load_n(&dsm->exported, __ATOMIC_ACQUIRE))
            _level2_free(id, false, (obj_block_t *)object);
    }
}

// Preserve the encoded pointer in the caller's slot. The public tree
// benchmark uses DSM headers, while service-owned roots use local headers.
static CXLObj_mirror_t *mirror(uint64_t header)
{
    if (header - (uintptr_t)cxl_shm_root_start < TOTAL_MEM_SIZE)
        return dsm_to_local((void *)header);
    return (void *)header;
}

void level2_link_reference(int id, uint64_t *slot, uint64_t header)
{
    (void)id;
    local_retain(mirror(header));
    *slot = header;
}

void level2_unlink_reference(int id, uint64_t *slot, uint64_t header)
{
    *slot = 0;
    local_drop(id, mirror(header), 1);
}
