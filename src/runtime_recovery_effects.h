/* Live race only. The item and the kart damage component can each hold a
 * slowdown. End the former through the victim API and the latter through
 * normal damage expiry. Never reset the item hand, turbo or other racers. */
#ifndef RUNTIME_RECOVERY_EFFECTS_H
#define RUNTIME_RECOVERY_EFFECTS_H

int runtime_replay_playing(void);
typedef void (ABI *RecoveryStart)(void *, unsigned, void *);
typedef void *(ABI *RecoveryComponent)(void *, void *, int);
typedef void (ABI *RecoveryEndDamage)(void *, int);
typedef void (ABI *RecoveryEndClock)(void *, void *);
typedef void (ABI *RecoveryRemove)(void *, const char *);
static struct {
    unsigned char *image;
    RecoveryStart start;
    RecoveryComponent component;
    RecoveryEndDamage end_damage;
    RecoveryEndClock end_clock;
    RecoveryRemove remove;
} recovery;

static int32_t recovery_i32(const void *p, size_t offset) {
    int32_t v;
    memcpy(&v, (const char *)p + offset, sizeof v);
    return v;
}

static void *recovery_component(void *entity, size_t meta) {
    void *type = pointer_at(recovery.image, meta);
    return entity && type ? recovery.component(entity, type, 0) : NULL;
}

/* Both spawned items append their signed decimal entity id. Do not match
 * general "slow" modifiers, custom names or an unsuffixed shared template. */
static int recovery_item_name(const char *name) {
    if (!name) return 0;
    static const char poison[] = "Beaker Poisoned Speed Modifier", clock[] = "NTropy";
    int item;
    if (!strncmp(name, poison, sizeof poison - 1)) name += sizeof poison - 1, item = 6;
    else if (!strncmp(name, clock, sizeof clock - 1)) name += sizeof clock - 1, item = 7;
    else return 0;
    const int negative = *name == '-';
    name += negative;
    if (*name < '0' || *name > '9') return 0;
    uint64_t id = 0;
    for (int i=0; name[i]; i++) {
        if (i >= 10 || name[i] < '0' || name[i] > '9') return 0;
        id = id * 10 + (unsigned)(name[i] - '0');
    }
    return id <= (uint64_t)INT32_MAX + negative ? item : 0;
}

/* e3aaf0 releases one entry, compacts the list and clears the vacated
 * slot. Walk backwards and re-read the array after each removal. */
static int recovery_remove_modifiers(void *controller) {
    void *list = controller ? pointer_at(controller, 0x188) : NULL;
    int n = list ? recovery_i32(list, 0xc) : 0, removed = 0;
    if (n < 1 || n > 256 || n > recovery_i32(list, 0x10)) return 0;
    for (int i=n-1; i>=0; --i) {
        void **items = pointer_at(list, 0x20);
        if (!items || i >= recovery_i32(list, 0xc)) break;
        void *data = items[i] ? pointer_at(items[i], 0x10) : NULL;
        const char *name = data ? pointer_at(data, 0x20) : NULL;
        if (!recovery_item_name(name)) continue;
        int before = recovery_i32(list, 0xc);
        recovery.remove(list, name);
        if (recovery_i32(list, 0xc) != before-1) break;
        ++removed;
    }
    return removed;
}

/* Each live clock has its own list of victim handles. The normal victim
 * exit unregisters the teleport callback, clears the named modifier and
 * sends the disappear event. It leaves the clock and other targets alive.
 * Resolve entities only on a fall. No addresses are retained across races. */
static int recovery_end_clocks(void *kart) {
    void *world = pointer_at(recovery.image, 0x2a92880);
    void *gens = world ? pointer_at(world, 0x28) : NULL;
    int n = gens ? recovery_i32(gens, 0xc) : 0, ended = 0;
    if (n <= 0 || n > 4096) return 0;
    for (int i=0; i<n; i++) {
        void **entities = pointer_at(world, 0x20);
        uint16_t *live = pointer_at(gens, 0x20);
        if (!entities || !live || i >= recovery_i32(gens, 0xc)) break;
        if (!(live[i] & 0x8000) || !entities[i]) continue;
        void *clock = recovery_component(entities[i], 0x2ad74b8);
        /* A victim can be added before the activation state is published. */
        if (!clock || recovery_i32(clock, 0x80) == 2) continue;
        void *victims = pointer_at(clock, 0x78);
        int count = victims ? recovery_i32(victims, 0xc) : 0;
        void **slots = count > 0 && count <= 8 ? pointer_at(victims, 0x20) : NULL;
        for (int k=0; slots && k<count; k++) {
            if (handle_object(&slots[k]) != kart) continue;
            recovery.end_clock(clock, kart);
            ++ended;
            break;
        }
    }
    return ended;
}

