#ifndef CXLMALLOC_NODELEVEL_H
#define CXLMALLOC_NODELEVEL_H

#include <stdint.h>
#include <stdatomic.h>
#include <stddef.h> 
#include <stdbool.h>  
#include "topo.h"

# define ZU(x)  x##ULL
# define ZI(x)  x##LL

# define INTPTR_SHIFT   (3)
# define PAGE_SHIFT     (13 + INTPTR_SHIFT)  // 64KiB
# define SEGMENT_SHIFT  (10 + PAGE_SHIFT)    // 64MiB

# define INTPTR_SIZE    (1<<INTPTR_SHIFT)
# define PAGE_SIZE      (ZU(1)<<PAGE_SHIFT)
# define SEGMENT_SIZE   (ZU(1)<<SEGMENT_SHIFT)
# define SEGMENT_MASK   (SEGMENT_SIZE - 1)

# define PAGES_PER_SEGMENT    (SEGMENT_SIZE / PAGE_SIZE) // 1024

#define CHUNK_SIZE (SEGMENT_SIZE * 16) //64MB * 16 = 1GB
#define SEGMENT_PER_CHUNK (CHUNK_SIZE / SEGMENT_SIZE) //16
#ifndef TOTAL_CHUNK_NUMBER
#define TOTAL_CHUNK_NUMBER 4
#endif
#define MAX_CHUNK_PER_NODE TOTAL_CHUNK_NUMBER
#define TOTAL_SEGMENT_NUMBER (SEGMENT_PER_CHUNK * TOTAL_CHUNK_NUMBER)

# define LOG_START     (ZU(1)<<21)
# define CHUNK_ALLOCATION_VEC_START     (ZU(1)<<22) //level-1 chunk_allocation_state list
# define CHUNK_ALLOCATION_VEC_SIZE     (ZU(1)<<21)
# define SEGMENT_ALLOCATION_VEC_START   (ZU(1)<<23) //level-2 segment_allocation_state list
# define SEGMENT_ALLOCATION_VEC_SIZE (ZU(1)<<22)
# define ERA_ARRAY_START             (ZU(1)<<25)
# define HASH_TABLE_START            (ZU(1) << (TOTAL_CHUNK_NUMBER > 4 ? 29 : 28))
# define HASH_TABLE_SIZE             (ZU(1)<<20)
#define SEGMENTS_AREA_START          (ZU(1)<<30)

#define TOTAL_MEM_SIZE (TOTAL_CHUNK_NUMBER * CHUNK_SIZE + SEGMENTS_AREA_START)

#define MESSAGE_BUFFER_SIZE 16

#define MAILBOX_SIZE 512
# define REDO_CACHELINE_CNT (8)

#define FENCE  __asm__ __volatile__ ("sfence" ::: "memory")
#define FLUSH(addr) __asm__ __volatile__ ("clwb (%0)" :: "r"(addr) : "memory")

#define LINK_REF (1)
#define UNLINK_REF (2)

#define NORMAL 0
#define ABANDON 1
#define POTENTIAL_LEAKING 2

//all these structures are located in the CXL memory

typedef struct __attribute__ ((aligned(64))) cxl_message_queue_s {
    volatile size_t start;
    volatile size_t end;
    uint16_t sender_id;
    uint16_t receiver_id;
    uint64_t sender_next;
    uint64_t receiver_next;
    uint64_t buffer[MESSAGE_BUFFER_SIZE];
} cxl_message_queue_t;

typedef struct CXLObj_s { //size same as CXLObj_mirror_t
    union { uint64_t next; uint64_t exported; };
    _Atomic(uint64_t) ref_info; // ABI reservation. NodeRefs live in the root maps.
    uint64_t embedded_ref_cnt;
} CXLObj;

typedef struct mailbox_cell{
    CXLObj *addr;
    _Atomic(int) ref;
    int dst_client;
} mailbox_cell_t;

typedef struct mailbox{
    mailbox_cell_t cell_list[MAILBOX_SIZE];
    _Atomic(int) start; 
    _Atomic(int) end;
} mailbox_t;

/*
struct chunk_cell{
    void *addr; //chunk address
    int chunk_number;
    int in_used;
};

struct node_local_state{
    struct chunk_cell list[MAX_CHUNK_PER_NODE];
    int free_num;
    mailbox_t node_mailbox;

};
*/

struct node_local_state{
    mailbox_t node_mailbox;

};

