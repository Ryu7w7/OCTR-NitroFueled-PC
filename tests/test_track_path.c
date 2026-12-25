#include "../src/runtime_track_path.h"
#include <assert.h>
#include <stdio.h>
#include <stdlib.h>

typedef struct {
    _Alignas(8) unsigned char c[272], m[40], spline[112];
    void *method;
} Fixture;

static void putf(unsigned char *p,float f) { memcpy(p,&f,4); }
static void putp(unsigned char *p,void *v) { memcpy(p,&v,sizeof v); }

static void reset(Fixture *f,int reverse) {
    memset(f,0,sizeof *f);
    f->method=&f->spline;
    putp(f->c+56,f->m);
    putp(f->m,&f->method);
    putf(f->c+84,reverse ? 40.f : 980.f);
    putf(f->c+176,track_path_f32(f->c+84));
    f->c[88]=f->c[180]=(unsigned char)reverse;
    f->c[12]=f->c[92]=f->c[96]=f->m[16]=1;
    putf(f->m+24,200.f);
    putf(f->m+28,1.f);
    putf(f->m+36,200.f);
    putf(f->spline+104,1000.f);
}

static float step(Fixture *f,float dt,double time) {
    return track_path_step(f->c,f->m,f->spline,(float *)(void *)(f->c+176),f->c+180,
                           1,dt,time,f->method);
}

static void check_guards(void) {
    Fixture f;
    reset(&f,0);
    const Fixture saved=f;
    const float dt=.02f;
    assert(step(&f,dt,dt)==dt);
    assert(step(&f,dt,1.)==dt*1.125f);
    assert(step(&f,dt,4.)==dt*.875f);
    assert(step(&f,dt,5.+dt)==dt);
    assert(step(&f,dt,5.+dt-.25)==dt*.875f);
    assert(step(&f,dt,5.+dt+.25)==dt*1.125f);
    assert(step(&f,dt,1700000000.)==dt);
    assert(step(&f,dt,NAN)==dt && step(&f,dt,-.1)==dt);
    assert(step(&f,.5f,.75)==.5f && step(&f,0.f,.5)==0.f);
    assert(!memcmp(&saved,&f,sizeof f));
    const int flags[]={12,24,88,92,128,180,200,208,224,240,241,242,243,244};
    for (size_t i=0;i<sizeof flags/sizeof *flags;i++) {
        f.c[flags[i]]=2;
        assert(step(&f,dt,1.)==dt);
        f=saved;
    }
    const int params[]={12,16,24,28,32,36};
    for (size_t i=0;i<sizeof params/sizeof *params;i++) {
        putf(f.m+params[i],NAN);
        assert(step(&f,dt,1.)==dt);
        f=saved;
    }
    putf(f.spline+104,0.f);
    assert(step(&f,dt,1.)==dt);
    putf(f.spline+104,INFINITY);
    assert(step(&f,dt,1.)==dt);
    f=saved;
    putf(f.c+176,NAN);
    assert(step(&f,dt,1.)==dt);
    f=saved;
    float unrelated=0.f;
    float *d=(float *)(void *)(f.c+176);
    assert(track_path_step(f.c,f.m,NULL,d,f.c+180,1,dt,1.,f.method)==dt);
    assert(track_path_step(f.c,f.m,f.spline,&unrelated,f.c+180,1,dt,1.,f.method)==dt);
    assert(track_path_step(f.c,f.m,f.spline,d,f.c+88,1,dt,1.,f.method)==dt);
    assert(track_path_step(f.c,f.m,f.spline,d,f.c+180,2,dt,1.,f.method)==dt);
    assert(track_path_step(f.c,f.m,f.spline,d,f.c+180,1,dt,1.,&unrelated)==dt);
    assert(track_path_step(f.c,f.m,f.spline,d,f.c+180,1,dt,1.,NULL)==dt);
    putp(f.c+56,NULL);
    assert(step(&f,dt,1.)==dt);
}

/* Simulate the downstream game's one native advance, including its wrap.
 * Start 0.2 seconds behind and omit 0.125 seconds around a handover. */
static void check_loop(int hz,int reverse) {
    Fixture f;
    reset(&f,reverse);
    const float dt=1.f/hz;
    const double start=track_path_f32(f.c+84);
    const float sign=reverse ? -1.f : 1.f;
    for (int i=1;i<=hz*30;i++) {
        const double time=.2+(double)i/hz+(i>hz*10 ? .125 : 0.);
        float next=step(&f,dt,time);
        assert(next>=dt*.875f && next<=dt*1.125f);
        float previous=track_path_f32(f.c+176);
        float current=previous+sign*200.f*next;
        if (current>1000.f) current-=1000.f;
        if (current<0.f) current+=1000.f;
        putf(f.c+176,current);
        if (i>hz*3 && (i<=hz*10 || i>hz*13)) {
            double error=remainder(current-(start+sign*200.*time),1000.);
            assert(fabs(error)<.01);
        }
    }
}

/* Optional read-only check for development against the supplied 1.21 ELF. */
static void check_image(const char *path,size_t shift) {
    FILE *file=fopen(path,"rb");
    const size_t bytes=0xed0000;
    unsigned char *image=malloc(bytes);
    assert(file && image);
    assert(fseek(file,0x4000,SEEK_SET)==0);
    assert(fread(image,1,bytes,file)==bytes);
    fclose(file);
    assert(track_path_layout(image,shift)==image+0xbf83b0);
    assert(track_path_layout(image,shift^0x10)==NULL);
    image[0xbf8480]^=1;
    assert(track_path_layout(image,shift)==NULL);
    free(image);
}

int main(int argc,char **argv) {
    assert(track_path_layout(NULL,0)==NULL);
    check_guards();
    const int hz[]={30,60,120,144,240};
    for (size_t i=0;i<sizeof hz/sizeof *hz;i++)
        for (int dir=0;dir<2;dir++) check_loop(hz[i],dir);
    if (argc>1) check_image(argv[1],argc>2 ? 0x10 : 0);
    puts("Track path checks passed");
    return 0;
}
