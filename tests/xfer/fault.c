#define _GNU_SOURCE
#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include <sched.h>
#include <sys/mman.h>
#include <sys/wait.h>
#include <unistd.h>
#include "init.h"
#include "dram.h"
#include "tool.h"
#include "recovery.h"

static int fd;
static void bind_core(int cpu)
{
    cpu_set_t set;
    CPU_ZERO(&set);
    CPU_SET(cpu, &set);
    assert(!sched_setaffinity(0, sizeof(set), &set));
}
static void attach(bool fresh)
{
    void *other = fresh ? aep_new_fd_dram(TOTAL_MEM_SIZE, true, fd) :
        mmap(NULL, TOTAL_MEM_SIZE, PROT_READ|PROT_WRITE, MAP_SHARED, fd, 0);
    assert(other != MAP_FAILED && other != (void *)cxl_shm_root_start);
    assert(!munmap(cxl_shm_root_start, TOTAL_MEM_SIZE));
    cxl_shm_root_start = other;
    char *old = local_image;
    local_image = aep_new_dram(TOTAL_MEM_SIZE, false);
    assert(local_image != MAP_FAILED && local_image != old);
    assert(!munmap(old, TOTAL_MEM_SIZE));
    l2d_offset = (uintptr_t)other - (uintptr_t)local_image;
}
static uint64_t *receive(int dst,int src)
{
    void *p;
    while (!(p=level2_recv_from(dst,src))) __asm__ volatile("pause");
    return p;
}
static void died(pid_t pid)
{
    int status;
    assert(waitpid(pid,&status,0)==pid && WIFEXITED(status) && WEXITSTATUS(status)==77);
}
static void lose_hints(aep_lane_t *q)
{
    // A failed node may lose any unflushed capacity/availability hints.
    atomic_store(&q->head,0);
    atomic_store(&q->tail,0);
}
static CXLObj *hdr(void *obj) {return (void *)((obj_block_t *)obj-1);}

static void node_exit(void)
{
    // Receiver 1 consumes 1600 messages. Sender 20 exits with another
    // 100 outstanding. There are also unread messages in the other direction.
    pid_t child=fork();
    assert(child>=0);
    if (!child) {
        bind_core(45);
        attach(false);
        for (int i=0;i<1700;i++) {
            uint64_t *p=level2_malloc(20,64,0);
            assert(p);
            p[2]=i;
            while(!level2_send_to(20,1,p)) __asm__ volatile("pause");
        }
        uint64_t *ack=receive(20,1);
        assert(ack[2]==17);
        _exit(77);
    }
    for (int i=0;i<1600;i++) assert(receive(1,20)[2]==(uint64_t)i);
    uint64_t *p=level2_malloc(1,64,0);
    assert(p);
    p[2]=17;
    for (int i=0;i<40;i++) assert(level2_send_to(1,20,p));
    died(child);
    assert(node_ref_present(1,hdr(p)));
    aep_lane_t *incoming=mail_lane(20,1), *outgoing=mail_lane(1,20);
    lose_hints(incoming);
    lose_hints(outgoing);
    aep_recovery_stats_t stats={0};
    assert(aep_recover_node_mailboxes(1,&stats));
    assert(!stats.invalid_lanes && stats.node_refs_retired==1);
    assert(!node_ref_present(1,hdr(p)));
    assert(incoming->head==1600 && incoming->tail==1700);
    assert(outgoing->head==40 && outgoing->tail==40 && outgoing->reset==40);
    for(int i=1600;i<1700;i++) {
        uint64_t *item=receive(1,20);
        assert(item[2]==(uint64_t)i && node_ref_present(0,hdr(item)));
    }
    assert(!level2_recv_from(1,20));
    lose_hints(incoming);
    lose_hints(outgoing);
    assert(aep_recover_node_mailboxes(1,&stats));
    assert(stats.node_refs_retired==1 && !level2_recv_from(1,20));
    // Rejoining receiver has a fresh AEP image and sees only the new send.
    p[2]=99;
    assert(level2_send_to(1,20,p));
    child=fork();
    assert(child>=0);
    if(!child){
        bind_core(45);
        attach(false);
        assert(receive(20,1)[2]==99 && !level2_recv_from(20,1));
        _exit(77);
    }
    died(child);
    assert(aep_recover_node_mailboxes(1,&stats));
    assert(stats.node_refs_retired==2 && outgoing->reset==41);
    puts("PASS separate processes, external exits, hint loss, 3 wraps, 100 pending in order, rejoin and repeat recovery");
}

static void images(void)
{
    uint64_t *p=level2_malloc(2,64,0);
    assert(p);
    aep_lane_t *q=mail_lane(2,21);
    bool changed;
    // Cut before registration, and after pin but before publishing.
    assert(replay_lane(2,21,LIVE_PEER,&changed) && !changed);
    node_ref_register(1,hdr(p));
    assert(replay_lane(2,21,LIVE_PEER,&changed) && !changed);
    assert(!level2_recv_from(21,2));
    assert(level2_send_to(2,21,p));
    uint64_t committed=q->slots[0];
    // Enumerate both permitted outcomes of a lost atomic slot write.
    lose_hints(q);
    q->slots[0]=0;
    assert(replay_lane(2,21,LIVE_PEER,&changed) && !level2_recv_from(21,2));
    q->slots[0]=committed;
    assert(replay_lane(2,21,LIVE_PEER,&changed) && changed);
    assert(level2_recv_from(21,2)==p);
    lose_hints(q);
    assert(replay_lane(2,21,LOCAL_RECEIVER,&changed) && changed);
    assert(!level2_recv_from(21,2));
    // Overwrite the first slot after a full ring and test predecessor/new images.
    for (int i=1;i<MAILBOX_SIZE;i++) {
        assert(level2_send_to(2,21,p) && level2_recv_from(21,2)==p);
    }
    assert(level2_send_to(2,21,p));
    uint64_t newer=q->slots[0];
    lose_hints(q);
    q->slots[0]=committed;
    assert(replay_lane(2,21,LOCAL_RECEIVER,&changed) && !level2_recv_from(21,2));
    q->slots[0]=newer;
    assert(replay_lane(2,21,LOCAL_RECEIVER,&changed));
    assert(level2_recv_from(21,2)==p);
    // Missing live record or NodeRef must fail closed.
    assert(level2_send_to(2,21,p));
    uint64_t save=q->slots[0];
    q->slots[0]=0;
    assert(!replay_lane(2,21,LOCAL_RECEIVER,&changed));
    q->slots[0]=save;
    node_ref_retire(hdr(p)); // deliberately emulate a damaged image
    assert(!replay_lane(2,21,LOCAL_RECEIVER,&changed));
    node_ref_register(1,hdr(p));
    assert(replay_lane(2,21,LOCAL_RECEIVER,&changed) && level2_recv_from(21,2)==p);
    level2_free(2,false,p);
    assert(!node_ref_present(1,hdr(p)));
    puts("PASS old/new atomic records, wrap boundary, stale hints, malformed log, missing pin, quiescent release");
}
int main(void)
{
    alarm(45);
    bind_core(44);
    init_aep_dsm();
    fd=memfd_create("xfer",0);
    assert(fd>=0 && !ftruncate(fd,TOTAL_MEM_SIZE));
    attach(true);
    node_exit();
    images();
    close(fd);
    return 0;
}
