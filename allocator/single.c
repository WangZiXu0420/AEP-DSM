#define _GNU_SOURCE
#include "single.h"
#include <string.h>
#include <assert.h>
#include "dram.h"
#include "init.h"
#define SINGLE_CLASSES 1024
#define CONTROL (192UL << 20)
#define PAGE 65536UL
enum { RECYCLED, PRIVATE, SHARED };
typedef struct {
    uint32_t refs;
    uint16_t state, edges;
} Header;
_Static_assert(sizeof(Header) == 8, "layout");
typedef struct {
    Header *returned;
    uint32_t holds, first;
} Generation;
typedef struct {
    uint32_t step, used, owner, next;
    Generation *group;
    Generation storage;
} Page;
_Static_assert(sizeof(Page) <= 56, "page layout");
typedef struct {
    Header *free;
    char *next, *limit;
    Page *page;
} Class;

#define CLOSED (UINT64_C(1) << 63)
#define EPOCH (UINT64_C(1) << 32)
#define TABLE (1u << 18)
#define MASK (TABLE - 1)
_Static_assert((SINGLE_MAIL & (SINGLE_MAIL - 1)) == 0, "ring power of two");
_Static_assert(SINGLE_ROWS * 2 <= TABLE, "bounded load");
_Static_assert(__atomic_always_lock_free(8, 0) && __atomic_always_lock_free(4, 0),
               "native atomics");
typedef struct {
    _Alignas(64) uint64_t tail;
    _Alignas(64) uint32_t head;
    _Alignas(64) Header *slots[SINGLE_MAIL];
} Ring;
typedef struct {
    Header *h;
    uint32_t count, index;
} Entry;
typedef struct {
    _Alignas(64) int stopped;
    _Alignas(64) unsigned first, distinct, cursor;
    Generation *group;
    Class classes[SINGLE_CLASSES];
    Ring inbox[NUM_CLIENT];

    _Alignas(64) Entry owned[TABLE];
    uint32_t active[SINGLE_ROWS];
    _Alignas(64) Class split64;

    uint32_t local64;
} Client;

#define PAGES ((SINGLE_BYTES - CONTROL) / PAGE)
typedef struct {
    Client clients[NUM_CLIENT];
    _Alignas(64) uint64_t allocated[PAGES / 64];
} Pool;
_Static_assert(sizeof(Pool) <= CONTROL && PAGES % 64 == 0, "pool layout");
const int CLIENT_TOPO[NUM_CLIENT] = {0};
static Pool *pool;
void *single_pool(void) { return pool; }
bool init_aep_dsm_simulated(void)
{
    if (pool)
        return true;
    void *p = aep_new_dram(SINGLE_BYTES, true);
    if (p == MAP_FAILED)
        return false;
    pool = p;
    return true;
}
void init_aep_dsm(void)
{
    if (!init_aep_dsm_simulated())
        perror("AEP single-node initialization");
}

static int valid(int i) { return i > 0 && i < NUM_CLIENT; }
static int live(int i)
{
    return pool && valid(i) && !__atomic_load_n(&pool->clients[i].stopped, __ATOMIC_ACQUIRE);
}
static size_t offset(Header *h) { return (uintptr_t)h - (uintptr_t)pool; }
static Page *page_of(Header *h) { return (Page *)((char *)pool + (offset(h) & ~(PAGE - 1))); }
static int owner(Header *h) { return page_of(h)->owner; }
static Page *at(unsigned i) { return (Page *)((char *)pool + CONTROL + PAGE * (i - 1)); }
static Page *acquire_page(int id, Client *c, uint32_t step)
{
    for (unsigned i = 0; i < PAGES / 64; i++) {
        uint64_t word = __atomic_load_n(&pool->allocated[i], __ATOMIC_RELAXED);
        while (~word) {
            unsigned bit = __builtin_ctzll(~word);
            uint64_t next = word | (UINT64_C(1) << bit);
            if (!__atomic_compare_exchange_n(&pool->allocated[i], &word, next, true,
                                             __ATOMIC_ACQUIRE, __ATOMIC_RELAXED))
                continue;
            unsigned n = 64 * i + bit + 1;
            Page *p = at(n);
            *p = (Page){.step = step, .owner = (unsigned)id, .next = c->first};
            if (!c->group) {
                c->group = &p->storage;
                c->group->holds = 1;
            }
            p->group = c->group;
            c->first = n;
            return p;
        }
    }
    return NULL;
}

