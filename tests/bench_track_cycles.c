/* CPU microbenchmark only. The fixture's native callback is a stand-in.
 * Compare identical controller workloads. No renderer, real game or sockets. */
#define TRACK_FIXTURE_COUNT 192
#define main run_regressions
#include "test_handoff_obstacles.c"
#undef main

static double microseconds(void) {
    struct timespec ts;
    CHECK(clock_gettime(CLOCK_MONOTONIC,&ts)==0);
    return ts.tv_sec*1000000.0+ts.tv_nsec*.001;
}
static int ascending(const void *a,const void *b) {
    double x=*(const double *)a,y=*(const double *)b;
    return (x>y)-(x<y);
}
static void sample(int n,int sync,int loss) {
    setup(); independent_clock=1;
    motion_velocity_type=mark+3;
    word(keys,12,n);
    int pool=6;
    for (int j=0;j<pool;++j) {
        struct Mover *off=movers+n+j;
        off->vt[0]=motion_velocity_type;
        word(off->controller,24,3);
    }
    for (int i=0;i<n;++i) {
        struct Mover *m=movers+i;
        rig(i,i%2 ? -1 : 1);
        link_at(m->entity,0x30,transforms[i]);
        word(m->list,12,pool+1);
        for (int j=0;j<pool;++j) m->controllers[j+1]=movers[n+j].controller;
        apply_pose(i);
    }
    fake_offset=sync ? INT64_C(1800000000000) : 0;
    motion_seek=seek;
    const float dt=1.f/144;
    step(1,dt);
    track_frame(31,1000);
    if (loss) { lost(); rebind(1); }
    double costs[2000];
    for (int i=-100;i<2000;++i) {
        int f=102+i;
        if (!i) probes=uncached_probes=0;
        const double begin=microseconds();
        step(f,dt);
        if (sync) track_frame(31,1000+(f-1)*1000/144);
        for (int j=0;j<n;++j) if (!loss || j%2==0) tick(j);
        poll_track_motion(31);
        double elapsed=microseconds()-begin;
        if (i>=0) costs[i]=elapsed;
    }
    qsort(costs,2000,sizeof *costs,ascending);
    for (int i=0;i<n;++i) CHECK(movers[i].calls>=2098 && movers[i].calls<=2100);
    CHECK(!probes && !uncached_probes);
    printf("actors=%d sync=%d loss=%d median_us=%.2f p95_us=%.2f p99_us=%.2f repeat_reads=%u\n",
           n,sync,loss,costs[1000],costs[1899],costs[1979],probes);
    motion_velocity_type=NULL;
}
int main(void) {
    const int sizes[]={4,138,183};
    for (int s=0;s<3;++s) {
        sample(sizes[s],0,0);
        sample(sizes[s],1,0);
        sample(sizes[s],1,1);
    }
    return 0;
}
