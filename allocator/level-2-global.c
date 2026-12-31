#include <stdio.h>
#include <stdbool.h>
#include <stdlib.h>
#include <stdatomic.h>
#include <string.h>
#include "aeplib.h"
#include "tool.h"
#include "cxlmalloc-nodelevel.h"
#include "malloc-clientlevel.h"

segment_allocation_state_t *search_chunk_bitmap(int client_id, local_chunk_cell_t *chunk){
    segment_allocation_state_t* start = 
        (segment_allocation_state_t*)((char*)local_image + SEGMENT_ALLOCATION_VEC_START + chunk->chunk_number * SEGMENT_PER_CHUNK * sizeof(segment_allocation_state_t));
    int count = 0;
    uint32_t sas_no_use = 0;
    segment_allocation_state_t* data;
    do {
        if (count == SEGMENT_PER_CHUNK){
#ifdef AEP_DSM_DEBUG
            printf("chunk: %p full\n", (void *)chunk);
#endif
            return NULL;
        }
        sas_no_use = 0;
        data = &start[count];
        count++;
    } while(!atomic_compare_exchange_strong_explicit(
        &data->client_id, 
        &sas_no_use, 
        client_id, 
        memory_order_acq_rel,
        memory_order_relaxed));

    return data;
}

// Caller holds the local chunk lock.
static bool get_chunk_from_level1(int node_id, node_allocation_state_t *nas, int pos){
    int chunk = level1_chunk_alloc(node_id);
    if (chunk < 0) return false;
    nas->chunk_list[pos].chunk_number = chunk;
    nas->chunk_list[pos].in_use = 1;
    return true;
}

// Serialize only segment reservation against recovery of the same chunk.
// No per-allocation or process-wide lock.
static segment_allocation_state_t *reserve_segment(int id)
{
    int node = CLIENT_TOPO[id];
    node_allocation_state_t *nas = &node_all[node];
    for (int i = 0; i < MAX_CHUNK_PER_NODE; i++) {
        local_chunk_cell_t *cell = &nas->chunk_list[i];
        AEP_LOCK(cell->lock);
        bool valid = cell->in_use || get_chunk_from_level1(node, nas, i);
        segment_allocation_state_t *sas = valid ? search_chunk_bitmap(id, cell) : NULL;
        if (sas) {
            sas->exported = 0;
            state_pair_store(&sas->info, (struct state_free_info){NORMAL, 0});
        }
        AEP_UNLOCK(cell->lock);
        if (sas) return sas;
    }
    return NULL;
}

segment_t* cxl_segment_alloc(int client_id, client_local_state_t *cls){
    segment_allocation_state_t * sas = reserve_segment(client_id);
    if (!sas){
        printf("node cannot get segment!\n");
        return NULL;

    }

    segment_t *result = sas_get_segment(sas);
    uint64_t idx = ((uintptr_t)result - (uintptr_t)local_image - SEGMENTS_AREA_START)
                   >> SEGMENT_SHIFT;
    cls->segments[idx / 64] |= UINT64_C(1) << (idx % 64);
    result->client_id = client_id;
    result->used = 0;
    result->next_page = 1; // Page zero contains the segment descriptor.
    cls->current = result;
    return result;
}



void cxl_segment_free(client_local_state_t *cls, segment_t* segment, int client_id)
{
    if (cls->current == segment) cls->current = NULL;
    for (size_t i = 1; i < segment->next_page; i++)
    {
        cxl_page_queue_remove(&cls->free_page, &segment->meta_page[i]);
    }


    uint64_t idx = ((uintptr_t)segment - (uintptr_t)local_image - SEGMENTS_AREA_START)
                   >> SEGMENT_SHIFT;
    cls->segments[idx / 64] &= ~(UINT64_C(1) << (idx % 64));
    segment_allocation_state_t *data = segment_get_sas(segment);
    uint32_t sas_no_use = 0;
    uint32_t otid = client_id;
    do {
        otid = client_id;
    } while(!atomic_compare_exchange_weak_explicit(
        &data->client_id, 
        &otid, 
        sas_no_use, 
        memory_order_release, 
        memory_order_relaxed));
}