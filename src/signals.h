#pragma once
#include "blower.h"
#include "runtime_replay.h"
#include <math.h>

struct BoostGate {
    unsigned flags,slide,res;
    int contact,pad_wait,drift_wait,perfect,finished;
    void *kart;
};
static struct BoostGate bg;
static int grid,voice;
static void capture_outlaw(void *kart,const struct rr_sample *s,int contact,int perfect){
    if(bg.kart!=kart)bg=(struct BoostGate){.kart=kart};
    if(bg.finished)return;
    if(s->flags&RS_FINISHED){
        bg.finished=1;
        blower_end();
        puts("Kart audio: local finish, clearing all boost voices");
        return;
    }
    if(bg.pad_wait)bg.pad_wait--;
    if(bg.drift_wait)bg.drift_wait--;
    int pad=!!(s->flags&RS_PAD_BOOST);
    int drift=!!(s->flags&RS_DRIFT_BOOST);
    int touched=pad&&(!(bg.flags&RS_PAD_BOOST)||(contact&&!bg.contact));
    int added=s->reserves>bg.res+3;
    int reset=(unsigned)(s->slide_timer+120)<bg.slide;
    int burst=drift && (!(bg.flags&RS_DRIFT_BOOST) ||
        (added && (reset || s->slide_timer<100) &&
        ((s->flags|bg.flags)&RS_DRIFTING)));
    int awarded=perfect>0 && perfect-1==bg.perfect;
    int hiss=awarded && perfect%3==0;
    int edge=touched&&!bg.pad_wait, snap=(burst||awarded)&&!bg.drift_wait;
    if(edge)bg.pad_wait=14;
    if(snap)bg.drift_wait=15;
    float speed=hypotf(s->velocity[0],s->velocity[1])*(.036f/RR_VELOCITY);
    int gas=grid ? !!(s->buttons&0x10) : !!(s->ghost_bits&0x100);
    blower_publish(kart,speed,gas|(grid<<1)|(voice<<2),edge,snap,hiss);
    bg.perfect=perfect;
    bg.flags=s->flags;bg.res=s->reserves;bg.slide=s->slide_timer;bg.contact=contact;
}
