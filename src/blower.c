#include "blower.h"
#ifdef FLEET
#include "fleet.h"
#define MOTOR_NAME "Kart"
static const char *labels[]={"KartOtl Outlaw B","KartRgt Blackout A","KartRnn " RONIN};
#define RPM maps[m.engine]
#define BED_COUNT 14
#elif defined(PHANTOM_GT)
#include "Revenant-GT/rpm.h"
#define MOTOR_NAME "Phantom GT"
#define MOTOR_ACTIVE "KartRgt active, local twin turbine D"
#else
#include "rpm.h"
#define MOTOR_NAME "Outlaw"
#define MOTOR_ACTIVE "KartOtl active, local V8 blower B"
#endif
#include <math.h>
#include <stdio.h>
#include <string.h>
#ifndef BED_COUNT
#define BED_COUNT (sizeof(RPM)/sizeof(int))
#endif
enum { N=96000, BEDS=BED_COUNT, PAD=BEDS, DRIFT, IGNITE, JET, HISS, BLUE_HISS };
extern const int16_t blower_bank[][N][2];
static atomic_uint_fast64_t command;
static atomic_uintptr_t selected;
static atomic_int nozzle;
static unsigned serial,pads,drifts,hisses;
static int last_fire,hold;

/* The menu loads VolGrp_SFX through this getter. Its group index is 0,
 * distinct from the global option enum. Read it on the game thread only.
 * The stereo callback receives a scalar and never touches the game image. */
typedef float __attribute__((sysv_abi)) fx_reader(int group);
extern unsigned char *rr_game(size_t offset);
static fx_reader *game_fx;
static int fx_checked;
static atomic_uint fx_q16;
static fx_reader *resolve_fx(const unsigned char *base) {
    if(!base)return NULL;
    static const unsigned char head[]={0x55,0x48,0x89,0xe5,0x41,0x56,0x53,0x48,0x83,0xec,0x20};
    /* USA/EU 1.21. Verify the group switch and its first string reference
     * before using the same function as the stock volume slider. */
    for(size_t shift=0;shift<=16;shift+=16){
        const unsigned char *p=base+0xb52d20-shift;
        if(memcmp(p,head,sizeof head) || memcmp(p+0x12,"\x83\xff\x03",3) ||
           memcmp(p+0x20,"\x48\x8d\x0d",3) || memcmp(p+0x3f,"\x48\x8d\x35",3))continue;
        int32_t rel,first;
        memcpy(&rel,p+0x23,4);
        int64_t table=(int64_t)(p-base)+0x27+rel;
        if(table<0 || table>0x233c078-16)continue;
        memcpy(&first,base+table,4);
        if(table+first!=(int64_t)(p-base)+0x30)continue;
        memcpy(&rel,p+0x42,4);
        int64_t name=(int64_t)(p-base)+0x46+rel;
        if(name>=0 && name<=0x233c078-11 && !memcmp(base+name,"VolGrp_SFX",11))
            return (fx_reader *)p;
    }
    return NULL;
}
static void read_fx(void) {
    if(!fx_checked){
        game_fx=resolve_fx(rr_game(0));
        fx_checked=1;
        puts(game_fx ? "Kart audio: FX mix 1 linked to VolGrp_SFX" :
                       "Kart audio: FX mix 1 unavailable, custom layer muted");
    }
    float v=game_fx ? game_fx(0) : 0.f;
    if(!isfinite(v) || v<=0)v=0;
    if(v>1)v=1;
    unsigned gain=(unsigned)(65536.f*v+.5f);
    if(atomic_load_explicit(&fx_q16,memory_order_relaxed)!=gain){
        atomic_store_explicit(&fx_q16,gain,memory_order_relaxed);
        printf("Kart audio: FX %.1f%%\n",100.f*v);
    }
}
float blower_fx(void){ read_fx(); return atomic_load_explicit(&fx_q16,memory_order_relaxed)/65536.f; }
void blower_exhaust(void *entity,int state){
    if(entity && (uintptr_t)entity==atomic_load_explicit(&selected,memory_order_relaxed))
        atomic_store(&nozzle,state);
}
void blower_end(void){
    atomic_store(&command,0);
    atomic_store(&selected,0);
    atomic_store(&nozzle,0);
    hold=last_fire=0;
}
void blower_publish(void *kart,float kmh,int gas,int pad,int drift,int hiss){
    int countdown=(gas>>1)&1;
#ifdef FLEET
    unsigned engine=(unsigned)gas>>2;
    if(engine>=sizeof(maps)/sizeof(maps[0])){blower_end();return;}
#endif
    gas&=1;
    read_fx();
    if((uintptr_t)kart!=atomic_load(&selected)){
        blower_end();
        atomic_store(&selected,(uintptr_t)kart);
#ifdef FLEET
        printf("Kart audio: %s active\n",labels[engine]);
#else
        puts(MOTOR_NAME " audio: " MOTOR_ACTIVE);
#endif
    }
    uint64_t prev=atomic_load(&command);
    if(countdown && (!(prev&32768) || ((prev>>16)&1)!=gas))
        printf("Kart audio: start line throttle=%d\n",gas);
    if(!countdown && (prev&32768))puts("Kart audio: GO, speed tracking");
    int code=atomic_load(&nozzle);
    if(code==10 || code==11)hold=6;
    else if(code==8||code==9)hold=0;
    else if(hold)hold--;
    int blue=hold>0;
    if(pad || drift || hiss || last_fire!=blue)
        printf(MOTOR_NAME " audio: %.1f km/h pad=%d drift=%d blue=%d exhaust=%d injection=%d\n",kmh,pad,drift,blue,code,hiss);
    last_fire=blue;
    if(pad)pads++;
    if(drift)drifts++;
    if(hiss)hisses++;
    uint64_t v=(unsigned)(fminf(fmaxf(kmh,0),300)*100);
    v|=(uint64_t)(!!gas)<<16 | (uint64_t)blue<<17;
    v|=(uint64_t)(hisses&63)<<18;
    v|=(uint64_t)(pads&255)<<24 | (uint64_t)(drifts&255)<<32;
    v|=(uint64_t)countdown<<15;
    v|=(uint64_t)(++serial&0x3fffff)<<40;
#ifdef FLEET
    v|=(uint64_t)engine<<62;
#endif
    atomic_store(&command,v);
}

