/* Kernel semaphores: 32-bit IDs, counted tokens and FIFO waiters.
 * Priority-ordered semaphores are approximated by FIFO order.
 * Each semaphore has its own lock and is found by its ID's slot: before, every operation of every thread
 * went through one lock and a walk of the list (the idea is bbport's, by deadinside28). */
#define _GNU_SOURCE
#include "runtime.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <pthread.h>
#include <errno.h>
#include <time.h>
#define ERR(n) ((int32_t)(UINT32_C(0x80020000)|(n)))
typedef struct Waiter {
    int32_t need, result;
    int done;
    pthread_cond_t event;
    struct Waiter *next;
} Waiter;
typedef struct Sema {
    pthread_mutex_t lock;
    uint32_t id, attr;  /* id 0: the slot is free, or its semaphore is deleted */
    int32_t count, initial, maximum;
    unsigned active;    /* waiters still to leave: the slot is not used again before */
    int ready;          /* the lock was made */
    Waiter *first;
} Sema;
/* An ID is its slot and how often the slot was used, so an old ID never finds a newer semaphore. The slots
 * are never freed: a late caller only locks one and sees that the ID is another. */
enum { SLOT_BITS=14, SLOTS=1<<SLOT_BITS, USES=1<<16 };
static Sema slots[SLOTS];
static uint16_t slot_uses[SLOTS];
static pthread_mutex_t create_lock=PTHREAD_MUTEX_INITIALIZER;
static unsigned last_slot;
static _Atomic size_t created, deleted, acquired, signaled, timed_out;
/* The semaphore, locked, or NULL. */
static Sema *find(uint32_t id) {
    Sema *s=&slots[id&(SLOTS-1)];
    if (!id || !__atomic_load_n(&s->ready,__ATOMIC_ACQUIRE)) return NULL;
    pthread_mutex_lock(&s->lock);
    if (s->id==id) return s;
    pthread_mutex_unlock(&s->lock);
    return NULL;
}
static void host_check(int e) {
    if (e) { fprintf(stderr,"STOP: semaphore host error %d\n",e); exit(21); }
}
/* Waits use this clock for their deadlines. winpthreads condition variables accept only
 * CLOCK_REALTIME (pthread_condattr_setclock(CLOCK_MONOTONIC) fails with EINVAL). */
