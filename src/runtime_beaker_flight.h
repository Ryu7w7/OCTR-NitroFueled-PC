/* Included by runtime_recovery_effects.h, on the game's thread only.
 * A remote CSpawnedBeakerComponent can start before netSetOwner. At
 * f13cc5..f13cec this skips f16eb0, including the COnBeakerLaunch graph
 * that attaches the bottle. The replicated state setter doesn't replay it.
 * Only retry the cosmetic message, never the trigger, timer or throw. */
#ifndef RUNTIME_BEAKER_FLIGHT_H
#define RUNTIME_BEAKER_FLIGHT_H
typedef void (ABI *FlightStart)(void *);
typedef void *(ABI *FlightCreate)(void *);
typedef void (ABI *FlightSend)(void *,void *,void *);
typedef void (ABI *FlightRelease)(void *);
static FlightStart flight_original;
static FlightCreate flight_create;
static FlightSend flight_send;
static FlightRelease flight_release;
enum { FLIGHT_MAX=32 };
typedef struct {
    void *actor; /* weak game handle */
    unsigned frames, skipped, failed, spawned, tried, air, moved;
    unsigned char first_xyz[12];
} Flight;
static Flight flights[FLIGHT_MAX];
static int flight_count;
static struct { unsigned starts, late, native, failed, retry, recovered, no_air, airborne, moving; } flight_stats;

static void flight_clear(Flight *f) {
    make_handle(&f->actor,NULL);
    memset(f,0,sizeof *f);
    --flight_count;
}

static Flight *flight_find(void *actor, int create) {
    Flight *slot=NULL;
    if (!actor) return NULL;
    for (int i=0;i<FLIGHT_MAX;++i) {
        Flight *f=flights+i;
        if (!f->actor) { if (!slot) slot=f; continue; }
        if (handle_object(&f->actor)==actor) return f;
    }
    if (!create || !slot) return NULL;
    make_handle(&slot->actor,actor);
    if (!slot->actor) return NULL;
    ++flight_count;
    return slot;
}

static void flight_spawned(void *actor, void *args, void *result) {
    if (!flight_count || !actor || !args) return;
    void **p=pointer_at(args,0x10);
    if (!p || p[1] || p[3] ||
        !recovery_pin(p[4],0x24c2560,"Vfx_Spawned_Effect_id_u4j93s38") ||
        !(recovery_pin(p[2],0x24c26c0,"Vfx_Effect_id_1dvys8is") ||
          recovery_pin(p[2],0x24c26c0,"Vfx_Effect_id_kl1gx8n1"))) return;
    Flight *f=flight_find(actor,0);
    if (!f || f->spawned) return;
    if (result) {
        f->spawned=1;
        if (f->tried) ++flight_stats.recovered; else ++flight_stats.native;
    } else {
        f->failed=1;
        ++flight_stats.failed;
    }
}

static void ABI flight_start(void *component) {
    unsigned char *c=component, *a=pointer_at(c,0x18);
    if (a && !(a[0x3b]&1) && !runtime_replay_playing() && runtime_replay_race_active()) {
        Flight *f=flight_find(a,1);
        if (f) {
            void *h=f->actor;
            *f=(Flight){.actor=h};
            ++flight_stats.starts;
        }
    }
    flight_original(component);
    /* Native init always sets onSpawnFrame before attempting the graph.
     * Inspect it here, before the update callback clears it. Do not resolve
     * the owner's lazy handle ahead of the native check. */
    Flight *f=flight_count ? flight_find(a,0) : NULL;
    if (f && !f->spawned && !c[0x38] && !pointer_at(c,0x70)) {
        f->skipped=1;
        ++flight_stats.late;
    }
}

