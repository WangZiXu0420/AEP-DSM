#pragma once
#include "../../allocator/dram.h"
#include <sys/resource.h>

static size_t aligned_bytes(size_t bytes) {
    REQUIRE(bytes && bytes <= SIZE_MAX-(AEP_HUGE_BYTES-1));
    return (bytes+AEP_HUGE_BYTES-1)&~(AEP_HUGE_BYTES-1);
}

// Audit the process creating the backing store, before clients inherit it.
// Each pool is a separate shared mapping. Reject partial THP coverage.
static void audit_map(const char *label, void *ptr, size_t bytes) {
    REQUIRE(ptr!=MAP_FAILED && !((uintptr_t)ptr % AEP_HUGE_BYTES));
    FILE *f=fopen("/proc/self/smaps","r");
    REQUIRE(f);
    char line[512];
    unsigned long start=(uintptr_t)ptr, end=start+bytes;
    unsigned long a,b,n,rss=0,huge=0;
    int inside=0;
    while(fgets(line,sizeof line,f)) {
        if(sscanf(line,"%lx-%lx",&a,&b)==2) inside=(a>=start && b<=end);
        else if(inside && sscanf(line,"Rss: %lu",&n)==1) rss+=n;
        else if(inside && sscanf(line,"ShmemPmdMapped: %lu",&n)==1) huge+=n;
    }
    REQUIRE(!fclose(f));
    dprintf(2,"MAP,%s,%lu,%lu,%lu\n",label,(unsigned long)(bytes/1024),rss,huge);
    REQUIRE(rss==bytes/1024 && huge==rss);
}
static inline void *bench_mem(const char *label,size_t bytes,int fd) {
    size_t n=aligned_bytes(bytes);
    void *p=aep_new_fd_dram(n,true,fd);
    audit_map(label,p,n);
    return p;
}