#ifdef _WIN32
#define WAIT_CLOCK CLOCK_REALTIME
#else
#define WAIT_CLOCK CLOCK_MONOTONIC
#endif
static uint64_t now_ns(void) {
    struct timespec t;
    if (clock_gettime(WAIT_CLOCK,&t)) { perror("clock_gettime"); exit(1); }
    return (uint64_t)t.tv_sec*1000000000+(uint64_t)t.tv_nsec;
}
static ABI int32_t sem_create(uint32_t *out,const char *name,uint32_t attr,
                              int32_t initial,int32_t maximum,const void *options) {
    if (!out || !name || attr>2 || initial<0 || maximum<=0 || initial>maximum) return ERR(22);
    if (options) { fputs("STOP: semaphore options are not implemented\n",stderr); exit(21); }
    pthread_mutex_lock(&create_lock);
    Sema *s=NULL;
    for (unsigned tries=1;tries<SLOTS && !s;++tries) {
        last_slot=last_slot%(SLOTS-1)+1; /* slot 0 stays unused: no ID is 0 */
        Sema *free_one=&slots[last_slot];
        if (!free_one->ready) {
            int e=pthread_mutex_init(&free_one->lock,NULL);
            if (e) { pthread_mutex_unlock(&create_lock); return ERR(12); }
            __atomic_store_n(&free_one->ready,1,__ATOMIC_RELEASE);
        }
        pthread_mutex_lock(&free_one->lock);
        if (!free_one->id && !free_one->active) s=free_one;
        else pthread_mutex_unlock(&free_one->lock);
    }
    if (!s) { pthread_mutex_unlock(&create_lock); return ERR(28); }
    const uint32_t id=((uint32_t)slot_uses[last_slot]++%USES)<<SLOT_BITS|last_slot;
    s->attr=attr; s->count=s->initial=initial; s->maximum=maximum; s->first=NULL; s->id=id;
    *out=id;
    pthread_mutex_unlock(&s->lock);
    pthread_mutex_unlock(&create_lock);
    ++created;
    printf("Runtime: semaphore id=%u, attr=%u, initial=%d, max=%d\n",id,attr,initial,maximum);
    return 0;
}
static int32_t wait_count(uint32_t id,int32_t need,uint32_t *timeout,int block) {
    Sema *s=find(id);
    if (!s) return ERR(3);
    int32_t result=0;
    if (need<=0 || need>s->maximum) result=ERR(22);
    else if (s->count>=need) { s->count-=need; ++acquired; }
    else if (!block) result=ERR(16);
    else if (timeout && !*timeout) { result=ERR(60); ++timed_out; }
    else {
        /* Priority-ordered semaphores (attr 2) are served FIFO: there is no
           PS4 priority scheduler, host threads run at equal priority. */
        static int trace=-1; /* getenv walks the whole environment: asked once */
        if (trace<0) trace=getenv("BB_TRACE_SEMA")!=NULL;
        if (trace) fprintf(stderr,"Runtime: blocking wait on semaphore %u (need %d, count %d)\n",id,need,s->count); /* deadlock diagnosis */
        Waiter w={.need=need};
        pthread_condattr_t attr;
        host_check(pthread_condattr_init(&attr));
        host_check(pthread_condattr_setclock(&attr,WAIT_CLOCK));
        host_check(pthread_cond_init(&w.event,&attr));
        host_check(pthread_condattr_destroy(&attr));
        Waiter **tail=&s->first;
        while (*tail) tail=&(*tail)->next;
        *tail=&w; ++s->active;
        const uint64_t wait_start=runtime_wait_clock();
        uint64_t deadline=timeout ? now_ns()+(uint64_t)*timeout*1000 : 0;
        struct timespec end={.tv_sec=(time_t)(deadline/1000000000),.tv_nsec=(long)(deadline%1000000000)};
        while (!w.done) {
            int e=timeout ? pthread_cond_timedwait(&w.event,&s->lock,&end) : pthread_cond_wait(&w.event,&s->lock);
            if (e==ETIMEDOUT && !w.done) {
                Waiter **p=&s->first;
                while (*p!=&w) p=&(*p)->next;
                *p=w.next; w.result=ERR(60); w.done=1; ++timed_out;
            } else if (e!=ETIMEDOUT) host_check(e);
        }
        runtime_wait_note(2,runtime_wait_clock()-wait_start);
        result=w.result;
        if (!result) ++acquired;
        if (timeout) {
            uint64_t now=now_ns();
            *timeout=result ? 0 : (uint32_t)(now>=deadline ? 0 : (deadline-now)/1000);
        }
        host_check(pthread_cond_destroy(&w.event));
        --s->active;
    }
    pthread_mutex_unlock(&s->lock);
    return result;
}
static ABI int32_t sem_wait(uint32_t id,int32_t need,uint32_t *timeout) { return wait_count(id,need,timeout,1); }
static ABI int32_t sem_poll(uint32_t id,int32_t need) { return wait_count(id,need,NULL,0); }
static ABI int32_t sem_signal(uint32_t id,int32_t count) {
    Sema *s=find(id);
    if (!s) return ERR(3);
    int32_t result=0;
    if (count<=0 || count>s->maximum-s->count) result=ERR(22);
    else {
        s->count+=count; ++signaled;
        Waiter **p=&s->first;
        while (*p) {
            Waiter *w=*p;
            if (w->need>s->count) { p=&w->next; continue; }
            s->count-=w->need; *p=w->next; w->done=1;
            host_check(pthread_cond_signal(&w->event));
        }
    }
    pthread_mutex_unlock(&s->lock);
    return result;
}
static int32_t wake_all(Sema *s,int32_t result) {
    int32_t count=0;
    while (s->first) {
        Waiter *w=s->first; s->first=w->next;
        w->result=result; w->done=1; ++count;
        host_check(pthread_cond_signal(&w->event));
    }
    return count;
}
static ABI int32_t sem_cancel(uint32_t id,int32_t count,int32_t *waiters) {
    Sema *s=find(id);
    if (!s) return ERR(3);
    int32_t result=0;
    if (count>s->maximum) result=ERR(22);
    else {
        int32_t n=wake_all(s,ERR(85));
        if (waiters) *waiters=n;
        s->count=count<0 ? s->initial : count;
    }
    pthread_mutex_unlock(&s->lock);
    return result;
}
static ABI int32_t sem_delete(uint32_t id) {
    Sema *s=find(id);
    if (!s) return ERR(3);
    s->id=0; ++deleted;
    wake_all(s,ERR(13));
    pthread_mutex_unlock(&s->lock);
    return 0;
}
/* Read-only test/diagnostic snapshot, not exposed to guest code. */
unsigned runtime_sema_waiters(uint32_t id) {
    Sema *s=find(id); unsigned n=0;
    if (!s) return 0;
    for (Waiter *w=s->first;w;w=w->next) ++n;
    pthread_mutex_unlock(&s->lock);
    return n;
}
uintptr_t runtime_sema_resolve(const char *name) {
    if (runtime_nid_equals(name,"188x57JYp0g#libkernel")) return (uintptr_t)sem_create;
    if (runtime_nid_equals(name,"Zxa0VhQVTsk#libkernel")) return (uintptr_t)sem_wait;
    if (runtime_nid_equals(name,"4czppHBiriw#libkernel")) return (uintptr_t)sem_signal;
    if (runtime_nid_equals(name,"12wOHk8ywb0#libkernel")) return (uintptr_t)sem_poll;
    if (runtime_nid_equals(name,"4DM06U2BNEY#libkernel")) return (uintptr_t)sem_cancel;
    if (runtime_nid_equals(name,"R1Jvn8bSCW8#libkernel")) return (uintptr_t)sem_delete;
    return 0;
}
void runtime_sema_report(void) {
    printf("Runtime: semaphores created=%zu, deleted=%zu, acquired=%zu, signals=%zu, timeouts=%zu\n",
           created,deleted,acquired,signaled,timed_out);
}

