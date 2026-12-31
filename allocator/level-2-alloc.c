#include <stdio.h>
#include <stdbool.h>
#include <stdlib.h>
#include <stdatomic.h>
#include <string.h>
#include "cxlmalloc-nodelevel.h"
#include "malloc-clientlevel.h"
#include "tool.h"


// Only the owner manipulates bin lists. Full pages remain detached until
// a local free or an owner-side drain makes a block available again.
static inline void relist(client_local_state_t *cls, page_t *page)
{
    if (page->detached) {
        page->detached = false;
        cxl_page_queue_push(&cls->pages[page->bin], page);
    }
}

static void collect_returns(client_local_state_t *cls)
{
    segment_allocation_state_t *map = (void *)(local_image + SEGMENT_ALLOCATION_VEC_START);
    for (size_t word = 0; word < (TOTAL_SEGMENT_NUMBER + 63) / 64; ++word) {
        for (uint64_t mask = cls->segments[word]; mask; mask &= mask - 1) {
            segment_allocation_state_t *sas = &map[64 * word + __builtin_ctzll(mask)];
            struct state_free_info info = state_pair_load(&sas->info);
            while (info.node_free) {
                struct state_free_info empty = {info.state, 0};
                if (!state_pair_cas(&sas->info, &info, empty))
                    continue;
                obj_block_t *b = (void *)info.node_free;
                while (b) {
                    obj_block_t *next = b->next;
                    page_t *p = cxl_ptr_page(b);
                    b->next = p->free;
                    p->free = b;
                    --p->used;
                    relist(cls, p);
                    b = next;
                }
                break;
            }
        }
    }
}

static page_t *cxl_segment_page_alloc(int id, client_local_state_t *cls)
{
    page_t *page = cls->free_page.first;
    segment_t *segment;
    if (page) {
        cxl_page_queue_remove(&cls->free_page, page);
        segment = cxl_ptr_segment(page);
    } else {
        segment = cls->current;
        if (!segment || segment->next_page == PAGES_PER_SEGMENT)
            segment = cxl_segment_alloc(id, cls);
        if (!segment) return NULL;
        page = &segment->meta_page[segment->next_page++];
    }
    segment->used++;
    return page;
}

// Initialize a fresh page
void cxl_page_init(bool special, page_t* page, uint64_t block_size)
{
    page->block_size = block_size;
    page->used = 0;
    page->next = 0;
    page->prev = 0;
    page->is_msg_queue_page = false;


    // Initialize blocks on demand. Never chase stale links after page reuse.
    page->free = NULL;
    page->fresh = 0;
    page->detached = false;
    (void)special;
}

static inline bool available(const page_t *page)
{
    return page->free || page->fresh + page->block_size <= PAGE_SIZE;
}

static inline obj_block_t *take_block(page_t *page)
{
    obj_block_t *block;
    if (page->free) {
        block = page->free;
        page->free = block->next;
    } else {
        block = (obj_block_t *)((char *)cxl_page_start(cxl_ptr_segment(page), page)
                                + page->fresh);
        page->fresh += page->block_size;
    }
    page->used++;
    return block;
}

// Get a fresh page to use
static page_t* cxl_page_fresh(int client_id, client_local_state_t *cls, page_queue_t* pq)
{
    bool special = false;
    if(pq == &cls->pages[0] || pq == &cls->pages[1]) special = true;


    page_t* page = cxl_segment_page_alloc(client_id, cls);

    if (!page) return NULL;
    cxl_page_init(special, page, pq->block_size);
    page->bin = pq - cls->pages;
    if(pq == &cls->pages[1])
        page->is_msg_queue_page = true;

    cxl_page_queue_push(pq, page);
    return page;
}

static inline obj_block_t *cxl_page_malloc(int id, client_local_state_t *cls, page_queue_t *pq)
{
    page_t *page = pq->first;
    if (!page) {
        collect_returns(cls);
        page = pq->first;
        if (!page) page = cxl_page_fresh(id, cls, pq);
        if (!page) return NULL;
    }
    obj_block_t *b = take_block(page);
    if (!available(page)) {
        cxl_page_queue_remove(pq, page);
        page->detached = true;
    }
    return b;
}

static page_queue_t* cxl_page_queue(client_local_state_t *cls, bool special, uint64_t size)
{
    if(special){
        if(size == 16){
            return &cls->pages[0];
        }
        else if(size == sizeof(cxl_message_queue_t)){
            return &cls->pages[1];
        }
    }
    return &cls->pages[((size-1)>>4)+2];
}


static obj_block_t *cxl_ref_alloc(int client_id, client_local_state_t *cls,
                                  uint64_t data_size, uint64_t embedded_ref_cnt)
{
    const uint64_t limit = (BIN_SIZE - 2) * 16 - sizeof(CXLObj);
    if (data_size > limit || embedded_ref_cnt > (limit - data_size) / sizeof(uint64_t))
        return NULL;
    uint64_t size = data_size + sizeof(CXLObj) + embedded_ref_cnt * sizeof(uint64_t);
    obj_block_t *b = cxl_page_malloc(client_id, cls, cxl_page_queue(cls, false, size));
    if (!b) return NULL;

    CXLObj_mirror_t *local = (void *)b;
    local->next = 0;
    local->ref = 0;
    local->embedded_ref_cnt = embedded_ref_cnt;
    CXLObj *shared = local_to_dsm(b);
    shared->exported = 0;
    atomic_store_explicit(&shared->ref_info, 0, memory_order_relaxed);
    shared->embedded_ref_cnt = embedded_ref_cnt;
    return b;
}

