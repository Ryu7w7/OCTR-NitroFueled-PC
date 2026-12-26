#pragma once
#include <stdint.h>
#include <stdatomic.h>
void blower_exhaust(void *entity,int state);
void blower_publish(void *kart,float kmh,int gas,int pad,int drift,int hiss);
void blower_end(void);
void blower_render(float *stereo, unsigned frames);
float blower_fx(void);   /* the effects' volume in the game's options, 0..1 (the game's thread) */