/* common_Beaker owns a separate timed graph for the juiced cloud. Observe
 * just that graph's spawn. Hold weak game handles, never actor addresses.
 * All calls are on the game's thread alongside its native graph callbacks. */
typedef void (ABI *RecoverySpawn)(void *,void *,void *,void *,void **);
typedef void (ABI *RecoveryKill)(void *,int);
typedef struct { void *victim, *effect; } RecoveryCloud;
static RecoveryCloud recovery_clouds[16]; /* independent overlapping hits */
static int recovery_cloud_count;
static RecoverySpawn recovery_spawn;
static RecoveryKill recovery_kill;

static int recovery_pin(void *pin, size_t type, const char *expected) {
    if (!pin || pointer_at(pin,0) != recovery.image + type) return 0;
    void *field = pointer_at(pin,0x10);
    if (!field || pointer_at(field,0) != recovery.image + 0x27e2fd8) return 0;
    const char *name = pointer_at(field,0x28);
    return name && !strcmp(name,expected);
}

#include "runtime_beaker_flight.h"

static int recovery_cloud_node(void *args) {
    /* The native node itself reads 0..4, including the result in slot 4.
     * Check both accessor types and the generated field names. */
    void **pin = args ? pointer_at(args,0x10) : NULL;
    return pin && !pin[1] && !pin[3] &&
        recovery_pin(pin[4],0x24c2560,"Vfx_Spawned_Effect_id_8xfaplx6") &&
        recovery_pin(pin[2],0x24c26c0,"Vfx_Effect_id_9pymtuot") &&
        recovery_pin(pin[0],0x24c2560,"Entity_id_b181hf1z");
}

static int recovery_cloud_cleanup(void *falling, int reset) {
    int ended=0;
    for (int i=recovery_cloud_count-1; i>=0; --i) {
        RecoveryCloud *c = &recovery_clouds[i];
        void *effect = reset ? NULL : handle_object(&c->effect);
        void *owner = effect ? handle_object(&c->victim) : NULL;
        /* Native destroyEffect(hard) sets this bit. Its own timer and
         * listener may have ended the effect already. */
        if (owner && !(recovery_i32(effect,0x54) & 0x2000)) {
            if (owner != falling) continue;
            recovery_kill(effect,1);
            ++ended;
        }
        make_handle(&c->effect,NULL);
        make_handle(&c->victim,NULL);
        *c = recovery_clouds[--recovery_cloud_count];
        memset(&recovery_clouds[recovery_cloud_count],0,sizeof *c);
    }
    return ended;
}

static void ABI recovery_vfx_spawn(void *victim, void *other, void *def, void *params,
                                   void **output, void *args) {
    recovery_spawn(victim,other,def,params,output);
    if (flight_count && !other && !params && output) flight_spawned(victim,args,*output);
    if (!victim || other || params || !output || !*output || !recovery_cloud_node(args) ||
        runtime_replay_playing()) return;
    recovery_cloud_cleanup(NULL,0);
    if (recovery_cloud_count >= (int)(sizeof recovery_clouds/sizeof *recovery_clouds)) return;
    RecoveryCloud *c = &recovery_clouds[recovery_cloud_count++];
    make_handle(&c->victim,victim);
    make_handle(&c->effect,*output);
    puts("Kart recovery: tracking red beaker cloud");
}

/* The game's spawnEffect1 node passes the actor, attachment, definition,
 * overrides and result pointer. Preserve them and pass its graph arguments
 * as the sixth SysV parameter. Resume before the game's own result setter. */
