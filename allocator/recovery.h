#ifndef AEP_DSM_RECOVERY_H
#define AEP_DSM_RECOVERY_H

#include <stdint.h>

#include "cxlmalloc-nodelevel.h"
#include "malloc-clientlevel.h"

#define AEP_DSM_RECOVERY_ALL_CLIENTS (-1)

typedef struct aep_recovery_stats_s {
    uint64_t redo_logs_checked;
    uint64_t redo_refs_replayed;
    uint64_t mailbox_cells_scanned;
    uint64_t mailbox_refs_released;
    uint64_t segments_scanned;
    uint64_t segments_abandoned;
    uint64_t chunks_scanned;
    uint64_t chunks_released;
    uint64_t chunks_deferred;
    uint64_t segments_released;
    uint64_t local_roots_released;
    uint64_t local_root_groups;
    uint64_t invalid_lanes;
    uint64_t node_refs_retired;
} aep_recovery_stats_t;

// Optional service-owned list of root slots, not application-supplied
// addresses. Slots must be distinct, stable and exclusively owned by id.
typedef struct {
    CXLObj_mirror_t *object;
    uint64_t count;
} aep_root_bucket_t;

bool aep_recover_with_roots(int id, uint64_t **slots, size_t n,
                            aep_root_bucket_t *scratch, size_t capacity,
                            aep_recovery_stats_t *stats);

void aep_recovery_clear_stats(aep_recovery_stats_t *stats);
void aep_recovery_print_stats(const aep_recovery_stats_t *stats);
// Two-node configuration only. Invoke on the surviving node using its
// original AEP context, with the failed node fenced and lanes quiesced.
// Does not release chunks, restart a node or determine membership.
bool aep_recover_node_mailboxes(int node, aep_recovery_stats_t *stats);
// Run on the survivor, serialized against membership changes. The failed
// incarnation must remain fenced through any retries. A successful repair
// can defer chunks until the surviving application retires its last roots.
bool aep_recover_node(int failed, aep_recovery_stats_t *stats);

// After repairing the lanes and fencing the failed owner, the surviving
// service may retire a known root whose entire graph is now quiescent.
// Pass the DSM payload, not a local header. Retry aep_recover_node afterwards.
bool aep_retire_orphan_root(int failed, void *payload);

// Service-only second pass. Caller certifies that all local aliases,
// reachable descendants, pending transfers and concurrent returns involving
// this failed client are gone. Never use this as an automatic timeout.
bool aep_reclaim_quiescent_client(int id, aep_recovery_stats_t *stats);
void aep_recover_client(int client_id, aep_recovery_stats_t *stats);
void aep_recover_all(aep_recovery_stats_t *stats);

#endif