enum { SLOTS64 = 909, DATA64 = PAGE - SLOTS64 * 64 };
_Static_assert(sizeof(Header) * SLOTS64 + sizeof(Page) <= DATA64 && DATA64 % 64 == 0,
               "side metadata");
static inline Header *side(Page *p, size_t i)
{
    return (Header *)((char *)p + sizeof(Page) + i * sizeof(Header));
}
static inline void *data64(Header *h, Page *pg)
{
    return (char *)pg + DATA64 + (((uintptr_t)h - (uintptr_t)pg - sizeof(Page)) << 3);
}
static inline void *payload(Header *h)
{
    Page *pg = page_of(h);
    if (pg->step)
        return h + 1;
    return data64(h, pg);
}
static Header *header(void *p)
{
    uintptr_t off = (uintptr_t)p - (uintptr_t)pool;
    if (!pool || off < CONTROL || off >= SINGLE_BYTES)
        return NULL;
    Page *pg = page_of((Header *)p);
    size_t pos = off & (PAGE - 1);
    if (pg->step) {
        if (pos < 64 || (pos - 64) % pg->step ||
            (pos - 64) / pg->step >= __atomic_load_n(&pg->used, __ATOMIC_RELAXED))
            return NULL;
        return (Header *)((uintptr_t)p - sizeof(Header));
    }
    if (pos < DATA64 || pos % 64 ||
        (pos - DATA64) / 64 >= __atomic_load_n(&pg->used, __ATOMIC_RELAXED))
        return NULL;
    return side(pg, (pos - DATA64) >> 6);
}
static bool private_owner(int id, Header *h)
{
    Page *page = page_of(h);
    return page->owner == (unsigned)id && page->group == pool->clients[id].group;
}

static uint16_t state(Header *h) { return __atomic_load_n(&h->state, __ATOMIC_ACQUIRE); }
static void set(Header *h, uint16_t s) { __atomic_store_n(&h->state, s, __ATOMIC_RELEASE); }
static void push(Header **list, Header *h)
{
    memcpy(payload(h), list, sizeof(*list));
    *list = h;
}
static Header *pop(Header **list)
{
    Header *h = *list;
    memcpy(list, payload(h), sizeof(*list));
    return h;
}

static size_t release_group(Generation *group)
{
    if (__atomic_fetch_sub(&group->holds, 1, __ATOMIC_ACQ_REL) != 1)
        return 0;
    size_t pages = 0;
    for (unsigned k = group->first, next; k; k = next) {
        next = at(k)->next;
        __atomic_fetch_and(&pool->allocated[(k - 1) / 64], ~(UINT64_C(1) << ((k - 1) % 64)),
                           __ATOMIC_RELEASE);
        pages++;
    }
    return pages;
}

static Class *size_class(Client *c, Header *h)
{
    uint32_t step = page_of(h)->step;
    return step ? &c->classes[step / 16 - 1] : &c->split64;
}

static void collect_returns(Client *c)
{
    if (!c->group)
        return;
    Header *list = __atomic_exchange_n(&c->group->returned, NULL, __ATOMIC_ACQUIRE);
    while (list) {
        Header *h = pop(&list);
        push(&size_class(c, h)->free, h);
    }
}

static void remote_push(Generation *q, Header *h)
{
    Header *old = __atomic_load_n(&q->returned, __ATOMIC_RELAXED);
    do {
        memcpy(payload(h), &old, sizeof old);
    } while (!__atomic_compare_exchange_n(&q->returned, &old, h, true, __ATOMIC_RELEASE,
                                          __ATOMIC_RELAXED));
}

