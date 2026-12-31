#pragma once
#ifndef _GNU_SOURCE
#define _GNU_SOURCE
#endif
#include <errno.h>
#include <sched.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <sys/prctl.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>
#include <signal.h>
#define REQUIRE(x) do { if (!(x)) { fprintf(stderr,"%s:%d: %s\n",__FILE__,__LINE__,#x); _exit(90); } } while (0)
enum { MAX_HOT=65536, BATCH=256, MAX_BATCH=1800000 };
static int HOT=1024, NOBJ=2000000;
#ifdef AEP_SINGLE_NODE
static int ROOTS=1000000;
#else
static int ROOTS=8000000, quarters=1;
enum { HALF=BATCH/2, aliases=2 };
extern unsigned long private_frees;
#endif
#ifndef FIG13_MODE
#define FIG13_MODE "peer"
#endif
typedef long long ns;
static const ns MS=1000000, SEC=1000000000;
#ifdef AEP_SINGLE_NODE
enum { victims=1, workers=4, phases=1 };
#else
enum { victims=3, workers=4, phases=2 };
#endif
static int cpu0=44;
static int phase;
static const int offset_cpu[]={0,1,2,4};
typedef struct {
    ns first, finish, detected;
    unsigned count, cpu, tls;
    uint64_t reg, recycled;
    uint32_t t[MAX_BATCH];
} __attribute__((aligned(128))) trace;
typedef struct {
    ns start;
    int ready, loaded, peer_ready, allocated;
    uint64_t hot[MAX_HOT];
    trace c[4];
} shared_state;
static shared_state *s;
static pid_t pid[4];
static ns locked[3], unlocked[3], pass_end[3];
static unsigned long retired, retries;
static unsigned long segments_returned, chunks_returned;
static int calls;
static void setup(void);
static void prepared(void);
static void worker_init(int k);
static void batch(int k, unsigned cursor);
static void trigger(int k);
static void recover(void);
static void after_client(void);
static void verify(void);
static void audit_worker(int k);

