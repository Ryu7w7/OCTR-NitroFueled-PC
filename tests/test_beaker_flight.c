/* Offline 1.21 fixture. Optional argument is the original US eboot.elf.
 * The installer writes an ordinary heap buffer. No game code is executed. */
#include <assert.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#define ABI __attribute__((sysv_abi))

static int active=1, replay, writes;
static void *expired;
static int runtime_replay_race_active(void) { return active; }
int runtime_replay_playing(void) { return replay; }
static void *pointer_at(const void *ptr,size_t off) {
    void *value;
    memcpy(&value,(const unsigned char *)ptr+off,sizeof value);
    return value;
}
static void store(void *ptr,size_t off,void *value) {
    memcpy((unsigned char *)ptr+off,&value,sizeof value);
}
static void number(void *ptr,size_t off,int32_t value) {
    memcpy((unsigned char *)ptr+off,&value,sizeof value);
}
static unsigned char *handle_object(void **slot) {
    void *v=pointer_at(slot,0);
    return v==expired ? NULL : v;
}
static void make_handle(void **slot,void *object) { store(slot,0,object); }
static int write_code(void *dst,const void *src,size_t size) {
    ++writes;
    memcpy(dst,src,size);
    return 1;
}
static void jump_to(unsigned char *dst,const void *to) {
    memcpy(dst,"\xff\x25\0\0\0\0",6);
    memcpy(dst+6,&to,sizeof to);
}
#include "runtime_recovery_effects.h"

typedef unsigned char Block[256];
typedef struct {
    Block entity, component, data, owner;
    unsigned activated, sent;
    int native_ok, retry_ok, unrelated;
} Bottle;
static Bottle bottles[FLIGHT_MAX+1];
static Block meta, message, effect, timer;
static unsigned created, released, sends;
static int no_message;

