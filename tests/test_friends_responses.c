#include "../src/runtime_services.c"
#include <assert.h>

static char friends_csv[NP_FRIENDS_CSV_CAPACITY];
static char current_host[24];
static int frozen_race, left_room, connected_party;
int runtime_online_party_active(void) { return connected_party; }
int runtime_party_hosting(void) { return 0; }
int runtime_party_server_enabled(void) { return 0; }
int runtime_party_server_admit(const char *sid) { (void)sid; return 0; }
int runtime_party_server_create(const char *sid) { (void)sid; return 1; }
int runtime_party_server_join(const char *sid) { (void)sid; return 1; }
void runtime_friends_notice(int kind, const char *name) { (void)kind; (void)name; }
void runtime_room_mode_joined(const char *sid) { (void)sid; }
void runtime_room_mode_hosting(void) {}
void runtime_public_itemless_guest_left(const char *sid) { (void)sid; }
void runtime_public_itemless_refused(int refused) { (void)refused; }
int runtime_room_mode_race_frozen(void) { return frozen_race; }
void runtime_room_mode_left(void) { ++left_room; }
void runtime_room_mode_host_name(char out[24]) { snprintf(out, 24, "%s", current_host); }
const char *runtime_np_get_friends_csv(void) { return friends_csv; }
const char *runtime_np_get_online_name(void) { return "LocalPlayer"; }
uint64_t runtime_np_calculate_account_id(const char *name) {
    uint64_t hash = 1;
    while (*name) hash = hash * 31 + (unsigned char)*name++;
    return hash;
}
void runtime_net_trace(const char *format, ...) { (void)format; }

int main(void) {
    char sessions[] = "/tmp/ctr-session-test-XXXXXX";
    assert(mkdtemp(sessions));
    assert(!setenv("BB_SESSIONS_DIR", sessions, 1));
    char short_path[8], member_path[512];
    assert(!session_members_path("HostPlayer", short_path, sizeof short_path));
    assert(session_members_path("HostPlayer", member_path, sizeof member_path));
    private_room_active(1); connected_party=1;
    write_active_session("cusa13795-session-HostPlayer");
    char session_path[512];snprintf(session_path,sizeof session_path,"%s/LocalPlayer.session",sessions);
    remove_active_session();
    assert(s_private_room && !left_room && !access(session_path,F_OK));
    connected_party=0; frozen_race = 1;
    remove_active_session();
    assert(s_private_room && !left_room);
    frozen_race = 0;
    remove_active_session();
    assert(!s_private_room && left_room == 1 && access(session_path,F_OK)==-1);
    /* Leaving a session drops the local user from its member list (a party guest that left). */
    assert(record_session_member("cusa13795-session-HostPlayer") == 1);
    char mnames[8][64];
    uint64_t maccs[8];
    assert(read_session_members("cusa13795-session-HostPlayer", mnames, maccs, 8) == 1);
    WebApiReq leave = {0};
    leave.method = 3;
    snprintf(leave.path, sizeof leave.path, "/v1/sessions/cusa13795-session-HostPlayer/members/me");
    free(get_webapi_response_for_req(&leave));
    assert(read_session_members("cusa13795-session-HostPlayer", mnames, maccs, 8) == 0);
    assert(!rmdir(sessions));
    assert(!unsetenv("BB_SESSIONS_DIR"));
    assert(queue_invite("cusa13795-session-HostPlayer", "HostPlayer", 1000));
    s_invite.taken = 1;
    s_invite.next_offer = 1010;
    assert(!queue_invite("cusa13795-session-HostPlayer", "HostPlayer", 1001));
    assert(s_invite.taken && s_invite.next_offer == 1010 && s_invite.expires == 1240);
    s_invite.active = 0;
    strcpy(current_host, "HostPlayer");
    assert(!queue_invite("cusa13795-session-HostPlayer", "HostPlayer", 1002));
    assert(!s_invite.active);
    current_host[0] = 0;
    assert(queue_invite("cusa13795-session-HostPlayer", "HostPlayer", 1003));
    const int counts[] = {0, 1, 32, RF_MAX_FRIENDS};
    for (unsigned c = 0; c < sizeof counts / sizeof counts[0]; ++c) {
        size_t pos = 0;
        friends_csv[0] = 0;
        for (int i = 0; i < counts[c]; ++i)
            pos += snprintf(friends_csv + pos, sizeof friends_csv - pos,
                            "%sFriend%010d", i ? "," : "", i);
        char *responses[] = {generate_friends_json(), generate_profiles_json(""),
                             generate_friend_online_id_lists_json()};
        for (unsigned i = 0; i < sizeof responses / sizeof responses[0]; ++i) {
            assert(responses[i]);
            puts(responses[i]);
            free(responses[i]);
        }
    }
}