static int recovery_cloud_matches(const unsigned char *image, size_t shift) {
    return !memcmp(image+0x11f3fad-shift,
        "\x48\x8b\x7d\xd8\x48\x8b\x75\xd0\x48\x8b\x55\xc8\x48\x8b\x4d\xc0"
        "\x4c\x8d\x45\xb8\x48\xc7\x45\xb8\0\0\0\0\xe8\x82\xf3\xe7\xff"
        "\x48\x8b\x43\x10\x48\x8b\x5d\xb8\xb9\x01\0\0\0\x4c\x89\xf7\x48\x8b\x70\x20",53)
        && !memcmp(image+0x11f444b-shift,"\x0f\xb6\xf0\x48\x89\xdf\xe8\x0a\xfb\xe7\xff",11)
        && !memcmp(image+0x1073350-shift,"\x55\x48\x89\xe5\x41\x57\x41\x56\x41\x55\x41\x54\x53\x48\x83\xec\x38\x49\x89\xcd",20)
        && !memcmp(image+0x1073f60-shift,"\x55\x48\x89\xe5\x41\x56\x53\x48\x83\xec\x20\x4c\x8b\x35",14);
}

static int recovery_cloud_install(unsigned char *image, size_t shift, unsigned char *stub) {
    if (!recovery_cloud_matches(image,shift)) {
        puts("Kart recovery: unknown cloud graph code, using the native cloud timer");
        return 1;
    }
    unsigned char *entry = image+0x11f3fbd-shift;
    unsigned char bridge[38], site[17];
    memcpy(bridge,entry,12); /* lea r8, result and clear result */
    const void *callback = (const void *)recovery_vfx_spawn;
    memcpy(bridge+12,"\x48\xb8",2);
    memcpy(bridge+14,&callback,8);
    memcpy(bridge+22,"\xff\xd0",2);
    jump_to(bridge+24,entry+17);
    memcpy(site,"\x49\x89\xd9",3); /* mov r9, rbx */
    jump_to(site+3,stub);
    recovery_spawn = (RecoverySpawn)(image+0x1073350-shift);
    recovery_kill = (RecoveryKill)(image+0x1073f60-shift);
    if (!write_code(stub,bridge,sizeof bridge) || !write_code(entry,site,sizeof site)) return 0;
    flight_install(image,shift);
    puts("Kart recovery: watching red beaker cloud lifetime");
    return 1;
}

static void recovery_clear(void *kart, unsigned reason, int retry) {
    int clouds = recovery_cloud_cleanup(kart,0);
    void *damage = recovery_component(kart, 0x2ac5018);
    int kind = damage ? recovery_i32(damage, 0x4c) : -1;
    int added = kind == 6 || kind == 7;
    if (added) recovery.end_damage(damage, 1);
    int clocks = recovery_end_clocks(kart);
    int residual = recovery_remove_modifiers(recovery_component(kart, 0x2ac4580));
    if (!retry || added || clocks || residual || clouds)
        printf("Kart recovery: reason=%u added=%d clock victims=%d residual slows=%d clouds=%d late=%d\n",
               reason, added ? kind : -1, clocks, residual, clouds, retry);
}

static int recovery_rescuing(void *respawn) {
    int state = respawn ? recovery_i32(respawn,0x5c) : 0;
    return state >= 1 && state <= 3 && (unsigned)recovery_i32(respawn,0x58) <= 4;
}

/* The beaker sends the hit event before adding its slow. A fall in that
 * event must catch the later write too. Revisit each weak kart handle
 * once on the following game tick, never after control has returned. */
static void *recovery_pending[8];
static int recovery_pending_count;
static void recovery_tick(void) {
    flight_tick();
    if (!recovery_cloud_count && !recovery_pending_count) return;
    const int live = runtime_replay_race_active();
    if (recovery_cloud_count) recovery_cloud_cleanup(NULL,!live);
    int n = recovery_pending_count;
    recovery_pending_count = 0;
    void *pending[8] = {0};
    memcpy(pending,recovery_pending,sizeof pending);
    memset(recovery_pending,0,sizeof recovery_pending);
    for (int i=0; i<n; ++i) {
        void *kart = live ? handle_object(&pending[i]) : NULL;
        void *respawn = recovery_component(kart,0x2ac5948);
        if (recovery_rescuing(respawn) && pointer_at(respawn,0x18)==kart)
            recovery_clear(kart,(unsigned)recovery_i32(respawn,0x58),1);
        make_handle(&pending[i],NULL);
    }
}

