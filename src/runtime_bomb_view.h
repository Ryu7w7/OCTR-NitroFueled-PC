/* Only the existing COverrideRenderMatrixComponent of a remote rolling
 * bomb. f1ba73 sets rotation through the entity's +a8 handle. e00fb0..
 * e00fcc adds the model offset (+c8) in world space. Never edit the
 * replicated transform, the trigger, targets, hits or the owner's copy. */
#ifndef RUNTIME_BOMB_VIEW_H
#define RUNTIME_BOMB_VIEW_H
/* Validate the render offset reads and remote update before installing
 * either registration. EU shifts the bomb function by 16 bytes, while
 * earlier code may be at the same location. */
static int bomb_layout(size_t shift) {
    if (memcmp(rr_game(0xf1baaf-shift),"\xc6\x80\xd5\0\0\0\x01",7) ||
        memcmp(rr_game(0xf1bac4-shift),"\xf6\x40\x3b\x01",4)) return 0;
    for (size_t d=0;d<=shift;d+=16) {
        if (!memcmp(rr_game(0xe00fb0-d),"\xc4\xc1\x7a\x58\x94\x24\xc8\0\0\0",10) &&
            !memcmp(rr_game(0xe00fba-d),"\xc4\xc1\x72\x58\x8c\x24\xcc\0\0\0",10) &&
            !memcmp(rr_game(0xe00fcc-d),"\xc4\xc1\x7a\x58\x84\x24\xd0\0\0\0",10)) return 1;
    }
    return 0;
}

/* The explosive damage state alone does not identify the weapon.
 * Record the nearest fresh remote bomb as a candidate only. Do not
 * infer a hit from this measurement or feed it back into prediction. */
static struct { void *kart; int exploding; } bomb_damage[8];
static void bomb_compare_hit(int index,void *kart,int exploding,double now) {
    int changed=bomb_damage[index].kart==kart && exploding && !bomb_damage[index].exploding;
    bomb_damage[index].kart=kart;
    bomb_damage[index].exploding=exploding;
    if (!changed) return;
    float best=3000.f,drawn=0;
    Tracked *closest=NULL;
    for (int i=0;i<TRACKED;++i) {
        Tracked *t=items+i;
        if (!t->component || t->kind!=BOMB || !t->has_base ||
            now<t->last_seen || now-t->last_seen>0.15) continue;
        float d[3],v[3];
        for (int j=0;j<3;++j) {
            d[j]=t->base[j]-RR_AT(kart,0x20+4*j,float);
            v[j]=d[j]+(t->model ? t->adjusted[j]-t->prior[j] : 0);
        }
        float distance=norm(d);
        if (distance<best) { closest=t; best=distance; drawn=norm(v); }
    }
    if (closest)
        printf("Item view: explosion, nearest bomb candidate only, net=%.0f cm view=%.0f cm RTT=%.0f ms offset=%.0f ms last_update=%.0f ms\n",
               best,drawn,closest->rtt,closest->lead_ms,1000.*(now-closest->last_seen));
}

static int bomb_view_racing;
static unsigned bomb_tracked, bomb_shown, bomb_turns, bomb_stale, bomb_missing;

/* Use only this thrower's RTT. A different player's slow connection
 * must never move this player's bomb. Duplicate nicknames are ambiguous. */
static float bomb_rtt(const char *owner) {
    if (!*owner) return -1;
    PingPeer p[PING_MAX_PEERS];
    int n=runtime_net_ping_view(p,PING_MAX_PEERS);
    float ms=-1;
    for (int i=0;i<n;++i) {
        if (_stricmp(p[i].name,owner) || p[i].ms<=0) continue;
        if (ms>0) return -1;
        ms=(float)p[i].ms;
    }
    return ms;
}

static void *bomb_model(void *entity) {
    void *model=rr_handle_object(&RR_AT(entity,0xa8,void *));
    if (!model || RR_AT(model,0x18,void *)!=entity) return NULL;
    return model;
}

/* Never dereference the saved address. Resolve the live slot again.
 * Leave a newer offset from the engine or another effect untouched. */
static void bomb_restore(Tracked *t) {
    if (!t->model) return;
    if (alive(t)) {
        void *m=bomb_model(t->entity);
        if (m==t->model && same(&RR_AT(m,0xc8,float),t->adjusted))
            memcpy((char *)m+0xc8,t->prior,sizeof t->prior);
    }
    t->model=NULL;
}

static void bomb_reset_motion(Tracked *t) {
    t->samples=t->has_base=t->has_shown=0;
    t->speed=t->lead_ms=0;
    t->first=t->last_seen;
}

