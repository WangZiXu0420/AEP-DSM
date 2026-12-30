#include <stdio.h>
#include <stdlib.h>
#include <errno.h>
#include <sys/mman.h>
#include <sys/syscall.h>
#include <unistd.h>
#include <string.h>
#include "aeplib.h"

#include "malloc-clientlevel.h"
#include "cxlmalloc-nodelevel.h"
#include "init.h"
#include "dram.h"

//dsm state in cxl memory
struct cxl_shm_root *cxl_shm_root_start;


//node local state in local memory
client_local_state_t cls_all[NUM_CLIENT];
node_allocation_state_t node_all[NUM_NODE];

char *local_image; // 1:1 map to CXL memory
char *local_chunk_start;
ptrdiff_t l2d_offset; //cxl_shm_root_start - local_image

#ifndef __NR_aep_map_cxl
#define __NR_aep_map_cxl 468
#endif

#define AEP_ALLOCATOR_TEMPLATE_ID 1
#define AEP_DAX_RESOURCE_PATH "/sys/bus/dax/devices/dax0.0/resource"

#ifdef CONFIG_AEP
static unsigned long read_cxl_phys_addr(void)
{
    FILE *fp;
    char buf[64];
    unsigned long phys_addr;

    fp = fopen(AEP_DAX_RESOURCE_PATH, "r");
    if (!fp) {
        perror("open dax resource");
        return 0;
    }

    if (!fgets(buf, sizeof(buf), fp)) {
        perror("read dax resource");
        fclose(fp);
        return 0;
    }
    fclose(fp);

    errno = 0;
    phys_addr = strtoul(buf, NULL, 0);
    if (errno != 0) {
        perror("parse dax resource");
        return 0;
    }

    return phys_addr;
}
#endif

void init_client_state(client_local_state_t *cls, int client_id)
{
    memset(cls, 0, sizeof(*cls));
    cls->machine_id = CLIENT_TOPO[client_id];
    cls->pages[0].block_size = 16;
    cls->pages[1].block_size = 16 * ((sizeof(cxl_message_queue_t) - 1) >> 4) + 16;
    for (uint64_t i = 2; i < BIN_SIZE; i++)
        cls->pages[i].block_size = 16 * (i - 1);
}

static void init_allocator_state(void)
{
    memset(node_all, 0, sizeof(node_all));
    for (int i = 0; i < NUM_CLIENT; i++)
        init_client_state(&cls_all[i], i);
}

// Fail closed on a known older pool. A zero signature is admissible
// only for a new, zero-filled pool. Initialization is serialized by the
// deployment service. Never auto-migrate live DSM state.
static bool compatible_pool(void)
{
    const uint64_t magic = UINT64_C(0x4145504c414e4502);
    char *base = (char *)cxl_shm_root_start;
    _Atomic uint64_t *signature = (void *)(base + LOG_START);
    uint64_t id = atomic_load_explicit(signature, memory_order_acquire);
    if (id) return id == magic;
    chunk_list_t *chunks = (void *)(base + CHUNK_ALLOCATION_VEC_START);
    for (int i = 0; i < TOTAL_CHUNK_NUMBER; ++i)
        if (atomic_load(&chunks->list[i].node_id)) return false;
    redo_log_t *old = (void *)signature;
    for (int i = 1; i < NUM_CLIENT; ++i)
        for (size_t j = 0; j < sizeof(old[i].list); ++j)
            if (old[i].list[j]) return false;
    atomic_store_explicit(signature, magic, memory_order_release);
    FLUSH(signature);
    FENCE;
    return true;
}

static void *map_dsm(void)
{
#ifdef CONFIG_AEP
    // The AEP PFN mapper eagerly installs the entire device range, including
    // NodeRefs. It is not anonymous THP memory and may contain live data.
    unsigned long phys = read_cxl_phys_addr();
    if (!phys) return MAP_FAILED;
    return (void *)syscall(__NR_aep_map_cxl, AEP_ALLOCATOR_TEMPLATE_ID,
                           phys, TOTAL_MEM_SIZE, 0UL);
#else
    return aep_new_dram(TOTAL_MEM_SIZE, false);
#endif
}

_Static_assert(TOTAL_MEM_SIZE % AEP_HUGE_BYTES == 0, "pool must contain whole THPs");

static bool init_pool(void *mapping, bool shared)
{
    cxl_shm_root_start = mapping;
    if (cxl_shm_root_start == MAP_FAILED) return false;
    if (!compatible_pool()) {
        fprintf(stderr, "AEP-DSM requires a fresh or compatible v2 pool\n");
        errno = EINVAL;
        goto fail;
    }
    local_image = aep_new_dram(TOTAL_MEM_SIZE, shared);
    if (local_image == MAP_FAILED) goto fail;
    l2d_offset = (ptrdiff_t)((uintptr_t)cxl_shm_root_start - (uintptr_t)local_image);
    init_allocator_state();
    return true;
fail: {
        int saved = errno;
        munmap(cxl_shm_root_start, TOTAL_MEM_SIZE);
        cxl_shm_root_start = MAP_FAILED;
        errno = saved;
        return false;
    }
}

void init_aep_dsm(void)
{
    if (!init_pool(map_dsm(), false)) perror("AEP-DSM initialization");
}

// Only the process-based experiment requests a fresh shared DRAM pool.
// Never fall back from a failed physical mapping to a simulated one.
bool init_aep_dsm_simulated(void)
{
    return init_pool(aep_new_dram(TOTAL_MEM_SIZE, true), true);
}
