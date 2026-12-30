// Microkernels on scratch cache lines. No allocator operations or failures.
#include <stdint.h>
#include <stdio.h>
#include <stdatomic.h>
#include <x86intrin.h>
#include <time.h>
#include "cxlmalloc-nodelevel.h"
typedef struct { _Alignas(64) _Atomic uint64_t v; } line_t;
static line_t p[8];
static _Alignas(64) redo_log_t ring;
static uint64_t now(void){
    struct timespec t;
    clock_gettime(CLOCK_MONOTONIC_RAW,&t);
    return 1000000000UL*t.tv_sec+t.tv_nsec;
}
#define BODY(label,stmt) do { \
    uint64_t begin=now(); \
    for(uint64_t i=1;i<=n;i++){ stmt; __asm__ volatile("":::"memory"); } \
    _mm_mfence(); \
    printf("%d,%s,%.4f\n",round,label,(now()-begin)/(double)n); \
}while(0)
#define LOG_STORE (*(log_cell_t*)&ring.list[(i&7)*64]=(log_cell_t){1,0,(unsigned)i,4096,8192,i})
#define INC do {uint64_t old = i-1; if(!atomic_compare_exchange_strong(&p[0].v,&old,i)) __builtin_trap();}while(0)
#define DIRTY(k) atomic_store_explicit(&p[k].v,i,memory_order_relaxed)
int main(void){
    const uint64_t n=150000;
    puts("run,operation,ns");
    for(int round=0;round<8;round++) {
        BODY("loop",(void)i);
        BODY("redo_store",LOG_STORE);
        BODY("sfence",FENCE);
        p[0].v=0;
        BODY("hot_cas",INC);
        BODY("store",DIRTY(1));
        BODY("store_clwb",DIRTY(1);FLUSH(&p[1]));
        BODY("store_clwb_sfence",DIRTY(1);FLUSH(&p[1]);FENCE);
        BODY("two_store_clwb_sfence",DIRTY(1);DIRTY(2);FLUSH(&p[1]);FLUSH(&p[2]);FENCE);
        BODY("redo_clwb_sfence",LOG_STORE;FLUSH(&ring.list[(i&7)*64]);FENCE);
        p[0].v=0;
        BODY("redo_clwb_sfence_cas",LOG_STORE;FLUSH(&ring.list[(i&7)*64]);FENCE;INC);
        p[0].v=0;
        BODY("cas_clwb_sfence",INC;FLUSH(&p[0]);FENCE);
    }
}
