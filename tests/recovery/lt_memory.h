#pragma once
#include "../../allocator/dram.h"
extern int survivor_fd;
void *lt_store_memory(size_t bytes,int fd);