static void bomb_view(void *component, double now) {
    void *entity=component ? RR_AT(component,0x18,void *) : NULL;
    if (!cfg.bombs || !bomb_view_racing || !entity || (RR_AT(entity,0x3b,uint8_t)&1) || runtime_replay_playing()) return;
    Tracked *t=track(component,entity,BOMB,now);
    if (!t) return;
    bomb_restore(t);
    const double step=now-t->last_seen;
    t->last_seen=now;
    if (!t->updates++) ++bomb_tracked;
    if (step<0 || step>0.15) bomb_reset_motion(t);
    const float *p=&RR_AT(entity,0x20,float);
    if (!isfinite(p[0]) || !isfinite(p[1]) || !isfinite(p[2])) { bomb_reset_motion(t); return; }
    if (now-t->rtt_at>=0.5 || (!t->owner[0] && now-t->rtt_at>=0.1)) {
        char name[PING_NAME];
        owner_name(component,name);
        if (strcmp(t->owner,name)) {
            snprintf(t->owner,sizeof t->owner,"%s",name);
            bomb_reset_motion(t);
        }
        t->rtt=bomb_rtt(t->owner);
        t->rtt_at=now;
    }
    const float rolls=bomb_speed(component);
    t->cap=rolls>0 ? rolls*1.15f : BOMB_FALLBACK_CAP;
    t->rolls=rolls;
    if (!t->has_base || !same(t->base,p)) {
        if (t->samples) {
            int k=(t->samples-1)%SAMPLES;
            double dt=now-t->sample[k].t;
            float d[3], dot=0;
            for (int j=0;j<3;j++) {
                d[j]=p[j]-t->base[j];
                if (t->has_shown) dot+=d[j]*t->shown[j];
            }
            /* A turn through ~60 degrees, bounce, gap or teleport
             * invalidates both direction and smoothing immediately. */
            if (dt>0.12 || dt<0 || (t->has_shown && dot<0.5f*norm(d)*norm(t->shown))) {
                ++bomb_turns;
                bomb_reset_motion(t);
            }
        }
        memcpy(t->base,p,sizeof t->base);
        t->has_base=1;
        ++t->moves;
        sample(t,p,now);
        if (t->samples==1) { t->has_shown=0; t->first=now; }
    }
    t->lead_ms=0;
    if (t->samples<3 || (t->rtt<=0 && cfg.fixed_ms<0)) return;
    float v[3];
    double age;
    if (!velocity(t,now,0.075,v,&age)) return;
    if (age>=0.10 || age<0) { ++bomb_stale; bomb_reset_motion(t); return; }
    float speed=norm(v);
    if (!isfinite(speed) || speed<150.0f) { t->has_shown=0; return; }
    if (rolls>0 && speed>rolls) {
        for (int j=0;j<3;++j) v[j]*=rolls/speed;
        speed=rolls;
    }
    t->speed=speed;
    /* One-way transit estimate plus one 60 Hz send interval. Limit
     * fast juiced bombs and poor links in both time and distance.
     * No more extrapolation after a gap, ease back on stale samples. */
    float lead=cfg.fixed_ms>=0 ? cfg.fixed_ms*0.001f : t->rtt*0.0005f+1.f/60;
    if (lead<=0) return;
    lead=fminf(0.12f,fminf(400.f/speed,lead+(float)fmin(age,0.033)));
    lead*=fminf(1.f,(float)(now-t->first)/0.080f);
    float blend=t->has_shown ? (float)(1.-exp(-step/0.035)) : 1.f;
    float fade=age<=0.067 ? 1.f : (float)((0.10-age)/0.033);
    for (int j=0;j<3;j++) {
        float desired=v[j]*lead;
        t->shown[j]=t->has_shown ? t->shown[j]+blend*(desired-t->shown[j]) : desired;
    }
    t->has_shown=1;
    void *m=bomb_model(entity);
    if (!m) {
        if (!t->missing_model++) ++bomb_missing;
        return;
    }
    if (m!=t->checked_model) {
        if (rr_component(entity,0x2acf5d8)!=m) {
            if (!t->missing_model++) ++bomb_missing;
            return;
        }
        t->checked_model=m;
    }
    if (RR_AT(m,0xd4,uint8_t) || !RR_AT(m,0xd5,uint8_t)) return;
    memcpy(t->prior,(char *)m+0xc8,sizeof t->prior);
    for (int j=0;j<3;++j) {
        t->adjusted[j]=t->prior[j]+t->shown[j]*fade;
        if (!isfinite(t->adjusted[j])) return;
    }
    t->model=m;
    memcpy((char *)m+0xc8,t->adjusted,sizeof t->adjusted);
    float length=norm(t->shown)*fade;
    if (t->farthest==0 && length>0) ++bomb_shown;
    if (length>t->farthest) t->farthest=length;
    t->lead_ms=1000.f*length/speed;
}
#endif
