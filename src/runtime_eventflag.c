/* SacredFire: kernel event flags (libkernel sceKernelCreateEventFlag and friends).
 * A flag is a 64-bit pattern with waiters; a waiter asks for a pattern with AND or OR semantics and
 * may clear all bits or its pattern when satisfied. Single-waiter flags (attr 0x10) refuse a second
 * waiter with EPERM; multi-waiter flags (attr 0x20) wake every satisfied waiter in FIFO order.
 * Timeouts are microseconds and are updated with the remaining time, as on the console.
 * CTR wakes its job workers with one flag, from the main thread, for every job it queues. Each waiter sleeps on
 * a word of its own and is woken outside the lock (runtime_park.h). Before, all of them shared one condition
 * variable: every job woke every worker and the main thread waited until all had run, 2 to 4 ms a frame. */
#define _GNU_SOURCE
#include "runtime.h"
#include "runtime_park.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <pthread.h>
#include <errno.h>
#include <time.h>
#define ERR(n) ((int32_t)(UINT32_C(0x80020000)|(n)))
#define WAIT_AND 0x01
#define WAIT_OR 0x02
#define CLEAR_ALL 0x10
#define CLEAR_PAT 0x20
#define ATTR_SINGLE 0x10
#define ATTR_MULTI 0x20
typedef struct EfWaiter {
    uint64_t pattern; uint32_t mode;
    uint64_t result; int32_t status;
    int taken;      /* out of the flag's list, under its lock: the thread that took it will set `done` */
    uint32_t done;  /* what the waiter sleeps on */
    struct EfWaiter *next;
} EfWaiter;
typedef struct EventFlag {
    pthread_mutex_t lock;
    uint32_t id, attr;  /* id 0: the slot is free, or its flag is deleted */
    uint64_t bits;
    EfWaiter *first;
    unsigned waiters;
    int ready;          /* the lock was made */
} EventFlag;
/* An ID is its slot and how often the slot was used, as in runtime_sema.c: slots are never freed, so a late
 * caller only locks one and sees that the ID is another. */
enum { SLOT_BITS=12, SLOTS=1<<SLOT_BITS, USES=1<<16 };
static EventFlag slots[SLOTS];
static uint16_t slot_uses[SLOTS];
static pthread_mutex_t create_lock=PTHREAD_MUTEX_INITIALIZER;
static unsigned last_slot;
static _Atomic size_t created, deleted, waits, sets, timeouts;

