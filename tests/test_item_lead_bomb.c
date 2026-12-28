/* No game/network. Exercise the actual remote bomb rendering path.
 * gcc -std=gnu11 -pthread -O2 -fwhole-program -ffunction-sections
 * -fdata-sections -Isrc tests/test_item_lead_bomb.c -Wl,--gc-sections -lm */
#include <assert.h>
#include "../src/runtime_item_lead.c"
typedef unsigned char Block[512];
static _Alignas(16) Block entity,component,model,kart,racer,player,table,gens;
static uint16_t generation[2];
static void *slots[2];
static int replay,ms,duplicate,missing;
void *rr_ptr(size_t offset) { return offset==D_ENTITY_TABLE ? table : NULL; }
void *rr_handle_object(void **slot) { return *slot; }
void *rr_racer_of(void *k) { return k==kart ? racer : NULL; }
void *rr_component(void *e,int meta) { assert(meta==0x2acf5d8); return e==entity&&!missing ? model : NULL; }
int runtime_replay_playing(void) { return replay; }
int runtime_net_ping_view(PingPeer *out,int max) {
    assert(max>=3);
    out[0]=(PingPeer){"unrelated",390};
    out[1]=(PingPeer){"Player",ms};
    out[2]=(PingPeer){"player",100};
    return duplicate ? 3 : 2;
}
static void setup(void) {
    memset(items,0,sizeof items);
    memset(entity,0,sizeof entity);
    memset(model,0,sizeof model);
    memset(component,0,sizeof component);
    generation[1]=0x8001;
    slots[1]=entity;
    RR_AT(table,0x20,void **)=slots;
    RR_AT(table,0x28,void *)=gens;
    RR_AT(gens,0xc,int)=2;
    RR_AT(gens,0x20,uint16_t *)=generation;
    RR_AT(component,0x18,void *)=entity;
    RR_AT(component,0x28,void *)=kart;
    RR_AT(component,0x8c,float)=4000;
    RR_AT(racer,0x10,void *)=player;
    RR_AT(player,0x68,const char *)="Player";
    RR_AT(entity,0xa8,void *)=model;
    RR_AT(model,0x18,void *)=entity;
    RR_AT(model,0xc8,float)=7;
    model[0xd5]=1;
    ms=80;
    replay=missing=duplicate=0;
    cfg.fixed_ms=-1;
    bomb_view_racing=1;
}
static float step(float x,double now) {
    RR_AT(entity,0x20,float)=x;
    Block before,physics;
    memcpy(before,entity,sizeof before);
    memcpy(physics,component,sizeof physics);
    bomb_view(component,now);
    assert(!memcmp(before,entity,sizeof before));
    assert(!memcmp(physics,component,sizeof physics));
    assert(!RR_AT(model,0xcc,float) && !RR_AT(model,0xd0,float));
    return RR_AT(model,0xc8,float)-7;
}
static float run(int hz,float speed) {
    float d=0;
    for(int i=0;i<=hz;i++) d=step(speed*i/hz,(double)i/hz);
    return d;
}
static unsigned char *image;
unsigned char *rr_game(size_t off) { return image+off; }
int main(int argc,char **argv) {
    if (argc==2) {
        FILE *f=fopen(argv[1],"rb");
        image=malloc(0x1000000);
        assert(image && f && !fseek(f,0x4000,SEEK_SET));
        assert(fread(image,1,0x1000000,f)==0x1000000);
        fclose(f);
        assert(bomb_layout(0));
        image[0xe00fb6]^=1;
        assert(!bomb_layout(0));
        free(image);
    }
    const int rates[]={30,60,90,120,144,240};
    for(unsigned i=0;i<sizeof rates/sizeof *rates;++i) {
        setup();
        float lead=run(rates[i],4000);
        assert(fabsf(lead-4000.f*(.04f+1.f/60))<.1f);
        assert(fabsf(step(4000,1)-lead)<.1f); /* no accumulation */
        assert(step(4000,1.11)==0); /* no stale flight */
        setup();
        RR_AT(component,0x8c,float)=-4000;
        assert(fabsf(run(rates[i],-4000)+lead)<.1f);
    }
    setup(); ms=800; assert(fabsf(run(60,6000)-400)<.1f);
    assert(step(5950,1.016)==0); /* bounce */
    for(int i=1;i<=12;++i) step(5950-i*60.f,1.016+i/60.);
    assert(RR_AT(model,0xc8,float)<7);
    assert(step(30000,1.24)==0); /* teleport */
    assert(step(NAN,1.25)==0);
    setup(); cfg.bombs=0; assert(!run(60,4000)); cfg.bombs=1;
    setup(); ms=-1; assert(!run(60,4000));
    setup(); duplicate=1; assert(!run(60,4000));
    setup(); model[0xd4]=1; assert(!run(60,4000));
    setup(); model[0xd5]=0; assert(!run(60,4000));
    setup(); entity[0x3b]=1; assert(!run(60,4000));
    setup(); replay=1; assert(!run(60,4000));
    setup(); bomb_view_racing=0; assert(!run(60,4000));
    setup(); missing=1; assert(!run(60,4000));
    setup(); generation[1]=0; assert(!run(60,4000));
    setup(); cfg.fixed_ms=0; assert(!run(60,4000));
    setup(); assert(run(60,4000)>0);
    RR_AT(kart,0x20,float)=4400;
    bomb_compare_hit(0,kart,0,1);
    bomb_compare_hit(0,kart,1,1);
    assert(bomb_damage[0].exploding && RR_AT(kart,0x20,float)==4400);
    bomb_restore(items); assert(RR_AT(model,0xc8,float)==7);
    assert(step(4070,1.017)>0);
    RR_AT(model,0xc8,float)=29; /* changed by engine */
    bomb_restore(items); assert(RR_AT(model,0xc8,float)==29);
    assert(step(4140,1.034)>22);
    ++generation[1];
    float newer=RR_AT(model,0xc8,float);
    bomb_restore(items); assert(RR_AT(model,0xc8,float)==newer);
    RR_AT(model,0xc8,float)=7;
    assert(step(4200,1.05)==0 && items[0].samples==1);
    /* Delayed owner and uneven 30 Hz snapshots on a 120 Hz display. */
    setup(); RR_AT(component,0x28,void *)=NULL;
    assert(!run(120,4000));
    RR_AT(component,0x28,void *)=kart;
    for(int i=0;i<=120;i++) step(4000+4000.f*(i/4)/30.,1+i/120.);
    assert(RR_AT(model,0xc8,float)>7 && items[0].farthest<=400.01f);
    puts("PASS render offset, 30-240 Hz, stale/rollback, generation, bounce, lag and authority");
}