static void flight_tick(void) {
    if (!flight_count && !flight_stats.starts) return;
    const int live=runtime_replay_race_active() && !runtime_replay_playing();
    if (!live) {
        for (int i=0;i<FLIGHT_MAX;++i) if (flights[i].actor) flight_clear(&flights[i]);
        printf("Item flight: remote starts=%u native=%u skipped=%u failed=%u retry=%u confirmed=%u missed_air=%u airborne=%u moved=%u\n",
               flight_stats.starts,flight_stats.native,flight_stats.late,flight_stats.failed,
               flight_stats.retry,flight_stats.recovered,flight_stats.no_air,flight_stats.airborne,flight_stats.moving);
        memset(&flight_stats,0,sizeof flight_stats);
        return;
    }
    if (!flight_count) return;
    for (int i=0;i<FLIGHT_MAX;++i) {
        Flight *f=flights+i;
        if (!f->actor) continue;
        unsigned char *a=handle_object(&f->actor);
        if (!a || (a[0x3b]&1) || ++f->frames>240) {
            flight_clear(f);
            continue;
        }
        unsigned char *c=recovery_component(a,0x2ad7050);
        if (!c || pointer_at(c,0x18)!=a || recovery_i32(c,0x34)!=3) {
            flight_clear(f);
            continue;
        }
        const int state=recovery_i32(c,0xc0);
        if (state==0 || state==1) continue;
        if (state!=3) {
            unsigned char *d=pointer_at(c,0x10);
            if (state==4 && !f->air && d && d[0x5c]) ++flight_stats.no_air;
            flight_clear(f);
            continue;
        }
        /* Count actors for which a trajectory actually reached this PC.
         * Distinguishes a missing effect from a late network spawn. */
        if (!f->air) {
            f->air=1;
            ++flight_stats.airborne;
            memcpy(f->first_xyz,a+0x20,sizeof f->first_xyz);
        } else if (!f->moved && memcmp(f->first_xyz,a+0x20,sizeof f->first_xyz)) {
            f->moved=1;
            ++flight_stats.moving;
        }
        if (f->spawned || f->tried) {
            if (f->moved && f->spawned) flight_clear(f);
            continue;
        }
        /* A known successful launch, a different VFX graph, and a late
         * native init must never get a duplicate bottle. */
        if (!f->failed && (!f->skipped || c[0x38] || pointer_at(c,0x70))) {
            if (f->moved && !f->failed) flight_clear(f);
            continue;
        }
        unsigned char *data=pointer_at(c,0x10);
        if (!data || !data[0x5c]) continue;
        void *owner=handle_object((void **)(c+0x28));
        /* f17383 explicitly allows a null owner. The bottle attaches
         * to the item entity itself and needs no authority on this PC. */
        void *msg=flight_create(NULL);
        if (!msg) { flight_clear(f); continue; }
        f->tried=1;
        ++flight_stats.retry;
        ((unsigned char *)msg)[0x40]=data[0x10];
        make_handle((void **)((unsigned char *)msg+0x38),owner);
        flight_send(msg,a,a);
        flight_release(msg);
    }
}

/* Use only the stock start slot, and only after checking the native path
 * and graph helper. Leave any other mod's replacement in place. */
static int flight_matches(unsigned char *im, size_t s) {
    return (s==0 || s==16) &&
        pointer_at(im,0x2590fd8)==im+0xf13c70-s && pointer_at(im,0x2590fe0)==im+0xf13d70-s &&
        !memcmp(im+0xf13cc5-s,"\x48\x8b\x43\x28\x48\x85\xc0\x74\x23",9) &&
        !memcmp(im+0xf13ce4-s,"\x4d\x85\xf6\x74\x08\x48\x89\xdf\xe8\xbf\x31\0\0",13) &&
        !memcmp(im+0xf16ed5-s,"\x41\xc6\x44\x24\x38\x01",6) &&
        !memcmp(im+0xf17218-s,"\xe8\x83\x8c\x26\0\x49\x89\xc6",8) &&
        !memcmp(im+0xf172f6-s,"\x4c\x89\xf7\xe8\x62\x5f\x58\0",8) &&
        !memcmp(im+0x117fea0-s,"\x55\x48\x89\xe5\x53\x50\x48\x89\xfb",9) &&
        !memcmp(im+0xd32160,"\x55\x48\x89\xe5\x41\x57\x41\x56\x41\x55\x41\x54\x53\x48\x83\xec\x18",17);
}
static void flight_install(unsigned char *im,size_t s) {
    if (!flight_matches(im,s)) {
        puts("Item flight: unknown beaker start or event layout, using native visuals");
        return;
    }
    flight_original=(FlightStart)(im+0xf13c70-s);
    flight_create=(FlightCreate)(im+0x117fea0-s);
    /* Same local component dispatch used by replay appearance messages.
     * No network event, power-up use request or contact is generated. */
    flight_send=(FlightSend)(im+0xd32160);
    flight_release=(FlightRelease)(im+0x149d260-s);
    const FlightStart start=flight_start;
    puts(write_code(im+0x2590fd8,&start,sizeof start) ?
         "Item flight: watching remote beaker launches" : "Item flight: native only");
}
#endif
