#include <stdint.h>
#include <time.h>
#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include "aep_dsm_client.h"
static uint64_t ns(void)
{
    struct timespec t;
    clock_gettime(CLOCK_MONOTONIC_RAW,&t);
    return t.tv_sec*1000000000ULL+t.tv_nsec;
}
int main(void)
{
    aep_dsm_client_t api = aep_dsm_default_client();
    aep_dsm_init(&api);
    enum { N = 40000 };
    void **objs=calloc(N,sizeof(*objs));
    for(int i=0;i<N;i++) {
        objs[i]=aep_dsm_malloc(&api,1,64,0);
        assert(objs[i]);
    }
    uint64_t start=ns();
    for(int i=0;i<N;i++) {
        assert(aep_dsm_send(&api,1,20,objs[i]));
        assert(aep_dsm_recv(&api,20,1)==objs[i]);
    }
    printf("latency = %.4f ns/transfer\n",(double)(ns()-start)/N);
    free(objs);
}