// Historical layout, retained for identifying incompatible pools and baseline probes.
typedef struct redo_log{
    char list[64*REDO_CACHELINE_CNT];
} redo_log_t;

typedef struct log_cell {
    uint16_t func_id;
    uint16_t saved_ref_cnt;
    uint32_t cur_era;
    uint64_t ref;       // lane offset in DSM
    uint64_t refed;     // object header offset in DSM
    uint64_t position; // lane cursor before commit
} log_cell_t;

struct state_free_info
{
    uint64_t state;
    uint64_t node_free; //client or node
};

// A static AEP image has no ELF resolver for libatomic's 16-byte IFUNCs.
// These writable, 16-byte-aligned pairs can be shared across processes.
// Use the x86-64 CX16 instruction directly, without process-local locks.
// The locked operation provides at least acquire/release ordering.
typedef _Atomic(struct state_free_info) state_pair_t;
_Static_assert(sizeof(state_pair_t)==16 && _Alignof(state_pair_t)>=16,
               "state pair must be CX16 aligned");

static inline bool state_pair_cas(state_pair_t *cell, struct state_free_info *expected,
                                  struct state_free_info next)
{
    uint64_t lo=expected->state, hi=expected->node_free;
    bool ok;
    __asm__ volatile("lock cmpxchg16b %1"
                     : "=@ccz"(ok), "+m"(*cell), "+a"(lo), "+d"(hi)
                     : "b"(next.state), "c"(next.node_free) : "memory");
    if (!ok) *expected=(struct state_free_info){lo,hi};
    return ok;
}

static inline struct state_free_info state_pair_load(state_pair_t *cell)
{
    struct state_free_info value={0,0};
    state_pair_cas(cell, &value, value);
    return value;
}

static inline void state_pair_store(state_pair_t *cell, struct state_free_info next)
{
    struct state_free_info old={0,0};
    while (!state_pair_cas(cell, &old, next)) {}
}

//cxl_segment_allocation_state_t
struct cxl_chunk_allocation_state {
    _Atomic(uint32_t) node_id; //owner
    uint32_t ver;
    state_pair_t info;
};


struct cxl_shm_root{
    unsigned long size; //cxl shared memory total size 
    struct node_local_state node_list[NUM_NODE];
    //next are chunk and their local state (split)...
};

typedef struct chunk_list_s{
    struct cxl_chunk_allocation_state list[TOTAL_CHUNK_NUMBER];
}chunk_list_t;

extern struct cxl_shm_root *cxl_shm_root_start;

int level1_chunk_alloc(int node_id);
bool level1_chunk_free(int node_id, int idx);


bool level1_send_to(int client_id, int dst_id, CXLObj *root_obj);
CXLObj *level1_recv_from(int client_id, int recv_from);

// One producer and one consumer per ordered client pair. The two cursors
// occupy separate cache lines. Shared storage contains no local pointers.
typedef struct {
    _Alignas(64) _Atomic uint64_t head;
    uint64_t reset; // durable discard frontier after destination-node loss
    _Alignas(64) _Atomic uint64_t tail;
    _Alignas(64) uint64_t slots[MAILBOX_SIZE];
} aep_lane_t;

#define LANE_START (ZU(1) << 26)
#define LANE_MASK (MAILBOX_SIZE - 1)
_Static_assert((MAILBOX_SIZE & LANE_MASK) == 0, "power of two");
_Static_assert(ERA_ARRAY_START + NUM_CLIENT * NUM_CLIENT * sizeof(uint32_t)
               <= LANE_START, "lane/era overlap");
_Static_assert(LANE_START + sizeof(aep_lane_t) * NUM_CLIENT * NUM_CLIENT
               <= HASH_TABLE_START, "lane/hash overlap");

void node_ref_register(int node, CXLObj *obj);
bool node_ref_present(int node, CXLObj *obj);
void node_ref_retire(CXLObj *obj);
uint64_t retire_failed_node(int node);
bool node_has_chunk_refs(int node, int chunk);
enum lane_repair { LIVE_PEER, LOCAL_RECEIVER, LOST_RECEIVER };
bool replay_lane(int src, int dst, enum lane_repair mode, bool *changed);
void acknowledge_record(aep_lane_t *q, uint64_t pos);
aep_lane_t *mail_lane(int src, int dst);
bool lane_reserve(aep_lane_t *q, uint64_t *pos);
bool lane_peek(aep_lane_t *q, uint64_t *pos);
void lane_advance(aep_lane_t *q, uint64_t pos);
void lane_publish(aep_lane_t *q, uint64_t pos);


#endif