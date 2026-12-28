#ifndef RUNTIME_TRACK_TIME_H
#define RUNTIME_TRACK_TIME_H
#include "runtime_json.h"
#include <stdint.h>
#include <stdlib.h>
#include <math.h>

/* Only a room poll can train this clock. Its epoch is independent of the
 * current P2P owner, the voting countdown and the local machine's wall clock.
 * Inputs and model are milliseconds. No per-obstacle OS calls. */
struct TrackSample {
    uint64_t at, rtt;
    int64_t offset;
};
static inline int track_poll_kind(const char *method,const char *target) {
    if (strcmp(method,"GET")) return 0;
    if (!strncmp(target,"/ryunet/room-alive?",sizeof "/ryunet/room-alive?"-1)) return 1;
    if (!strncmp(target,"/v1/sessions/",13) && strstr(target,"/members?")) return 2;
    return 0;
}
static inline int64_t track_epoch_ms(const char *body) {
    const char *v=runtime_json_field(body,"cycle_epoch_ms");
    if (!v || !isdigit((unsigned char)*v)) return 0;
    char *end;
    int64_t ms=strtoll(v,&end,10);
    while (isspace((unsigned char)*end)) ++end;
    return (*end==',' || *end=='}') && ms>=INT64_C(1577836800000) &&
        ms<INT64_C(4102444800000) ? ms : 0;
}
static inline int track_sample(struct TrackSample *s,uint64_t sent,uint64_t now,const char *body) {
    if (!sent || sent>now || now-sent>400 || now<s->at) return 0;
    const char *v=runtime_json_field(body,"now_ms");
    if (!v || !isdigit((unsigned char)*v)) return 0;
    char *end;
    int64_t ms=strtoll(v,&end,10);
    while (isspace((unsigned char)*end)) ++end;
    if ((*end!=',' && *end!='}') || ms<INT64_C(1577836800000) || ms>=INT64_C(4102444800000)) return 0;
    const uint64_t rtt=now-sent;
    const int64_t offset=ms-(int64_t)(sent+rtt/2);
    /* Replace old measurements periodically, favour low latency inside
     * each window. A delayed previous answer never trains the next poll. */
    if (s->at && now-s->at<15000 && rtt>=s->rtt) return 0;
    *s=(struct TrackSample){now,rtt,offset};
    return 1;
}

struct TrackTime {
    uint64_t last;
    int64_t offset;
    double ms;
};
/* Start only with a real measurement. Continue through missing responses.
 * Use simulation deltas between samples and gently pull towards server time.
 * A noisy response cannot reverse motion or cause a mid-race phase jump. */
static inline double track_advance(struct TrackTime *t,uint64_t now,int64_t offset,float dt) {
    if (!(dt>0.f && dt<=.25f) || now<t->last) return 0;
    if (!t->offset) {
        if (!offset) return 0;
        t->ms=(double)((int64_t)now+offset);
        t->offset=offset;
    } else {
        if (offset && llabs(offset-t->offset)<=500) t->offset=offset;
        const double step=1000.0*dt;
        const double error=(double)((int64_t)now+t->offset)-(t->ms+step);
        const double bound=step*(fabs(error)>100.0 ? .10 : .02);
        double adjust=error*.125;
        if (adjust>bound) adjust=bound;
        if (adjust< -bound) adjust= -bound;
        t->ms+=step+adjust;
    }
    t->last=now;
    return t->ms;
}
#endif