//alloc interface for client
obj_block_t *_level2_malloc(int client_id, uint64_t data_size, uint32_t embedded_ref_cnt)
{
    if (client_id <= 0 || client_id >= NUM_CLIENT) return NULL;
    client_local_state_t *cls = &cls_all[client_id];
    return cxl_ref_alloc(client_id, cls, data_size, embedded_ref_cnt);
}

//return a address in cxl
void *level2_malloc(int client_id, uint64_t data_size, uint32_t embedded_ref_cnt){
    obj_block_t *obj = _level2_malloc(client_id, data_size, embedded_ref_cnt); //obj is in local mem
    return obj ? local_to_dsm(obj + 1) : NULL;
}

cxl_message_queue_t* block_to_msg_queue(obj_block_t* b, uint16_t sender_id, uint16_t receiver_id)
{
    (void)receiver_id;

    cxl_message_queue_t* q = (cxl_message_queue_t*) b;
    q->sender_id = sender_id;
    q->receiver_id = 0;
    q->start = 0;
    q->end = 0;
    q->sender_next = 0;
    q->receiver_next = 0;
    memset(q->buffer, 0, sizeof(q->buffer));
    return q;
}

//return local ram address
cxl_message_queue_t* msg_queue_alloc(int client_id, uint16_t sender_id, uint16_t receiver_id)
{
    client_local_state_t *cls = &cls_all[client_id];
    page_queue_t* pq = cxl_page_queue(cls, true, sizeof(cxl_message_queue_t));
    obj_block_t* block = cxl_page_malloc(client_id, cls, pq);
    if(block == NULL)
    {
        return NULL;
    }
    cxl_message_queue_t* q = block_to_msg_queue(block, sender_id, receiver_id);
    return q;
}

// Free a page with no more free blocks
void cxl_page_free(client_local_state_t *cls, page_t* page, page_queue_t* pq, int client_id)
{
    if (!page->detached) cxl_page_queue_remove(pq, page);
    segment_t* segment = cxl_ptr_segment((void*) page);
    memset(page, 0, sizeof(page_t));
    cxl_page_queue_push(&cls->free_page, page);
    segment->used --;
    if(segment->used == 0)
    {
        cxl_segment_free(cls, segment, client_id);
    }
    return;
}

#ifdef AEP_RECOVERY_BENCH
unsigned long private_frees;
#endif

void _level2_free(int client_id, bool special, obj_block_t* b)
{
    client_local_state_t *cls = &cls_all[client_id];

    segment_t *segment = cxl_ptr_segment(b);
    page_t *page = cxl_segment_page_of(segment, b);
    // Only an owning node has allocator metadata for this segment.
    if (segment->client_id != client_id &&
        (segment->client_id <= 0 || segment->client_id >= NUM_CLIENT ||
         CLIENT_TOPO[segment->client_id] != CLIENT_TOPO[client_id])) return;
    // A restarted client can have the same ID but entirely new bin lists.
    // An abandoned segment is reclaimed as a unit by the service.
    if (segment->client_id == client_id) {
        size_t index = ((uintptr_t)segment - (uintptr_t)local_image - SEGMENTS_AREA_START)
                       >> SEGMENT_SHIFT;
        if (index >= TOTAL_SEGMENT_NUMBER || !(cls->segments[index / 64] & (UINT64_C(1) << (index % 64))))
            return;
    }
    // Live fields are initialized by take_block callers on reuse.
    if (special)
    {
        if(page->block_size == 16)
            memset(b, 0, sizeof(RootRef));
        else 
            memset(b, 0, sizeof(cxl_message_queue_t));
    }

    if(segment->client_id == client_id)
    {
#ifdef AEP_RECOVERY_BENCH
        if (!special) ++private_frees;
#endif
        if (--page->used == 0) {
            cxl_page_free(cls, page, &cls->pages[page->bin], client_id);
            return;
        }
        relist(cls, page);
        b->next = page->free;
        page->free = b;
    }else{// located in the same node but different client
        segment_allocation_state_t* sas = get_sas(page);

        struct state_free_info info = state_pair_load(&sas->info);
        struct state_free_info new_info;
        obj_block_t *b_offset = b;
        do {
            b->next = (obj_block_t*)info.node_free;
            new_info.state = info.state;
            new_info.node_free = (uint64_t)b_offset;
        } while (!state_pair_cas(&sas->info, &info, new_info));
    }

    // in the end, readers may release object group in cross-node senarios
    //
}

//free a block in cxl mem
void level2_free(int client_id, bool special, void *obj){
    if (!obj || client_id <= 0 || client_id >= NUM_CLIENT) return;
    obj_block_t *b = (obj_block_t *)dsm_to_local(obj);
    b = b - 1;
    CXLObj *header = (CXLObj *)local_to_dsm(b);
    if (!special && __atomic_load_n(&header->exported, __ATOMIC_ACQUIRE)) {
        int owner = cxl_ptr_segment(b)->client_id;
        if (owner <= 0 || owner >= NUM_CLIENT ||
            CLIENT_TOPO[owner] != CLIENT_TOPO[client_id]) return;
        node_ref_retire(header);
    }
    _level2_free(client_id, special, b);
}