static Header *refill(int id, Client *c, Class *q, size_t stride)
{
    collect_returns(c);
    if (q->free)
        return pop(&q->free);
    q->page = acquire_page(id, c, stride);
    if (!q->page)
        return NULL;
    char *b = (char *)q->page;
    q->limit = b + PAGE;
    q->next = b + 56 + stride;
    q->page->used = 1;
    return (Header *)(b + 56);
}
static inline Header *reserve(int id, size_t stride)
{
    Client *c = &pool->clients[id];
    Class *q = &c->classes[stride / 16 - 1];
    Header *h;
    if (q->free)
        h = pop(&q->free);
    else if (q->next && (size_t)(q->limit - q->next) >= stride) {
        h = (Header *)q->next;
        q->next += stride;
        __atomic_store_n(&q->page->used, q->page->used + 1, __ATOMIC_RELAXED);
    } else
        h = refill(id, c, q, stride);
    return h;
}
static inline void *alloc64(int id)
{
    Client *c = &pool->clients[id];
    _Static_assert(SINGLE_BYTES / 8 <= UINT32_MAX, "free list offsets");
    if (c->local64) {
        Header *h = (Header *)((char *)pool + (size_t)c->local64 * 8);
        c->local64 = h->refs;
        *h = (Header){1, PRIVATE, 0};
        return data64(h, page_of(h));
    }
    Class *q = &c->split64;
    if (!q->free && q->next == q->limit) {
        collect_returns(c);
        if (!q->free) {
            q->page = acquire_page(id, c, 0);
            if (!q->page)
                return NULL;
            char *b = (char *)q->page;
            q->next = b + DATA64;
            q->limit = b + PAGE;
        }
    }
    Header *h;
    void *p;
    if (q->free) {
        h = q->free;
        p = data64(h, page_of(h));
        memcpy(&q->free, p, sizeof q->free);
    } else {
        h = side(q->page, q->page->used);
        __atomic_store_n(&q->page->used, q->page->used + 1, __ATOMIC_RELAXED);
        p = q->next;
        q->next += 64;
    }
    *h = (Header){1, PRIVATE, 0};
    return p;
}
void *level2_malloc(int id, uint64_t bytes, uint32_t edges)
{
    if (!live(id) || edges > 2046 || bytes > SINGLE_CLASSES * 16 - 8)
        return NULL;
    if (bytes == 64 && !edges)
        return alloc64(id);
    if (bytes < 8)
        bytes = 8;
    size_t stride = (bytes + 8ull * edges + 23) & ~15UL;
    if (stride > SINGLE_CLASSES * 16)
        return NULL;
    Header *h = reserve(id, stride);
    if (!h)
        return NULL;
    *h = (Header){1, PRIVATE, edges};
    if (edges)
        memset((char *)h + stride - 8 * edges, 0, 8 * edges);
    return h + 1;
}

static void recycle(Header *h, bool remote)
{
    set(h, RECYCLED);
    if (remote) {
        Generation *group = page_of(h)->group;
        remote_push(group, h);
        release_group(group);
    } else {
        Client *c = &pool->clients[owner(h)];
        push(&size_class(c, h)->free, h);
    }
}

static unsigned home(Header *h)
{
    uintptr_t v = offset(h) >> 3;
    return (unsigned)(v ^ (v >> 17) ^ (v >> 23)) & MASK;
}
static Entry *lookup(Client *c, Header *h)
{
    unsigned i = home(h);
    while (c->owned[i].h && c->owned[i].h != h)
        i = (i + 1) & MASK;
    return c->owned + i;
}
static bool remember(Client *c, Header *h, uint32_t n)
{
    Entry *e = lookup(c, h);
    if (!n || e->count > UINT32_MAX - n)
        return false;
    if (!e->h) {
        if (c->distinct >= SINGLE_ROWS)
            return false;
        e->index = c->distinct++;
        c->active[e->index] = e - c->owned;
        e->h = h;
    }
    e->count += n;
    return true;
}
static void erase(Client *c, Entry *e)
{
    unsigned hole = (unsigned)(e - c->owned);
    unsigned last = c->active[--c->distinct];
    c->active[e->index] = last;
    c->owned[last].index = e->index;
    for (unsigned i = (hole + 1) & MASK; c->owned[i].h; i = (i + 1) & MASK) {
        unsigned base = home(c->owned[i].h);
        if (((i - base) & MASK) > ((hole - base) & MASK)) {
            c->owned[hole] = c->owned[i];
            c->active[c->owned[hole].index] = hole;
            hole = i;
        }
    }
    c->owned[hole] = (Entry){0};
}