static void ABI recovery_start(void *respawn, unsigned reason, void *target) {
    /* Respawn trigger, short fall, out of bounds, water or KillZ.
     * Exclude AI unsticking, unknown requests and instant warps. */
    const int candidate = reason <= 4 && !runtime_replay_playing() &&
                          recovery_i32(respawn, 0x5c) == 0;
    void *kart = candidate ? pointer_at(respawn, 0x18) : NULL;
    recovery.start(respawn, reason, target);
    if (!kart || pointer_at(respawn, 0x18) != kart || !recovery_rescuing(respawn)) return;
    if (recovery_pending_count<8) make_handle(&recovery_pending[recovery_pending_count++],kart);
    recovery_clear(kart,reason,0);
}

/* USA/EU 1.21. Require the respawn state writes and the actual removal
 * calls, not just generic function prologues. Fail closed on a mismatch. */
static int recovery_matches(const unsigned char *image, size_t shift, size_t respawn_shift) {
    const unsigned char *start = image + 0xe7dd00 - respawn_shift;
    const unsigned char *clock = image + 0xf1f080 - shift;
    int32_t delta;
    memcpy(&delta, clock + 0x184, 4);
    return !memcmp(start, "\x55\x48\x89\xe5\x41\x57\x41\x56\x41\x55\x41\x54\x53\x48\x81\xec\x88\x00\x00\x00", 20)
        && !memcmp(start+0x2e, "\x41\x83\x7f\x5c\x00", 5)
        && !memcmp(start+0x443, "\x41\x89\x5f\x58\x48\x8b\x9d\x70\xff\xff\xff\x41\xc7\x47\x5c\x01\x00\x00\x00", 19)
        && !memcmp(image+0x3dbf90, "\x55\x48\x89\xe5\x41\x57\x41\x56\x41\x55\x41\x54\x53\x50\x49\x89\xf4\x41\x89\xd7", 20)
        && !memcmp(image+0xe3a090, "\x55\x48\x89\xe5\x41\x57\x41\x56\x41\x54\x53\x48\x83\xec\x20", 15)
        && !memcmp(image+0xe3aaf0, "\x55\x48\x89\xe5\x41\x57\x41\x56\x41\x55\x41\x54\x53\x50\x49\x89\xff\x49\x89\xf6", 20)
        && !memcmp(clock, "\x55\x48\x89\xe5\x41\x57\x41\x56\x41\x55\x41\x54\x53\x48\x83\xec\x78", 17)
        && !memcmp(clock+0x17b, "\x49\x8b\xbc\x24\x88\x01\x00\x00\xe8", 9)
        && (int64_t)(0xf1f208 - shift) + delta == 0xe3aaf0;
}

static int recovery_install(unsigned char *image, size_t shift, unsigned char *stub) {
    /* EU's 16-byte offset begins partway through the kart functions.
     * Only accept a complete signature set at a supported site. */
    size_t respawn_shift = shift;
    if (shift && !recovery_matches(image, shift, shift)) respawn_shift = 0;
    if (!recovery_matches(image, shift, respawn_shift)) {
        puts("Kart recovery: unrecognized game code, using native recovery");
        return 1;
    }
    unsigned char *entry = image + 0xe7dd00 - respawn_shift;
    unsigned char saved[20+14], jump[14];
    memcpy(saved, entry, 20); /* stack setup only, before the first relative load */
    jump_to(saved+20, entry+20);
    recovery.image = image;
    recovery.component = (RecoveryComponent)(image+0x3dbf90);
    recovery.end_damage = (RecoveryEndDamage)(image+0xe3a090);
    recovery.end_clock = (RecoveryEndClock)(image+0xf1f080-shift);
    recovery.remove = (RecoveryRemove)(image+0xe3aaf0);
    recovery.start = (RecoveryStart)stub;
    jump_to(jump, (void *)recovery_start);
    if (!write_code(stub, saved, sizeof saved) || !write_code(entry, jump, sizeof jump)) return 0;
    puts("Kart recovery: red beaker and clock expire for the fallen racer");
    return recovery_cloud_install(image,shift,stub+64);
}

#endif
