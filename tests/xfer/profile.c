#include <stdio.h>
#include <stdlib.h>
#include <time.h>
#include <string.h>
#include <assert.h>
#include "tool.h"
#include "init.h"
#include "probe.h"
uint64_t hits[2][SITE_COUNT], ticks[2][SITE_COUNT], retries;
int direction;
static const char *const names[] = {"redo", "CAS", "CLWB", "SFENCE", "witness", "cursor"};
static uint64_t ns(void) {
    struct timespec t;
    clock_gettime(CLOCK_MONOTONIC_RAW, &t);
    return t.tv_sec * 1000000000ULL + t.tv_nsec;
}
static void cycle(int a, int b, void *obj) {
    direction = 0;
    assert(level2_send_to(a,b,obj));
    direction = 1;
    assert(level2_recv_from(b,a)==obj);
}
int main(void) {
    init_aep_dsm();
    void *p = level2_malloc(1,64,0);
    assert(p);
    uint64_t n0=ns(), c0=stamp();
    while (ns()-n0 < 50000000) {}
    double rate=(double)(stamp()-c0)/(ns()-n0);
    uint64_t empty=0;
    for(int i=0;i<200000;i++){
        uint64_t before=stamp(),after=stamp();
        empty+=after-before;
    }
    double bias=empty/200000.;
    for(int i=0;i<4096;i++) {cycle(1,20,p);cycle(20,1,p);}
    const int n=40000;
    void **obj=calloc(n,sizeof(*obj));
    for(int i=0;i<n;i++){
        obj[i]=getenv("COLD_ROOTS") ? level2_malloc(i % 2 ? 20 : 1,64,0) : p;
        assert(obj[i]);
    }
    memset(ticks,0,sizeof ticks);
    memset(hits,0,sizeof hits);
    retries=0;
    uint64_t start=ns();
    for(int i=0;i<n/2;i++){cycle(1,20,obj[2*i]);cycle(20,1,obj[2*i+1]);}
    double elapsed=(double)(ns()-start)/n;
    printf("META,%.4f,%.4f,%.2f,%lu\n",rate,bias/rate,elapsed,retries);
    for(int d=0;d<2;d++) for(int k=0;k<SITE_COUNT;k++) {
        double t=(ticks[d][k]-bias*hits[d][k])/rate/n;
        printf("DATA,%s,%s,%.6f,%.4f,%.4f\n",d?"recv":"send",names[k],
               (double)hits[d][k]/n,(double)ticks[d][k]/rate/n,t);
    }
}