static bool retain(Header *h)
{
    uint32_t old = __atomic_load_n(&h->refs, __ATOMIC_RELAXED);
    do {
        if (!old || old == UINT32_MAX)
            return false;
    } while (!__atomic_compare_exchange_n(&h->refs, &old, old + 1, true, __ATOMIC_RELAXED,
                                          __ATOMIC_RELAXED));
    return true;
}
static void drop(Header *h, uint32_t n)
{
    uint32_t old = __atomic_fetch_sub(&h->refs, n, __ATOMIC_ACQ_REL);
    assert(n && old >= n);
    if (old == n)
        recycle(h, true);
}
static bool change(int id, Header *h, int add)
{
    if (!live(id) || !h)
        return false;
    uint16_t st = state(h);
    if (st == PRIVATE) {
        if (!private_owner(id, h))
            return false;
        if (add) {
            if (h->refs == UINT32_MAX)
                return false;
            h->refs++;
        } else if (!--h->refs)
            recycle(h, 0);
        return true;
    }
    if (st != SHARED)
        return false;
    Client *c = &pool->clients[id];
    Entry *e = lookup(c, h);
    if (!e->h)
        return false;
    if (add) {
        if (!retain(h))
            return false;
        e->count++;
    } else {
        if (!--e->count)
            erase(c, e);
        drop(h, 1);
    }
    return true;
}
void level2_free(int id, bool special, void *p)
{
    if (special || !live(id))
        return;
    Header *h = header(p);
    if (!h)
        return;
    if (state(h) != PRIVATE || page_of(h)->step) {
        change(id, h, 0);
        return;
    }
    if (!private_owner(id, h))
        return;
    if (--h->refs == 0) {
        Client *c = &pool->clients[id];
        set(h, RECYCLED);
        h->refs = c->local64;
        c->local64 = (uint32_t)(offset(h) >> 3);
    }
}

void level2_link_reference(int id, uint64_t *slot, uint64_t target)
{
    if (slot && change(id, header((void *)(target + sizeof(Header))), 1))
        *slot = target;
}
void level2_unlink_reference(int id, uint64_t *slot, uint64_t target)
{
    if (slot && *slot == target && change(id, header((void *)(target + sizeof(Header))), 0))
        *slot = 0;
}

bool level2_send_to(int id, int dst, void *p)
{
    Header *h = header(p);
    if (!live(id) || !live(dst) || !h || id == dst)
        return false;
    Client *c = &pool->clients[id];
    Ring *q = &pool->clients[dst].inbox[id];
    uint64_t tail = __atomic_load_n(&q->tail, __ATOMIC_ACQUIRE);
    if (tail & CLOSED)
        return false;
    uint32_t pos = (uint32_t)tail;
    if (pos - __atomic_load_n(&q->head, __ATOMIC_ACQUIRE) >= SINGLE_MAIL)
        return false;
    uint16_t st = state(h);
    if (st == PRIVATE) {
        if (!private_owner(id, h) || h->refs == UINT32_MAX || !remember(c, h, h->refs))
            return false;
        __atomic_fetch_add(&c->group->holds, 1, __ATOMIC_RELAXED);
        h->refs++;
        set(h, SHARED);
    } else if (st != SHARED || !lookup(c, h)->h || !retain(h)) {
        return false;
    }
    q->slots[pos & (SINGLE_MAIL - 1)] = h;

    uint64_t next = (tail & ~(uint64_t)UINT32_MAX) | (uint32_t)(pos + 1);
    if (__atomic_compare_exchange_n(&q->tail, &tail, next, false, __ATOMIC_RELEASE,
                                    __ATOMIC_RELAXED))
        return true;
    drop(h, 1);
    if (st == PRIVATE) {
        erase(c, lookup(c, h));
        __atomic_fetch_sub(&c->group->holds, 1, __ATOMIC_RELEASE);
        set(h, PRIVATE);
    }
    return false;
}
static void *receive(int id, int src)
{
    if (!live(id) || !valid(src) || id == src)
        return NULL;
    Client *c = &pool->clients[id];
    Ring *q = &c->inbox[src];
    uint32_t pos = __atomic_load_n(&q->head, __ATOMIC_RELAXED);
    uint64_t tail = __atomic_load_n(&q->tail, __ATOMIC_ACQUIRE);
    if ((tail & CLOSED) || pos == (uint32_t)tail)
        return NULL;
    Header *h = q->slots[pos & (SINGLE_MAIL - 1)];
    if (!remember(c, h, 1))
        return NULL;
    __atomic_store_n(&q->head, pos + 1, __ATOMIC_RELEASE);
    return payload(h);
}
void *level2_recv_from(int id, int src)
{
    if (src)
        return receive(id, src);
    if (!live(id))
        return NULL;
    unsigned *cursor = &pool->clients[id].cursor;
    for (int i = 1; i < NUM_CLIENT; i++) {
        *cursor = *cursor % (NUM_CLIENT - 1) + 1;
        void *p = receive(id, *cursor);
        if (p)
            return p;
    }
    return NULL;
}