typedef struct {
    uint64_t cmd;
    unsigned stale;
    float rpm,throttle,blue,volume,charge,target,whine;
    double turns,jet,distance;
    float sustained;
    int hiss,valve;
    float pos[4],step[3];
    unsigned chain,age;
    int gear,engine;
    float free_rev,spool,release;
    float fx,fx_target,fx_step;
    int fx_left;
    int vent;
#ifdef PHANTOM_GT
    float fast,slow;
    double turbineA,turbineB;
#endif
} Mixer;
static Mixer m;
/* The last consumed packet outlives the voices it started. When a paused
 * race resumes, the same blue tier is a continuation, not a new boost. */
static uint64_t consumed;
static float clip01(float a){return fmaxf(0,fminf(1,a));}
static void strike(int i,float rate){m.pos[i]=0;m.step[i]=rate;}
static float sample_bank(int bank,double phase,int ch){
    bank+=m.engine*(BLUE_HISS+1);
    int k=(int)phase;
    float f=(float)(phase-k);
    int n=k==N-1?0:k+1;
    float a=blower_bank[bank][k][ch];
    return (a+(blower_bank[bank][n][ch]-a)*f)/32768.f;
}
static double phase_of(int bank){
    double cycles=m.turns*30/RPM[bank];
    return (cycles-floor(cycles))*N;
}
static void controls(uint64_t data,uint64_t prior){
    if(!data)return;
    int profile=(int)(data>>62);
    if(profile!=m.engine){memset(&m,0,sizeof m);m.engine=profile;prior=0;}
    if(!m.cmd){
        m.rpm=RPM[0];
        for(int i=0;i<3;i++)m.pos[i]=N;
        m.age=96000;
        m.hiss=N;
        m.valve=HISS;
    }
    float v=(data&32767)/100.f;
    int blue=(int)((data>>17)&1);
    if(m.cmd && ((m.cmd^data)&(255ull<<24))){
        strike(0,1);m.charge=1;
    }
    if(m.cmd && ((m.cmd^data)&(255ull<<32))){
        m.chain=m.age<57600?(m.chain+1)%3:0;
        m.age=0;
        strike(1,1.f+.078f*m.chain);
        m.charge=.80f;
    }
    if(blue && !(prior&(1ull<<17))){
        strike(2,1);
        if(m.hiss>=9600)m.hiss=0;
        m.valve=BLUE_HISS;
    }else if(m.cmd && ((m.cmd^data)&(63ull<<18))){
        m.hiss=0;
        m.valve=HISS;
    }
    if(v>69)m.gear=1;
    if(v<58)m.gear=0;
    int gas=(int)((data>>16)&1);
#ifdef PHANTOM_GT
    float target=m.gear ? 4420+24*(v-65) : 1020+83*v;
    if(gas)target+=540+490*clip01((35-v)/35);
    if(blue)target=fmaxf(target+510,7530+16*(v-120));
    m.target=fminf(8670,fmaxf(1020,target));
#else
    float target=m.gear ? 4200+21*(v-65) : 960+76*v;
    if(gas)target+=550+400*clip01((35-v)/35);
    if(blue)target=fmaxf(target+650,7480+13*(v-120));
    m.target=fminf(8900,fmaxf(960,target));
#endif
#ifdef FLEET
    if(m.engine){
        float fraction=clip01((m.target-960)/8400);
        m.target=RPM[0]+fraction*(RPM[BEDS-1]-RPM[0]);
    }
    if(m.engine && m.cmd && (m.cmd&65536) && !gas && m.spool>.26f){
        m.release=m.spool;m.vent=0;
    }
#endif
    if(data&32768)m.target=gas?RPM[BEDS-1]*.907f:RPM[0];
    m.cmd=data;
    m.stale=0;
}
/* Only called by the primary mix port. No allocation, file access or gameplay reads. */
void blower_render(float *stereo,unsigned frames){
    uint64_t data=atomic_load(&command);
    if(data!=consumed){
        if(data)controls(data,consumed);
        consumed=data;
    }
    if(!m.cmd){memset(stereo,0,frames*2*sizeof(float));return;}
    /* The native engine is still in the original mix. Leave room for it,
     * music and dialogue. Match the three loops by weighted driving level. */
    static const float trim[]={.15849f,.17179f,.21135f};
    const float fx=atomic_load_explicit(&fx_q16,memory_order_relaxed)/65536.f;
    if(m.fx_target!=fx){
        m.fx_target=fx;
        m.fx_left=240; /* 5 ms at 48 kHz, including an exact zero endpoint */
        m.fx_step=(fx-m.fx)/240.f;
    }
    m.stale+=frames;
    int active=data && m.stale<12000;
    const int gas=(int)((m.cmd>>16)&1),blue=(int)((m.cmd>>17)&1);
    const int grid_active=(m.cmd&32768)!=0;
    for(unsigned i=0;i<frames;i++){
        m.age++;
        m.volume+=(active-m.volume)*(active?.00060f:.00092f);
        m.throttle+=(gas-m.throttle)*.00039f;
        m.blue+=(blue-m.blue)*.00030f;
        float want=fminf(RPM[BEDS-1]-30,m.target+m.charge*830);
        m.free_rev+=((grid_active && gas)-m.free_rev)*.00042f;
        if(grid_active && gas)want+=.011f*want*sinf((float)m.turns*.41f);
        m.rpm+=(want-m.rpm)*(grid_active?(gas?.000133f:.000099f):(want>m.rpm?.000255f:.000165f));
        m.charge*=.999879f;
        m.turns+=m.rpm/2880000.;
        int a=0;while(a<BEDS-2&&m.rpm>RPM[a+1])a++;
        float f=clip01((m.rpm-RPM[a])/(RPM[a+1]-RPM[a]));
        float wa=sqrtf(1-f),wb=sqrtf(f);
        double pa=phase_of(a),pb=phase_of(a+1);
        float load=m.throttle;
#ifdef PHANTOM_GT
        float norm=clip01((m.rpm-1020)/7890);
        float level=.228f+.227f*load+.107f*norm;
        m.distance+=1./48000.;
        float swell=.57f+.27f*sinf((float)m.distance*2.33f)+.16f*sinf((float)m.distance*5.09f);
        /* Each rotor carries its own inertia through lift and shifts. */
        m.fast+=(norm-m.fast)*.0001984f;
        m.slow+=(norm-m.slow)*.0001499f;
        m.turbineA+=(96+372*m.fast+23*load+12*m.charge+1.5f*swell)*6.283185307179586/48000.;
        m.turbineB+=(96.8+374*m.slow+22*load+9*m.charge-1.3f*swell)*6.283185307179586/48000.;
        if(m.turbineA>=12.56637061436)m.turbineA-=12.56637061436;
        if(m.turbineB>=12.56637061436)m.turbineB-=12.56637061436;
        float x=(float)m.turbineA,z=(float)m.turbineB;
        float air=.2f+.45f*m.fast+.35f*load;
        float core=sinf(x+.48f*sinf(.5f*z))+.38f*sinf(2*x)+.19f*sinf(3*x+.25f*sinf(z));
        float blower=air*(.045f*core+.028f*sinf(.5f*z)+.027f*sinf(z));
        float width=air*(.012f*sinf(1.5f*z)-.009f*sinf(1.5f*x));
        m.sustained+=(m.blue-m.sustained)*(blue?.000014f:.00023f);
        float tip=m.blue*m.sustained*(.013f*sinf(.5f*x)+.010f*sinf(1.5f*z)
                   +.006f*swell*sinf(2.5f*x+.4f*sinf(z)));
#else
        float norm=(m.rpm-RPM[0])/(RPM[BEDS-1]-RPM[0]);
        float level=.245f+.25f*load+.12f*norm;
        if(!m.engine)m.whine+=m.rpm*(6.283185307f*10.45f/2880000.f);
        if(m.whine>6.283185307f)m.whine-=6.283185307f;
        m.sustained+=(m.blue-m.sustained)*(blue?.000013f:.00023f);
        float blower=(sinf(m.whine)+.26f*sinf(2*m.whine))*(.001f+norm*norm*(.006f+.024f*load-.009f*m.sustained));
        m.distance+=1./48000.;
        float swell=.58f+.24f*sinf((float)m.distance*2.53f)+.18f*sinf((float)m.distance*4.93f);
        m.jet+=(126.f+.022f*m.rpm+4.f*swell+9.f*m.charge)*6.283185307/48000.;
        if(m.jet>=12.566370614)m.jet-=12.566370614;
        float phase=(float)m.jet;
        float whistle=(.0012f+.0024f*swell)*sinf(8.5f*phase+.44f*sinf(phase));
        float tip=m.blue*m.sustained*(whistle+.011f*sinf(.5f*phase)+.012f*sinf(phase)
              +swell*(.009f*sinf(1.5f*phase)+.004f*sinf(3.f*phase)));
#ifdef FLEET
        if(m.engine)m.spool+=(.7f*norm+.3f*load-m.spool)*.000154f;
        if(m.engine==1){
            m.whine+=(340+1530*m.spool)*6.283185307f/48000;
            if(m.whine>=6.283185307f)m.whine-=6.283185307f;
            blower=.014f*m.spool*m.spool*sinf(m.whine);
            tip=m.blue*m.sustained*(.012f*sinf(phase)+.006f*sinf(2.5f*phase)+.006f*swell*sinf(1.5f*phase));
        }else if(m.engine==2){
            blower=0;
            tip=m.blue*m.sustained*(.013f*sinf(phase)+.009f*sinf(1.5f*phase+.3f*swell)+.004f*sinf(3.5f*phase));
        }
#endif
#endif
        if(m.fx_left){
            --m.fx_left;
            m.fx=m.fx_left ? m.fx+m.fx_step : m.fx_target;
        }
        level*=1+.10f*m.free_rev;
        for(int c=0;c<2;c++){
            float motor=wa*sample_bank(a,pa,c)+wb*sample_bank(a+1,pb,c);
            float space=1-.22f*clip01(m.hiss/1200.f)*clip01((23500-m.hiss)/14000.f);
            float y=space*(motor*level+blower+tip+(.24f+.112f*swell)*m.blue*sample_bank(JET,m.pos[3],c));
            float effects=0;
#ifdef FLEET
            if(m.release>0 && m.vent<N){
                int offset=(int)(sizeof(maps)/sizeof(maps[0]))*20+m.engine-1;
                effects+=.63f*m.release*blower_bank[offset][m.vent][c]/32768.f;
            }
#endif
#ifdef PHANTOM_GT
            y+=c?-width:width;
#endif
            if(m.hiss<N)effects+=.76f*sample_bank(m.valve,m.hiss,c);
            if(m.pos[0]<N)effects+=.67f*sample_bank(PAD,m.pos[0],c);
            if(m.pos[1]<N)effects+=(.73f+.05f*m.chain)*sample_bank(DRIFT,m.pos[1],c);
            if(m.pos[2]<N)effects+=.62f*sample_bank(IGNITE,m.pos[2],c);
            /* Keep advancing all voices while muted, so unmuting cannot
             * retrigger a drift, blow-off or blue-fire ignition. */
            stereo[2*i+c]=(y*trim[m.engine]+effects*.123f)*m.volume*m.fx;
        }
        for(int j=0;j<3;j++)if(m.pos[j]<N)m.pos[j]+=m.step[j];
        if(m.vent<N)m.vent++;
        if(m.hiss<N)m.hiss++;
        m.pos[3]+=.66f+.42f*norm+.09f*swell;
        if(m.pos[3]>=N)m.pos[3]-=N;
    }
    if(!active && m.volume<.0001f)memset(&m,0,sizeof m);
}
