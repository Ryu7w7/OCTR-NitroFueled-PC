/* A thread sleeps on a word of its own until another thread changes it and wakes it: WaitOnAddress on
 * Windows, futex on Linux. Nothing is shared between two waits, so waking one thread never waits for others.
 * winpthreads' condition variables do: after a broadcast, the next wait or signal on the same variable stops
 * until every thread that was woken has had its turn on a processor. */
#ifndef RUNTIME_PARK_H
#define RUNTIME_PARK_H
#include "runtime.h"
#include <pthread.h>
#ifdef _WIN32
__declspec(dllimport) int __stdcall WaitOnAddress(volatile void *address,void *seen,size_t size,unsigned long ms);
__declspec(dllimport) void __stdcall WakeByAddressSingle(void *address);
#else
#include <linux/futex.h>
#include <sys/syscall.h>
#include <unistd.h>
#endif
/* Sleeps while *word is `seen`, up to the deadline (runtime_wait_clock's nanoseconds, 0: none). It may come
 * back early, so callers look at the word again. 0: the deadline has passed. */
static inline int runtime_park(uint32_t *word,uint32_t seen,uint64_t deadline) {
#ifdef _WIN32
    unsigned long ms=0xffffffffUL;
    if (deadline) {
        const uint64_t now=runtime_wait_clock();
        if (now>=deadline) return 0;
        const uint64_t left=(deadline-now+999999)/1000000;
        ms=left<0xfffffffeu ? (unsigned long)left : 0xfffffffeUL;
    }
    WaitOnAddress(word,&seen,sizeof(*word),ms);
#else
    struct timespec end={.tv_sec=(time_t)(deadline/1000000000),.tv_nsec=(long)(deadline%1000000000)};
    if (deadline && runtime_wait_clock()>=deadline) return 0;
    /* The bitset form takes an absolute time on CLOCK_MONOTONIC. */
    syscall(SYS_futex,word,FUTEX_WAIT_BITSET_PRIVATE,seen,deadline ? &end : NULL,NULL,FUTEX_BITSET_MATCH_ANY);
#endif
    return 1;
}
/* Wakes the thread that sleeps on the word. The word may already be gone (its thread saw the change and
 * left): both systems only use the address to look for sleepers. */
static inline void runtime_unpark(uint32_t *word) {
#ifdef _WIN32
    WakeByAddressSingle(word);
#else
    syscall(SYS_futex,word,FUTEX_WAKE_PRIVATE,1,NULL,NULL,0);
#endif
}
/* A lock that is only held for a moment: a few looks before the thread goes to sleep for it. */
static inline void runtime_lock_brief(pthread_mutex_t *lock) {
    for (int i=0;i<64;++i) {
        if (!pthread_mutex_trylock(lock)) return;
        __builtin_ia32_pause();
    }
    pthread_mutex_lock(lock);
}
#endif