/* The flag, locked, or NULL. */
static EventFlag *find(uint32_t id) {
    EventFlag *f=&slots[id&(SLOTS-1)];
    if (!id || !__atomic_load_n(&f->ready,__ATOMIC_ACQUIRE)) return NULL;
    runtime_lock_brief(&f->lock);
    if (f->id==id) return f;
    pthread_mutex_unlock(&f->lock);
    return NULL;
}
static int satisfied(uint64_t bits,uint64_t pattern,uint32_t mode) {
    return (mode&WAIT_AND) ? (bits&pattern)==pattern : (bits&pattern)!=0;
}
/* Under the lock: takes out every waiter the current bits satisfy; the clear modes apply in wake order. */
static EfWaiter *settle(EventFlag *f) {
    EfWaiter *taken=NULL,**tail=&taken,**link=&f->first;
    while (*link) {
        EfWaiter *w=*link;
        if (satisfied(f->bits,w->pattern,w->mode)) {
            w->result=f->bits; w->status=0; w->taken=1;
            if (w->mode&CLEAR_ALL) f->bits=0;
            else if (w->mode&CLEAR_PAT) f->bits&=~w->pattern;
            *link=w->next; --f->waiters;
            w->next=NULL; *tail=w; tail=&w->next;
        } else link=&w->next;
    }
    return taken;
}
/* Under the lock: takes out every waiter, with an error. */
static EfWaiter *take_all(EventFlag *f,int32_t status) {
    EfWaiter *taken=f->first;
    for (EfWaiter *w=taken;w;w=w->next) { w->status=status; w->taken=1; }
    f->first=NULL; f->waiters=0;
    return taken;
}
/* Without the lock. A waiter lives on its thread's stack and may be gone as soon as `done` is set. */
static void wake(EfWaiter *w) {
    while (w) {
        EfWaiter *next=w->next;
        __atomic_store_n(&w->done,1,__ATOMIC_RELEASE);
        runtime_unpark(&w->done);
        w=next;
    }
}
static ABI int32_t ef_create(uint32_t *out,const char *name,uint32_t attr,uint64_t initial,const void *options) {
    if (!out || !name) return ERR(22);
    uint32_t kind=attr&(ATTR_SINGLE|ATTR_MULTI);
    if (kind==(ATTR_SINGLE|ATTR_MULTI) || (attr&~(uint32_t)(ATTR_SINGLE|ATTR_MULTI|0x3))) return ERR(22);
    if (options) { fputs("STOP: event flag options are not implemented\n",stderr); exit(21); }
    pthread_mutex_lock(&create_lock);
    EventFlag *f=NULL;
    for (unsigned tries=1;tries<SLOTS && !f;++tries) {
        last_slot=last_slot%(SLOTS-1)+1; /* slot 0 stays unused: no ID is 0 */
        EventFlag *free_one=&slots[last_slot];
        if (!free_one->ready) {
            if (pthread_mutex_init(&free_one->lock,NULL)) { pthread_mutex_unlock(&create_lock); return ERR(12); }
            __atomic_store_n(&free_one->ready,1,__ATOMIC_RELEASE);
        }
        pthread_mutex_lock(&free_one->lock);
        if (!free_one->id) f=free_one;
        else pthread_mutex_unlock(&free_one->lock);
    }
    if (!f) { pthread_mutex_unlock(&create_lock); return ERR(28); }
    f->id=((uint32_t)slot_uses[last_slot]++%USES)<<SLOT_BITS|last_slot;
    f->attr=kind ? kind : ATTR_SINGLE; f->bits=initial; f->first=NULL; f->waiters=0;
    *out=f->id;
    pthread_mutex_unlock(&f->lock);
    pthread_mutex_unlock(&create_lock);
    ++created;
    return 0;
}
static ABI int32_t ef_delete(uint32_t id) {
    EventFlag *f=find(id);
    if (!f) return ERR(3);
    /* Waiters of a deleted flag wake with EACCES, as the console reports. */
    EfWaiter *taken=take_all(f,ERR(13));
    f->id=0;
    pthread_mutex_unlock(&f->lock);
    ++deleted;
    wake(taken);
    return 0;
}
static ABI int32_t ef_set(uint32_t id,uint64_t bits) {
    EventFlag *f=find(id);
    if (!f) return ERR(3);
    f->bits|=bits;
    EfWaiter *taken=settle(f);
    pthread_mutex_unlock(&f->lock);
    ++sets;
    wake(taken);
    return 0;
}
static ABI int32_t ef_clear(uint32_t id,uint64_t bits) {
    EventFlag *f=find(id);
    if (!f) return ERR(3);
    f->bits&=bits; /* the argument is the mask of bits to keep */
    pthread_mutex_unlock(&f->lock);
    return 0;
}
static int32_t wait_pattern(uint32_t id,uint64_t pattern,uint32_t mode,uint64_t *result,uint32_t *timeout,int block) {
    uint32_t wait_mode=mode&(WAIT_AND|WAIT_OR), clear=mode&(CLEAR_ALL|CLEAR_PAT);
    if (!pattern || (wait_mode!=WAIT_AND && wait_mode!=WAIT_OR) || clear==(CLEAR_ALL|CLEAR_PAT) || (mode&~(uint32_t)0x33)) return ERR(22);
    EventFlag *f=find(id);
    if (!f) return ERR(3);
    if (satisfied(f->bits,pattern,mode)) {
        if (result) *result=f->bits;
        if (mode&CLEAR_ALL) f->bits=0; else if (mode&CLEAR_PAT) f->bits&=~pattern;
        pthread_mutex_unlock(&f->lock);
        return 0;
    }
    if (!block) { pthread_mutex_unlock(&f->lock); return ERR(16); } /* EBUSY: poll not satisfied */
    if (f->attr==ATTR_SINGLE && f->waiters) { pthread_mutex_unlock(&f->lock); return ERR(1); } /* EPERM */
    EfWaiter w={.pattern=pattern,.mode=mode};
    EfWaiter **link=&f->first;
    while (*link) link=&(*link)->next;
    *link=&w; ++f->waiters;
    pthread_mutex_unlock(&f->lock);
    ++waits;
    const uint64_t start=timeout ? runtime_wait_clock() : 0;
    uint64_t deadline=timeout ? start+(uint64_t)*timeout*1000 : 0;
    while (!__atomic_load_n(&w.done,__ATOMIC_ACQUIRE)) {
        if (runtime_park(&w.done,0,deadline)) continue;
        /* Out of time: this thread takes itself out, unless another has just taken it and is about to wake it. */
        runtime_lock_brief(&f->lock);
        if (!w.taken) {
            for (link=&f->first;*link!=&w;) link=&(*link)->next;
            *link=w.next; --f->waiters;
            w.status=ERR(60); w.done=1; ++timeouts;
        }
        pthread_mutex_unlock(&f->lock);
        deadline=0;
    }
    if (!w.status && result) *result=w.result;
    if (timeout) {
        const uint64_t spent=(runtime_wait_clock()-start)/1000;
        *timeout= spent>=*timeout ? 0 : (uint32_t)(*timeout-spent);
    }
    return w.status;
}
static ABI int32_t ef_wait(uint32_t id,uint64_t pattern,uint32_t mode,uint64_t *result,uint32_t *timeout) { return wait_pattern(id,pattern,mode,result,timeout,1); }
static ABI int32_t ef_poll(uint32_t id,uint64_t pattern,uint32_t mode,uint64_t *result) { return wait_pattern(id,pattern,mode,result,NULL,0); }
static ABI int32_t ef_cancel(uint32_t id,uint64_t pattern,int32_t *waiters) {
    EventFlag *f=find(id);
    if (!f) return ERR(3);
    if (waiters) *waiters=(int32_t)f->waiters;
    EfWaiter *taken=take_all(f,ERR(85)); /* ECANCELED */
    f->bits=pattern;
    pthread_mutex_unlock(&f->lock);
    wake(taken);
    return 0;
}
static const RuntimeExport exports[]={
    {"sceKernelCreateEventFlag",ef_create}, {"sceKernelDeleteEventFlag",ef_delete},
    {"sceKernelSetEventFlag",ef_set}, {"sceKernelClearEventFlag",ef_clear},
    {"sceKernelWaitEventFlag",ef_wait}, {"sceKernelPollEventFlag",ef_poll},
    {"sceKernelCancelEventFlag",ef_cancel},
};
uintptr_t runtime_eventflag_resolve(const char *name) { return RUNTIME_LOOKUP(exports,name); }
void runtime_eventflag_report(void) {
    printf("Runtime: event flags created=%zu, deleted=%zu, waits=%zu, sets=%zu, timeouts=%zu\n",created,deleted,waits,sets,timeouts);
}