static Bottle *lookup(void *actor) {
    for (unsigned i=0;i<sizeof bottles/sizeof *bottles;++i)
        if (bottles[i].entity==actor) return bottles+i;
    abort();
}
static void *ABI component(void *actor,void *type,int unused) {
    assert(type==meta && !unused);
    return lookup(actor)->component;
}
static void ABI spawn(void *actor,void *other,void *def,void *params,void **out) {
    assert(actor && !other && !params);
    *out=def;
}
/* Go through the actual graph observer, including null native outputs. */
static void visual(Bottle *b,int success) {
    Block accessor[3]={{0}}, fields[3]={{0}}, args={0};
    void *pins[]={accessor[0],NULL,accessor[1],NULL,accessor[2]}, *result=NULL;
    const char *definition=b->data[0x10] ? "Vfx_Effect_id_1dvys8is" : "Vfx_Effect_id_kl1gx8n1";
    for (int i=1;i<=2;i++) {
        store(accessor[i],0,recovery.image+(i==1 ? 0x24c26c0 : 0x24c2560));
        store(accessor[i],0x10,fields[i]);
        store(fields[i],0,recovery.image+0x27e2fd8);
    }
    store(fields[1],0x28,(void *)(b->unrelated ? "Vfx_Effect_id_9pymtuot" : definition));
    store(fields[2],0x28,"Vfx_Spawned_Effect_id_u4j93s38");
    store(args,0x10,pins);
    recovery_vfx_spawn(b->entity,NULL,success ? effect : NULL,NULL,&result,args);
    assert(result==(success ? effect : NULL) && !recovery_cloud_count);
}
static void ABI activate(void *c) {
    Bottle *b=lookup(pointer_at(c,0x18));
    ++b->activated;
    if (!handle_object((void **)(b->component+0x28))) return;
    b->component[0x38]=1;
    store(c,0x70,timer);
    visual(b,b->native_ok);
}
static void *ABI create(void *pool) {
    (void)pool;
    if (no_message) return NULL;
    assert(created==released);
    ++created;
    memset(message,0,sizeof message);
    return message;
}
static void ABI send_visual(void *msg,void *recipient,void *source) {
    Bottle *b=lookup(recipient);
    assert(msg==message && source==recipient && created==released+1);
    assert(message[0x40]==b->data[0x10]);
    assert(pointer_at(msg,0x38)==handle_object((void **)(b->component+0x28)));
    assert(b->data[0x5c] && recovery_i32(b->component,0xc0)==3);
    assert(active && !replay && !(b->entity[0x3b]&1));
    ++sends;
    ++b->sent;
    visual(b,b->retry_ok);
}
static void ABI release(void *msg) {
    assert(msg==message && created==released+1);
    ++released;
}
static Bottle *setup(unsigned i,int red,int owned) {
    Bottle *b=bottles+i;
    memset(b,0,sizeof *b);
    b->data[0x10]=(unsigned char)red;
    b->data[0x5c]=1;
    store(b->component,0x10,b->data);
    store(b->component,0x18,b->entity);
    store(b->component,0x28,owned ? b->owner : NULL);
    number(b->component,0x34,3);
    number(b->component,0xc0,3);
    b->native_ok=b->retry_ok=1;
    return b;
}
static void finish(void) {
    active=0;
    recovery_tick();
    assert(!flight_count && !flight_stats.starts && created==released && sends==released);
    for (int i=0;i<FLIGHT_MAX;++i) assert(!flights[i].actor);
    active=1;
    expired=NULL;
    replay=no_message=0;
}
static void test_airborne(void) {
    for (int red=0;red<2;red++) {
        /* The first two started before netSetOwner. Only one gets an owner
         * before its first thrown-state update. Both need a bottle. */
        for (int i=0;i<6;i++) {
            Bottle *b=setup(i,red,i>=2);
            b->native_ok=(i==2);
            b->retry_ok=(i!=4);
            b->unrelated=(i==5);
            if (i<2) number(b->component,0xc0,i);
            flight_start(b->component);
        }
        recovery_tick();
        assert(!bottles[0].sent && !bottles[1].sent);
        store(bottles[1].component,0x28,bottles[1].owner);
        for (int i=0;i<2;i++) number(bottles[i].component,0xc0,3);
        Bottle snapshot[6];
        memcpy(snapshot,bottles,sizeof snapshot);
        for (int i=0;i<12;i++) recovery_tick();
        for (int i=0;i<6;i++) {
            Bottle *b=bottles+i;
            assert(b->activated==1 && b->sent==(unsigned)(i!=2 && i!=5));
            /* Keep the gameplay state, positions and owner byte-identical. */
            assert(!memcmp(b->entity,snapshot[i].entity,sizeof b->entity));
            assert(!memcmp(b->component,snapshot[i].component,sizeof b->component));
            assert(!memcmp(b->data,snapshot[i].data,sizeof b->data));
        }
        assert(flight_stats.airborne==6 && !flight_stats.moving);
        for(int i=0;i<6;++i) number(bottles[i].entity,0x20,100+i);
        recovery_tick();
        assert(flight_stats.moving==6);
        assert(flight_stats.native==1 && flight_stats.retry==4 && flight_stats.recovered==3);
        finish();
    }
    puts("PASS green and red, absent and late owners, successful/failed visual, one retry, unchanged gameplay");
}
static void test_guards(void) {
    unsigned before=sends;
    for (int i=0;i<14;i++) {
        Bottle *b=setup(i,i%2,0);
        if (i<=4) number(b->component,0xc0,(int[]){2,4,5,6,99}[i]);
        if (i==5) b->entity[0x3b]=1;
        if (i==6) b->data[0x5c]=0;
        flight_start(b->component);
        if (i==7) b->entity[0x3b]=1; /* promoted to authority */
        if (i==8) expired=b->entity;
        if (i==9) store(b->component,0x18,bottles[0].entity);
        if (i==10) number(b->component,0x34,4);
        if (i==11) store(b->component,0x70,timer); /* late native init */
        if (i==12) visual(b,1); /* a queued launch completes just before retry */
        if (i==13) { visual(b,0); visual(b,1); } /* native recovery wins too */
    }
    for (int j=0;j<4;j++) recovery_tick();
    assert(sends==before);
    for (int i=0;i<14;i++) assert(bottles[i].activated==1);
    finish();
    replay=1;
    flight_start(setup(0,1,0)->component);
    recovery_tick();
    assert(!flight_count && !flight_stats.starts);
    replay=0;
    flight_start(setup(0,1,0)->component);
    replay=1;
    recovery_tick();
    assert(!flight_count);
    replay=0;
    no_message=1;
    flight_start(setup(0,0,0)->component);
    recovery_tick();
    finish();
    flight_start(setup(0,0,0)->component);
    finish(); /* race changed before the first tick */
    recovery_tick();
    assert(sends==before);
    puts("PASS landed, dropped, removed, local, replay, authority change, expired handle, failed allocation and reset");
}
static void test_capacity(void) {
    for (int i=0;i<=FLIGHT_MAX;++i) {
        Bottle *b=setup(i,i%2,0);
        number(b->component,0xc0,1);
        flight_start(b->component);
        assert(b->activated==1);
    }
    assert(flight_count>0 && flight_count<=FLIGHT_MAX);
    finish();
    Bottle *b=setup(0,1,0);
    flight_start(b->component);
    recovery_tick();
    assert(b->sent==1);
    finish();
    puts("PASS bounded tracking, native activation at capacity and next-race reuse");
}
static void test_elf(const char *path) {
    unsigned char *im=recovery.image, bridge[448]={0};
    FILE *file=fopen(path,"rb");
    assert(file && !fseek(file,0x4000,SEEK_SET));
    assert(fread(im,1,0x14a0000,file)==0x14a0000);
    /* The read-only data segment has a different file offset from its VA. */
    uint64_t slots[2];
    assert(!fseek(file,0x24d4fd8,SEEK_SET) && fread(slots,sizeof slots,1,file)==1);
    fclose(file);
    assert(slots[0]==0xf13c70 && slots[1]==0xf13d70);
    for (int i=0;i<2;i++) store(im,0x2590fd8+i*8,im+slots[i]);
    assert(flight_matches(im,0) && !flight_matches(im,8));
    im[0xf13cc5]^=1;
    flight_install(im,0);
    assert(!writes);
    im[0xf13cc5]^=1;
    store(im,0x2590fd8,im+1);
    flight_install(im,0);
    assert(!writes && pointer_at(im,0x2590fd8)==im+1);
    store(im,0x2590fd8,im+slots[0]);
    assert(recovery_install(im,0,bridge));
    assert(pointer_at(im,0x2590fd8)==(void *)flight_start);
    assert(pointer_at(im,0x2590fe0)==im+slots[1] && flight_original==(FlightStart)(im+slots[0]));
    puts("PASS original US 1.21 signatures, relocated activation slot, teardown and conflicting hook guard");
}
int main(int argc,char **argv) {
    assert(argc==1 || argc==2);
    recovery.image=calloc(1,0x2b00000);
    assert(recovery.image);
    if (argc==2) test_elf(argv[1]);
    store(recovery.image,0x2ad7050,meta);
    recovery.component=component;
    recovery_spawn=spawn;
    flight_original=activate;
    flight_create=create;
    flight_send=send_visual;
    flight_release=release;
    test_airborne();
    test_guards();
    test_capacity();
    free(recovery.image);
    return 0;
}
