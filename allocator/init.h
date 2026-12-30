#ifndef AEP_INIT_H
#define AEP_INIT_H

#include <stdbool.h>
#include <stddef.h>

// Select shared fresh DRAM for a process group, independent of the entry ABI.
bool init_aep_dsm_simulated(void);

void init_aep_dsm(void);

#endif