int single_recover(int id, single_stats_t *s)
{
    single_stats_t stats = {0};
    if (!pool || !valid(id))
        return -1;
    Client *c = &pool->clients[id];
    bool first = !__atomic_exchange_n(&c->stopped, 1, __ATOMIC_ACQ_REL);
    if (first) {
        for (int src = 1; src < NUM_CLIENT; src++) {
            Ring *q = &c->inbox[src];
            uint32_t end = (uint32_t)__atomic_fetch_or(&q->tail, CLOSED, __ATOMIC_ACQ_REL);
            uint32_t i = __atomic_load_n(&q->head, __ATOMIC_RELAXED);
            while (i != end) {
                Header *h = q->slots[i & (SINGLE_MAIL - 1)];
                drop(h, 1);
                stats.pending++;
                i++;
            }
            __atomic_store_n(&q->head, end, __ATOMIC_RELEASE);
        }
    }
    while (c->distinct) {
        uint32_t index = c->active[--c->distinct];
        Entry e = c->owned[index];
        c->owned[index] = (Entry){0};
        stats.held += e.count;
        stats.rows++;
        drop(e.h, e.count);
    }
    if (c->group) {
        c->group->first = c->first;
        stats.pages = release_group(c->group);
        c->group = NULL;
        c->first = c->local64 = 0;
        memset(c->classes, 0, sizeof c->classes);
        c->split64 = (Class){0};
    }
    c->cursor = 0;
    if (s)
        *s = stats;
    return first;
}
int single_resume(int id)
{
    if (!pool || !valid(id))
        return -1;
    Client *c = &pool->clients[id];
    if (!__atomic_load_n(&c->stopped, __ATOMIC_ACQUIRE))
        return 0;
    for (int src = 1; src < NUM_CLIENT; src++) {
        Ring *q = &c->inbox[src];
        uint64_t old = __atomic_load_n(&q->tail, __ATOMIC_RELAXED);
        assert((old & CLOSED) && (uint32_t)old == __atomic_load_n(&q->head, __ATOMIC_RELAXED));

        __atomic_store_n(&q->tail, (old + EPOCH) & ~CLOSED, __ATOMIC_RELEASE);
    }
    __atomic_store_n(&c->stopped, 0, __ATOMIC_RELEASE);
    return 1;
}
uint32_t single_refs(void *p)
{
    Header *h = header(p);
    if (!h)
        return 0;
    uint16_t st = state(h);
    if (st == SHARED)
        return __atomic_load_n(&h->refs, __ATOMIC_ACQUIRE);
    return st == PRIVATE && private_owner(owner(h), h) ? h->refs : 0;
}
unsigned long single_recover_clients(int id)
{
    if (!pool || (id != -1 && !valid(id)))
        return (unsigned long)-1;
    unsigned long total = 0;
    int first = id == -1 ? 1 : id, end = id == -1 ? NUM_CLIENT : id + 1;
    for (int i = first; i < end; i++) {
        single_stats_t stats;
        if (single_recover(i, &stats) < 0)
            return (unsigned long)-1;
        total += stats.held + stats.pending + stats.pages;
    }
    for (int i = first; i < end; i++)
        single_resume(i);
    return total;
}
