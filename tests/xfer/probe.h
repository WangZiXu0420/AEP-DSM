#pragma once
#include <stdint.h>
#include <x86intrin.h>
enum site { LOG, CAS, WB, SF, OBSERVE, PUBLISH, SITE_COUNT };
extern uint64_t hits[2][SITE_COUNT], ticks[2][SITE_COUNT], retries;
extern int direction;
static inline uint64_t stamp(void) {
    unsigned aux;
    __asm__ volatile("" ::: "memory");
    uint64_t t = __rdtscp(&aux);
    _mm_lfence();
    __asm__ volatile("" ::: "memory");
    return t;
}
#define MEASURE(k, stmt) do { \
    uint64_t begin_ = stamp(); stmt; uint64_t end_ = stamp(); \
    hits[direction][k]++; ticks[direction][k] += end_ - begin_; \
} while (0)
#define RECORD(stmt) MEASURE(LOG, stmt)
#define ATTEMPT(expr) ({ int ok_; MEASURE(CAS, ok_ = (expr)); retries += !ok_; ok_; })
#define WRITEBACK(addr) MEASURE(WB, FLUSH(addr))
#define ORDER() MEASURE(SF, FENCE)
#define WITNESS(stmt) MEASURE(OBSERVE, stmt)
#define CURSOR(stmt) MEASURE(PUBLISH, stmt)
