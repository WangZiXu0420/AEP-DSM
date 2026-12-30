#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include "topo.h"

#define SINGLE_BYTES (5ULL << 30)
#define SINGLE_MAIL 512
#define SINGLE_ROWS (1U << 17)

typedef struct {
    uint64_t held, pending, rows, pages;
} single_stats_t;

void *single_pool(void);
void *level2_malloc(int id, uint64_t bytes, uint32_t edges);
void level2_free(int id, bool special, void *p);
bool level2_send_to(int id, int dst, void *p);
void *level2_recv_from(int id, int src);
void level2_link_reference(int id, uint64_t *slot, uint64_t target);
void level2_unlink_reference(int id, uint64_t *slot, uint64_t target);
int single_recover(int id, single_stats_t *stats);
int single_resume(int id);
uint32_t single_refs(void *p);
unsigned long single_recover_clients(int id);
