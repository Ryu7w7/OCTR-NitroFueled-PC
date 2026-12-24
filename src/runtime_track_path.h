#ifndef RUNTIME_TRACK_PATH_H
#define RUNTIME_TRACK_PATH_H

#include <math.h>
#include <stddef.h>
#include <stdint.h>
#include <string.h>

/* Once at startup, after the main image size and movement layout checks.
 * Identify CSplineConstantVelocityMover and the specific progress, direction,
 * speed and length fields used below. No game functions are called here.
 * EU 1.21 has the mover itself where the US game has it: only the controller's
 * code is 16 bytes earlier there. */
static inline void *track_path_layout(unsigned char *image, size_t shift) {
    if (!image || (shift!=0 && shift!=0x10)) return NULL;
    unsigned char *getter=image+0xbf83b0;
    int32_t rel;
    memcpy(&rel,getter+3,4);
    if (memcmp(getter,"\x48\x8b\x05",3) || getter[7]!=0xc3 ||
        rel!=(int32_t)(0x2ad88f0-(0xbf83b0+7))) return NULL;
    const unsigned char *m=image+0xbf8480;
    const unsigned char *c=image+0xecd1c0-shift;
    if (memcmp(m-0x17,"\x8b\x47\x24\x89\x47\x18",6) ||
        memcmp(m,"\xb8\x01\0\0\0\x48\x85\xf6\x74\x70\x44\x8b\x56\x68",14) ||
        memcmp(m+0x29,"\xc5\xfa\x10\x57\x18\xc5\xfa\x10\x09\x80\x7f\x10\0"
                      "\xc5\xea\x59\x57\x1c\xc5\xea\x58\x57\x20",23) ||
        memcmp(m+0x6b,"\xc5\xfa\x11\x01",4) ||
        memcmp(m+0x80,"\xc5\xe2\x59\x5f\x0c",5) ||
        memcmp(m+0xd1,"\x41\x83\xf8\x01\x75\x3d",6) ||
        memcmp(c+0xe3,"\x4d\x8b\x66\x38\xc4\xc1\x7a\x10\x86\xb0\0\0\0"
                      "\x41\x8a\x8e\xb4\0\0\0",20) ||
        memcmp(c+0x12d,"\x41\x80\xbe\x80\0\0\0\0\x75\x68\xc4\xc1\x7a\x10\x86\xc8\0\0\0",19) ||
        memcmp(c+0x16c,"\x41\x8b\x46\x5c",4) ||
        memcmp(image+0xecf123-shift,"\x41\x8b\x44\x24\x54\x41\x89\x84\x24\xb0\0\0\0"
               "\x41\x8a\x44\x24\x58\x41\x88\x84\x24\xb4\0\0\0",26)) return NULL;
    return getter;
}

static inline float track_path_f32(const unsigned char *p) {
    float value;
    memcpy(&value,p,sizeof value);
    return value;
}

/* The caller supplies the checked, currently dispatching CSplineController
 * and its live mover arguments. Never follow the controller's path handle,
 * retain pointers, or query virtual memory per frame. shared_seconds is
 * elapsed race time at the END of this update. Always let the original
 * mover advance distance, handle wrap and notify crossed segments once. */
static inline float track_path_step(unsigned char *controller, void *mover, void *spline,
                                    float *distance, unsigned char *reverse, int end_mode,
                                    float dt, double shared_seconds, void *expected_mover_type) {
    const unsigned char *c=controller, *m=(const unsigned char *)mover;
    if (!expected_mover_type || (uintptr_t)c<0x10000 || (uintptr_t)m<0x10000 ||
        (uintptr_t)spline<0x10000 || end_mode!=1 ||
        !(dt>0.f && dt<=.1f) || !(shared_seconds>=0. && shared_seconds<=86400.) ||
        (const unsigned char *)distance!=c+176 || reverse!=c+180) return dt;
    void *owned,*method;
    const unsigned char *vt;
    memcpy(&owned,c+56,sizeof owned);
    if (owned!=mover) return dt;
    memcpy(&vt,m,sizeof vt);
    if ((uintptr_t)vt<0x10000) return dt;
    memcpy(&method,vt,sizeof method);
    if (method!=expected_mover_type) return dt;
    int32_t state,mode;
    memcpy(&state,c+24,sizeof state);
    memcpy(&mode,c+92,sizeof mode);
    if (state!=0 || c[12]!=1 || mode!=1 || c[88]>1 || c[180]!=c[88] ||
        c[128] || track_path_f32(c+200)!=0.f || c[208] || c[224] ||
        c[240] || c[241] || c[242] || c[243] || c[244] ||
        track_path_f32(m+12)!=0.f || m[16]!=1 ||
        track_path_f32(m+28)!=1.f || track_path_f32(m+32)!=0.f) return dt;

    const float speed=track_path_f32(m+24);
    const float length=track_path_f32((const unsigned char *)spline+104);
    const float start=track_path_f32(c+84), current=track_path_f32(c+176);
    if (!(speed>0.f && isfinite(speed) && speed==track_path_f32(m+36)) ||
        !(length>0.f && isfinite(length) && start>=0.f && start<=length &&
          current>=0.f && current<=length)) return dt;
    const double period=(double)length/speed;
    if (period<4.*dt) return dt;

    /* Shortest signed error around the loop, expressed in seconds. Slew
     * toward the shared clock without a jump, extra ticks or reverse steps.
     * Rate and smoothing are time-based so 30 and 144 Hz converge alike. */
    const double walked=c[88] ? (double)start-current : (double)current-start;
    double error=shared_seconds-dt-walked/speed;
    error-=period*floor(error/period+.5);
    const double rate=error*8.;
    return (float)(dt*(1.+(rate<-.125 ? -.125 : rate>.125 ? .125 : rate)));
}

#endif
