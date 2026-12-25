/* Direct messages have their own worker. No calls to the room chat transport. */
#include "runtime_chat.h"
#include "bb_sha256.h"

static pthread_cond_t dm_wake = PTHREAD_COND_INITIALIZER;
static RfDmView dm;
static char dm_body[RF_DM_TEXT];
static long long dm_since;
static int dm_last_count;

static const char *dm_friend(const char *name) {
    for (int i = 0; i < s_view.friend_count; ++i)
        if (!_stricmp(s_view.friends[i].name, name)) return s_view.friends[i].name;
    return NULL;
}
static void dm_prune_locked(void) {
    int n = 0;
    dm.unread = 0;
    const long long cutoff = (long long)time(NULL) - 1800;
    for (int i = 0; i < dm.count; i++) {
        RfDmLine *line = &dm.lines[i];
        if (!dm_friend(line->peer) || line->at <= cutoff || (!line->mine && runtime_chat_muted(line->peer))) continue;
        dm.unread += line->unread;
        if (i != n) dm.lines[n] = *line;
        ++n;
    }
    if (n != dm.count) {
        memset(dm.lines + n, 0, sizeof(dm.lines[0]) * (dm.count - n));
        dm.count = n;
        ++dm.serial;
    }
}
static void dm_refresh_locked(void) {
    dm_prune_locked();
    if (s_view.friend_count != dm_last_count) {
        dm_last_count = s_view.friend_count;
        pthread_cond_signal(&dm_wake);
    }
}
void runtime_dm_view(RfDmView *out) {
    pthread_mutex_lock(&s_lock);
    if (out->serial != dm.serial) *out = dm;
    pthread_mutex_unlock(&s_lock);
}
void runtime_dm_read(const char *peer) {
    pthread_mutex_lock(&s_lock);
    for (int i = 0; i < dm.count; ++i) {
        RfDmLine *line = &dm.lines[i];
        if (line->unread && !_stricmp(line->peer, peer)) {
            line->unread = 0;
            --dm.unread;
            ++dm.serial;
        }
    }
    pthread_mutex_unlock(&s_lock);
}
int runtime_dm_send(const char *peer, const char *text) {
    if (!peer || !text || !*text || strlen(text) >= RF_DM_TEXT) return 0;
    pthread_mutex_lock(&s_lock);
    const char *who = dm_friend(peer);
    const int ok = who && s_view.state == RF_READY && !dm.pending && !runtime_chat_muted(who);
    if (ok) {
        strcpy(dm.peer, who);
        strcpy(dm_body, text);
        dm.pending = 1;
        ++dm.serial;
        pthread_cond_signal(&dm_wake);
    }
    pthread_mutex_unlock(&s_lock);
    return ok;
}
static int dm_post(const char *me, const char *peer, const char *body) {
    uint8_t digest[32];
    char hex[65], path[256], *answer = NULL;
    size_t size = 0;
    bb_sha256((const unsigned char *)body, strlen(body), digest);
    for (int i = 0; i < 32; ++i) snprintf(hex + i*2, 3, "%02x", digest[i]);
    snprintf(path, sizeof path, "/ryunet/dm?name=%s&to=%s&sha256=%s", me, peer, hex);
    int status = runtime_ryunet_transfer("POST", path, body, strlen(body), &answer, &size, 512);
    if (status == 200 && (!answer || strcmp(answer, "dm1\n"))) status = -1;
    free(answer);
    return status ? status : -1;
}
static void dm_receive_locked(char *body) {
    char *line;
    while ((line = next_line(&body))) {
        char peer[RF_NAME], dir[4];
        long long id, at;
        int offset = 0;
        if (sscanf(line, "%lld\t%16s\t%3s\t%lld%n", &id, peer, dir, &at, &offset) != 4 ||
            line[offset] != '\t' || id <= dm_since || (strcmp(dir,"out") && strcmp(dir,"in"))) continue;
        const char *text = line + offset + 1;
        const char *who = dm_friend(peer);
        /* A newly accepted friend may not have reached this client's friend list yet.
         * Wait for the list refresh before advancing the cursor past their message. */
        if (!who) { s_refresh_now = 1; pthread_cond_signal(&s_wake); break; }
        dm_since = id;
        if (!*text || strlen(text) >= RF_DM_TEXT || runtime_chat_muted(who)) continue;
        if (dm.count == RF_DM_LINES) {
            dm.unread -= dm.lines[0].unread;
            memmove(dm.lines, dm.lines + 1, sizeof(dm.lines[0]) * --dm.count);
        }
        RfDmLine *dst = &dm.lines[dm.count];
        dst->id = id;
        dst->at = at;
        dst->mine = !strcmp(dir, "out");
        dst->unread = !dst->mine;
        strcpy(dst->peer, who);
        strcpy(dst->text, text);
        if (dst->unread) {
            int notify = 1;
            for (int i = 0; i < dm.count; ++i)
                if (dm.lines[i].unread && !_stricmp(dm.lines[i].peer, who)) notify = 0;
            if (notify) push_event_locked(RF_EVENT_DM, who);
            ++dm.unread;
        }
        ++dm.count;
        ++dm.serial;
    }
}
static void *dm_thread(void *arg) {
    (void)arg;
#ifdef _WIN32
    WSADATA wsa;
    WSAStartup(MAKEWORD(2,2), &wsa);
#endif
    char me[RF_NAME];
    clean_name(me, runtime_np_get_online_name());
    pthread_mutex_lock(&s_lock);
    for (;;) {
        if (!dm.pending) {
            struct timespec until;
            timespec_get(&until, TIME_UTC);
            until.tv_sec += dm.status == 200 ? 3 : 5;   /* every player with friends asks */
            pthread_cond_timedwait(&dm_wake, &s_lock, &until);
        }
        dm_prune_locked();
        if (dm.pending) {
            char peer[RF_NAME], body[RF_DM_TEXT];
            strcpy(peer, dm.peer);
            strcpy(body, dm_body);
            memset(dm_body, 0, sizeof dm_body);
            const int valid = dm_friend(peer) != NULL && !runtime_chat_muted(peer);
            pthread_mutex_unlock(&s_lock);
            const int result = valid ? dm_post(me, peer, body) : 403;
            pthread_mutex_lock(&s_lock);
            dm.result = result;
            dm.pending = 0;
            ++dm.completed;
            ++dm.serial;
        }
        if (!s_view.friend_count || s_view.state != RF_READY) continue;
        char path[128], *reply = NULL;
        size_t size = 0;
        snprintf(path, sizeof path, "/ryunet/dm?name=%s&since=%lld", me, dm_since);
        pthread_mutex_unlock(&s_lock);
        int status = runtime_ryunet_transfer("GET", path, NULL, 0, &reply, &size, 49152);
        if (!status || (status == 200 && (!reply || strncmp(reply, "dm1\n", 4)))) status = -1;
        pthread_mutex_lock(&s_lock);
        if (status != dm.status) { dm.status = status; ++dm.serial; }
        if (status == 200) dm_receive_locked(reply + 4);
        free(reply);
    }
    return NULL;
}
