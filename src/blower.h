#pragma once
#include <stdint.h>
#include <stdatomic.h>
void blower_exhaust(void *entity,int state);
void blower_publish(void *kart,float kmh,int gas,int pad,int drift,int hiss);
void blower_end(void);
void blower_render(float *stereo, unsigned frames);