ns mono(void) {
    struct timespec ts;
    REQUIRE(clock_gettime(CLOCK_MONOTONIC,&ts)==0);
    return ts.tv_sec*SEC+ts.tv_nsec;
}
static void wait_until(ns end) {
    if (end-mono()>300000) {
        struct timespec t={(end-150000)/SEC,(end-150000)%SEC};
        while(clock_nanosleep(CLOCK_MONOTONIC,TIMER_ABSTIME,&t,NULL)==EINTR) {}
    }
    while(mono()<end) __asm__ volatile("pause");
}
static void pin_cpu(int n) {
    REQUIRE(n>=0 && n<CPU_SETSIZE);
    cpu_set_t cp;
    CPU_ZERO(&cp); CPU_SET(n,&cp);
    REQUIRE(!sched_setaffinity(0,sizeof(cp),&cp) && sched_getcpu()==n);
}
#include "bench_memory.h"
static inline int roots_for(int k) { return k?ROOTS/2:ROOTS; }
#ifndef AEP_SINGLE_NODE
static inline int shared_for(int k) { return roots_for(k)/4*quarters; }
static inline int private_for(int k) { return (roots_for(k)-shared_for(k))/aliases; }
static inline int hot_key(int k,int i) { return (i+(k==2?shared_for(1):0))%HOT; }
static void held_exit(int k);
static void confirm_owner(int k);
#endif
static inline int hot_per_owner(void) { return HOT/(workers-victims); }
static inline int key_at(int k,int i) { return i*(workers-victims)+k-victims; }
static void child_main(int k,pid_t parent) {
    REQUIRE(prctl(PR_SET_PDEATHSIG,SIGKILL)==0 && getppid()==parent);
    pin_cpu(cpu0+offset_cpu[k]);
    trace *c=&s->c[k];
    memset(c->t,0,sizeof c->t);
    worker_init(k);
#ifndef AEP_SINGLE_NODE
    unsigned long before_frees=private_frees;
    if(k<victims) trigger(k);
#endif
    __atomic_add_fetch(&s->ready,1,__ATOMIC_RELEASE);
    ns t0;
    while(!(t0=__atomic_load_n(&s->start,__ATOMIC_ACQUIRE))) usleep(50);
    wait_until(t0);
    ns last=c->first=mono()-t0;
    unsigned pos=0;
#ifdef AEP_SINGLE_NODE
    ns deadline=k?2*SEC:SEC;
    const int step=BATCH;
    ns until=k?deadline:deadline-5*MS;
#else
    ns deadline=k==3?4*SEC:(!k?SEC:2*SEC);
    const int step=HALF;
    ns until=k==3?deadline:0;
#endif
    REQUIRE(last<deadline-5*MS);
    while(last<until) {
        batch(k,pos);
        pos=(pos+step)%HOT;
        last=mono()-t0;
        REQUIRE(c->count<MAX_BATCH && last<=UINT32_MAX);
        c->t[c->count++]=(uint32_t)last;
    }
    if(k<victims) {
#ifdef AEP_SINGLE_NODE
        trigger(k);
#endif
        wait_until(t0+deadline);
    }
    c->cpu=sched_getcpu();
    REQUIRE(c->cpu==(unsigned)(cpu0+offset_cpu[k]));
#ifndef AEP_SINGLE_NODE
    if(k<2) held_exit(k);
#endif
    c->finish=mono()-t0;
    if(k<victims) _exit(77);
#ifndef AEP_SINGLE_NODE
    c->recycled=private_frees-before_frees;
    REQUIRE(c->recycled==(uint64_t)c->count*HALF);
#endif
    audit_worker(k);
    _exit(0);
}
static FILE *output(const char *name) {
    FILE *f=fopen(name,"wbx");
    REQUIRE(f);
    return f;
}
static void launch(int k) {
    pid_t parent=getpid();
    pid[k]=fork();
    REQUIRE(pid[k]>=0);
    if(!pid[k]) child_main(k,parent);
}
static void ready(int n) {
    while(__atomic_load_n(&s->ready,__ATOMIC_ACQUIRE)<n) {
        REQUIRE(waitpid(-1,NULL,WNOHANG)==0);
        usleep(100);
    }
}
static void log_client(FILE *f,int k) {
    trace *c=&s->c[k];
    fprintf(f,"%d,%d,%u,%d,%lld,%lld,%lld,%u,%d\n",k+1,pid[k],c->cpu,k<victims,
            c->first,c->finish,c->detected,c->count,k<victims?roots_for(k):0);
    if(k>0) {
        char name[30]; snprintf(name,sizeof(name),"c%d.bin",k+1);
        FILE *b=output(name);
        REQUIRE(fwrite(c->t,4,c->count,b)==c->count && !fclose(b));
    }
}
int main(void) {
    if(getenv("FIG13_CPU")) cpu0=atoi(getenv("FIG13_CPU"));
    if(getenv("FIG13_HOT")) HOT=atoi(getenv("FIG13_HOT"));
    if(getenv("FIG13_ROOTS")) ROOTS=atoi(getenv("FIG13_ROOTS"));
    if(getenv("FIG13_OBJECTS")) NOBJ=atoi(getenv("FIG13_OBJECTS"));
    REQUIRE(HOT>=1 && HOT<=MAX_HOT && !(HOT&(HOT-1)));
#ifdef AEP_SINGLE_NODE
    REQUIRE(ROOTS>=2*(HOT+BATCH) && ROOTS<=1000000 && ROOTS%16==0);
#else
    if(getenv("FIG13_SHARED")) {
        int share=atoi(getenv("FIG13_SHARED"));
        REQUIRE(share%25==0);
        quarters=share/25;
    }
    REQUIRE(quarters>=1 && quarters<=3 && ROOTS>0 && ROOTS<=8000000 && ROOTS%16==0);
    REQUIRE(shared_for(1)>=HOT+BATCH);
#endif
    REQUIRE(NOBJ>=HOT && NOBJ<=2000000);
    fprintf(stderr,"CONFIG,%s,%d,%d,%d,%d\n",FIG13_MODE,HOT,ROOTS,NOBJ,BATCH);
    alarm(300);
    pin_cpu(cpu0+3);
    ns init_start=mono();
    s=(shared_state*)bench_mem("trace",sizeof(*s),-1);
    setup();
    ns setup_ns=mono()-init_start;
    fflush(NULL);
    FILE *events=output("events.csv"), *clients=output("clients.csv"), *passes=output("passes.csv");
    fprintf(clients,"client,pid,cpu,failed,first_ns,finish_ns,detected_ns,batches,roots\n");
    fprintf(events,"level,t0_ns,exit_ns,detected_ns,start_ns,end_ns,calls,retired_units,cas_retries,segments_returned,chunks_returned\n");
    fprintf(passes,"level,pass,lock_ns,unlock_ns,end_ns\n");
    for(int k=0;k<workers;k++) launch(k);
    ready(workers);
    prepared();
    FILE *faults=output("faults.csv");
    fprintf(faults,"level,minor,major,setup_ns,ready_ns\n");
    ns ready_ns=mono()-init_start;
    struct rusage before,after;
    ns t0=mono()+50*MS;
    __atomic_store_n(&s->start,t0,__ATOMIC_RELEASE);
    for(phase=0;phase<phases;phase++) {
        int failed=phase?2:1;
        const char *label=phase?"node":"client";
        ns target=(1+phase)*SEC;
        ns detected=0, last_exit=0;
        for(int i=0;i<failed;i++) {
            int status;
            pid_t p=waitpid(-1,&status,0);
            detected=mono()-t0;
            REQUIRE(p>0 && WIFEXITED(status) && WEXITSTATUS(status)==77);
            int k=phase;
            while(k<failed+phase && p!=pid[k]) k++;
            REQUIRE(k<failed+phase && !s->c[k].detected && s->c[k].finish>=target);
            if(s->c[k].finish>last_exit) last_exit=s->c[k].finish;
            s->c[k].detected=detected;
        }
        REQUIRE(detected<target+500*MS);
#ifndef AEP_SINGLE_NODE
        confirm_owner(phase);
#endif
        wait_until(t0+last_exit+500*MS);
        calls=0; retired=retries=segments_returned=chunks_returned=0;
        REQUIRE(!getrusage(RUSAGE_SELF,&before));
        ns begin=mono()-t0;
        recover();
        ns end=mono()-t0;
        REQUIRE(!getrusage(RUSAGE_SELF,&after));
        fprintf(faults,"%s,%ld,%ld,%lld,%lld\n",label,after.ru_minflt-before.ru_minflt,
                after.ru_majflt-before.ru_majflt,setup_ns,ready_ns);
        REQUIRE(end<(phase?4*SEC:2*SEC) && sched_getcpu()==cpu0+3);
        fprintf(events,"%s,%lld,%lld,%lld,%lld,%lld,%d,%lu,%lu,%lu,%lu\n",
                label,t0,last_exit,detected,begin,end,calls,retired,retries,segments_returned,chunks_returned);
        for(int i=0;i<calls;i++) fprintf(passes,"%s,%d,%lld,%lld,%lld\n",label,i+1,locked[i],unlocked[i],pass_end[i]);
        if(!phase) after_client();
    }
    int status;
    for(int k=victims;k<workers;k++)
        REQUIRE(waitpid(pid[k],&status,0)==pid[k] && WIFEXITED(status) && WEXITSTATUS(status)==0);
    REQUIRE(!fclose(faults));
    verify();
    for(int k=0;k<workers;k++) log_client(clients,k);
    REQUIRE(!fclose(clients) && !fclose(events) && !fclose(passes));
    FILE *audit=output("audit.csv");
#ifndef AEP_SINGLE_NODE
    FILE *work=output("work.csv");
    trace *c=&s->c[3];
    fprintf(work,"batches,private_pairs,shared_pairs,observed_object_frees\n%u,%lu,%lu,%lu\n",
            c->count,(unsigned long)c->count*HALF,(unsigned long)c->count*HALF,c->recycled);
    REQUIRE(!fclose(work));
    fprintf(audit,"objects_checked,residual,hot_objects,roots_per_fault,shared_refs,private_refs,private_objects\n%d,0,%d,%d,%d,%d,%d\n",
            NOBJ,HOT,ROOTS,shared_for(0),ROOTS-shared_for(0),private_for(0));
#else
    fprintf(audit,"objects_checked,residual,hot_objects,roots_per_fault\n%d,0,%d,%d\n",NOBJ,HOT,ROOTS);
#endif
    REQUIRE(!fclose(audit));
    return 0;
}
