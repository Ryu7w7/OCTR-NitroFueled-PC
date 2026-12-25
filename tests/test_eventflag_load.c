/* Event flags under load (src/runtime_eventflag.c), used as CTR's job queue does: one flag, eleven workers that
 * each wait for a bit of their own, and a main thread that sets all the bits for every job, while other threads
 * keep the processors busy. Checks that no wake-up is lost, and prints what a set costs the main thread
 * (its argument: how many frames, 200 when left out). */
#define _GNU_SOURCE
#include "../src/runtime_eventflag.c"
#include <assert.h>
#include <sched.h>
#include <stdatomic.h>
uintptr_t runtime_lookup(const RuntimeExport *table,size_t count,const char *nid) { (void)table; (void)count; (void)nid; return 0; }
void runtime_wait_note(int kind,uint64_t ns) { (void)kind; (void)ns; }

enum { WORKERS=11, JOBS=40, MOST_FRAMES=5000 };
static int frames=200;
static uint32_t queue;
static _Atomic int pending, done_jobs, stop, sleeping;
static _Atomic uint64_t turns;
static void work(int rounds) { volatile uint64_t x=(uint64_t)rounds; for (int i=0;i<rounds;++i) x=x*6364136223846793005ull+1; }
static int take_job(void) {
    int n=pending;
    while (n>0) if (atomic_compare_exchange_weak(&pending,&n,n-1)) return 1;
    return 0;
}
static void *worker(void *arg) {
    const uint64_t bit=1ull<<(uintptr_t)arg;
    while (!stop) {
        while (take_job()) { work(4000); ++done_jobs; }
        ++sleeping;
        uint64_t got=0;
        assert(ef_wait(queue,bit,WAIT_AND|CLEAR_PAT,&got,NULL)==0 && (got&bit));
        --sleeping; ++turns;
    }
    return NULL;
}
static void *load(void *arg) { (void)arg; while (!stop) work(20000); return NULL; }
static int by_time(const void *a,const void *b) { const uint32_t x=*(const uint32_t *)a,y=*(const uint32_t *)b; return x<y?-1:x>y; }
static uint32_t cost[MOST_FRAMES*JOBS];
static void as_the_game(int busy) {
    pthread_t t[WORKERS],b[16];
    stop=0; pending=done_jobs=0; turns=0;
    assert(ef_create(&queue,"queue",0x21,0,NULL)==0);
    for (uintptr_t i=0;i<WORKERS;++i) assert(!pthread_create(&t[i],NULL,worker,(void *)i));
    for (int i=0;i<busy;++i) assert(!pthread_create(&b[i],NULL,load,NULL));
    size_t n=0; const uint64_t begin=runtime_wait_clock();
    for (int f=0;f<frames;++f) {
        const int target=done_jobs+JOBS;
        for (int j=0;j<JOBS;++j) {
            ++pending;
            if (sleeping>0) {
                const uint64_t a=runtime_wait_clock();
                assert(ef_set(queue,(1ull<<WORKERS)-1)==0);
                cost[n++]=(uint32_t)((runtime_wait_clock()-a)/100);
            }
            work(1500);
        }
        while (done_jobs<target) { if (take_job()) { work(4000); ++done_jobs; } else sched_yield(); }
    }
    const double frame=(double)(runtime_wait_clock()-begin)/1e6/frames;
    uint64_t total=0; for (size_t i=0;i<n;++i) total+=cost[i];
    qsort(cost,n,sizeof(*cost),by_time);
    printf("%d busy threads: %.3f ms a frame; %.1f sets a frame, %.1f us each (half under %.1f, 1%% over %.1f, worst %.1f), %.3f ms of the frame; %.0f workers woken a frame\n",
           busy,frame,(double)n/frames,total/10.0/(double)n,cost[n/2]/10.0,cost[n-n/100-1]/10.0,cost[n-1]/10.0,total/1e4/frames,(double)turns/frames);
    stop=1;
    while (sleeping>0) { assert(ef_set(queue,(1ull<<WORKERS)-1)==0); sched_yield(); }
    /* A worker may have passed its last look at `stop` and be about to sleep: its bit stays set for it. */
    assert(ef_set(queue,(1ull<<WORKERS)-1)==0);
    for (int i=0;i<WORKERS;++i) pthread_join(t[i],NULL);
    for (int i=0;i<busy;++i) pthread_join(b[i],NULL);
    assert(ef_delete(queue)==0);
}
/* Two threads hand a bit to each other: one lost wake-up and this never ends. */
static uint32_t ping;
static void *pong(void *arg) { (void)arg; for (int i=0;i<100000;++i) { assert(ef_wait(ping,1,WAIT_OR|CLEAR_PAT,NULL,NULL)==0); assert(ef_set(ping,2)==0); } return NULL; }
/* Waits that end at about the time the flag is set: each bit is either received or still there, never both or lost. */
static _Atomic int sent, received;
static void *late(void *arg) {
    (void)arg;
    for (int i=0;i<1200;++i) {
        uint32_t timeout=(uint32_t)(i%3)*1000; uint64_t got=0;
        const int32_t e=ef_wait(ping,4,WAIT_OR|CLEAR_PAT,&got,&timeout);
        assert(e==0 || (e==ERR(60) && timeout==0));
        if (!e) ++received;
    }
    return NULL;
}
static uint32_t gone;
static void *waiter(void *arg) { int32_t *e=arg; *e=ef_wait(gone,1,WAIT_OR,NULL,NULL); return NULL; }
int main(int argc,char **argv) {
    if (argc>1) frames=atoi(argv[1]);
    assert(frames>0 && frames<=MOST_FRAMES);
    setvbuf(stdout,NULL,_IONBF,0);
    pthread_t t;
    assert(ef_create(&ping,"ping",0x20,0,NULL)==0);
    assert(!pthread_create(&t,NULL,pong,NULL));
    for (int i=0;i<100000;++i) { assert(ef_set(ping,1)==0); assert(ef_wait(ping,2,WAIT_OR|CLEAR_PAT,NULL,NULL)==0); }
    pthread_join(t,NULL);
    pthread_t l[3];
    for (int i=0;i<3;++i) assert(!pthread_create(&l[i],NULL,late,NULL));
    for (int i=0;i<1500;++i) {
        uint64_t got;
        if (ef_poll(ping,4,WAIT_OR,&got)==ERR(16)) { ++sent; assert(ef_set(ping,4)==0); }
        struct timespec nap={0,(i%5)*200000}; nanosleep(&nap,NULL);
    }
    for (int i=0;i<3;++i) pthread_join(l[i],NULL);
    uint64_t left=0; const int rest=ef_poll(ping,4,WAIT_OR|CLEAR_PAT,&left)==0;
    assert(sent==received+rest);
    assert(ef_delete(ping)==0);
    /* Deleting and cancelling reach waiters, and a slot is used again under a new ID. */
    for (int i=0;i<300;++i) {
        int32_t e[4]={0}; pthread_t w[4]; const uint32_t before=gone;
        assert(ef_create(&gone,"gone",0x20,0,NULL)==0 && gone!=before);
        for (int k=0;k<4;++k) assert(!pthread_create(&w[k],NULL,waiter,&e[k]));
        for (int32_t n=0;n<4;) { EventFlag *f=find(gone); n=(int32_t)f->waiters; pthread_mutex_unlock(&f->lock); sched_yield(); }
        int32_t n=0;
        if (i&1) assert(ef_cancel(gone,0,&n)==0 && n==4);
        assert(ef_delete(gone)==0 && ef_set(gone,1)==ERR(3));
        for (int k=0;k<4;++k) { pthread_join(w[k],NULL); assert(e[k]==(i&1 ? ERR(85) : ERR(13))); }
    }
    as_the_game(0); as_the_game(4); as_the_game(8);
    puts("PASS: event flags under load");
    return 0;
}
