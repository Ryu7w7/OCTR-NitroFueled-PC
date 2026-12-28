// Synthetic image checks; an optional loaded image verifies locally owned game files.
#include "../gpu/shim/bbport_graphics_tab.cpp"
#include <cassert>
#include <fstream>
#include <iterator>
#include <utility>

extern "C" {
int runtime_graphics_tab_ready = 0;
int runtime_port_archive_plain = 0;
unsigned long long tt_pid = 0;
float tt_seconds = 0;
int tt_watched = 0, tt_has_run = 1;
std::string tt_name;
void runtime_ttrun_focus(unsigned long long pid, const char* name, float seconds) { tt_pid = pid; tt_seconds = seconds; tt_name = name ? name : ""; }
int runtime_ttrun_watch(void) { return tt_has_run && ++tt_watched; }
int tt_kept = 0, gh_listed = 0, gh_named = 0, gh_names = 0, gh_picked = -1;
void* tt_screen = nullptr;
int runtime_ttrun_keep(void) { return tt_has_run && ++tt_kept; }
void runtime_online_mode_leaderboards(void* project) { tt_screen = project; }
void runtime_replay_ghost_list(void*, void*) { ++gh_listed; }
void runtime_replay_ghost_name(int on) { gh_named = on; gh_names += on; }
void runtime_replay_ghost_pick(int on) { gh_picked = on; }
void runtime_restart() {}
extern "C" const char* runtime_text(const char* english) { return english; }
}
namespace BbOverlay {
void QuitGame() {}
}
namespace BbSettings {
bool render_size_pending = false, resolution_pending = false;
Values& Get() { static Values values; return values; }
void Save() {}
bool RenderSizeNeedsRestart() { return render_size_pending; }
bool ResolutionNeedsRestart() { return resolution_pending; }
bool UltrawideAvailable() { return false; }
void SetUltrawide(bool) {}
bool Fsr4Available() { return true; }
}

static void check(std::vector<u8> image, u64 shift) {
    using namespace BbGraphicsTab;
    const u64 sites[] = {Open2 - shift, Hide, Show, LanguageItemEvent - shift, LoadMap2 - shift};
    runtime_graphics_tab_ready = 0;
    // Invalid helper code must leave all detour sites unchanged.
    const auto original = image;
    image[Release - shift] ^= 1;
    PatchImage(image.data(), image.size());
    assert(!runtime_graphics_tab_ready);
    for (u64 site : sites) assert(!std::memcmp(image.data() + site, original.data() + site, 16));
    image = original;
    // A mismatched read-only default is rejected before any writes.
    image[LoadMap2 - shift + 0x41] ^= 1;
    PatchImage(image.data(), image.size());
    assert(!runtime_graphics_tab_ready);
    image = original;
    BbSettings::Get().graphics_tab = false;
    PatchImage(image.data(), image.size());
    assert(!runtime_graphics_tab_ready && image == original);
    BbSettings::Get().graphics_tab = true;
    PatchImage(image.data(), 16);
    assert(!runtime_graphics_tab_ready && image == original);
    PatchImage(image.data(), image.size());
    assert(runtime_graphics_tab_ready && code_shift == shift);
    assert(string_pin_default == (shift ? 0x1df8cd0 : 0x1df8d10));
    for (u64 site : sites) {
        assert(image[site] == 0x48 && image[site + 1] == 0xb8);
        assert(image[site + 10] == 0xff && image[site + 11] == 0xe0);
    }
}

static int native_events;
static u64 PS4_SYSV_ABI native_event(void*,void*,void*,void*,void*,void*) { ++native_events; return 17; }
static u64 PS4_SYSV_ABI event_type(void*) { return 123; }
static void controls_test() {
    using namespace BbGraphicsTab;
    // Native cloned placeables have no name. Recognition must survive layout changes
    // and must leave Privacy and the five ordinary Options buttons alone.
    alignas(8) u8 group[0x100] = {}, buttons[7][0x100] = {};
    *reinterpret_cast<float*>(group+0x60) = 510;
    *reinterpret_cast<float*>(group+0x64) = -9;
    u8 readback[sizeof(group)] = {};
    if (!SafeRead(group, readback, sizeof(group))) { std::perror("SafeRead"); assert(false); }
    for (int i = 0; i < 7; ++i) {
        *reinterpret_cast<u64*>(buttons[i]+0x40) = reinterpret_cast<u64>(group);
        *reinterpret_cast<u64*>(buttons[i]+0x50) = reinterpret_cast<u64>(i ? buttons[i-1] : group);
        assert(IsTab(buttons[i], "test") == (i == 5));
    }
    *reinterpret_cast<float*>(buttons[5]+0x60) = 36;
    *reinterpret_cast<float*>(buttons[5]+0x64) = 315;
    assert(IsTab(buttons[5], "test"));
    group[0x64] = 1; // Another menu with the same number of siblings is not Options.
    assert(!IsTab(buttons[5], "test"));
    assert(!IsTab(nullptr, "test"));
    auto& v = BbSettings::Get();
    v.render_res = 0;
    assert(Row(0, -1) == "2160p");
    assert(Row(0, 1) == "480p");
    v.aspect_ratio = BbSettings::Aspect16x9;
    assert(Row(1, -1) == "32:9");
    assert(v.aspect_w == 5120 && v.aspect_h == 1440);
    assert(Row(1, 1) == "16:9");
    assert(Row(1, 1) == "16:10");
    assert(v.aspect_w == 1920 && v.aspect_h == 1200);
    assert(Row(1, 1) == "21:9");
    assert(v.aspect_w == 3440 && v.aspect_h == 1440);
    assert(Description(1).find("16:10") != std::string::npos);
    v.temporal = 0;
    Row(2, -1); assert(v.temporal == BbSettings::TemporalCount-1);
    Row(2, 1); assert(v.temporal == 0);
    v.dlss_quality = 0; Row(3, -1); assert(v.dlss_quality == 5);
    v.fps_limit = 30; Row(6, -1); assert(v.fps_limit == 0);
    Row(6, 1); assert(v.fps_limit == 30);
    v.fps_limit = 60; assert(Row(6, 1) == "72");
    assert(Row(6, 1) == "90");
    assert(Row(6, 1) == "120");
    // A limit off the list (the launcher's Custom, e.g. 75) stays in the cycle for the session.
    v.fps_limit = 75; assert(Row(6, 0) == "75");
    assert(Row(6, 1) == "90");
    assert(Row(6, -1) == "75");
    assert(Row(6, -1) == "72");
    v.fps_limit = 300; assert(Row(6, 0) == "300");
    assert(Row(6, 1) == "Off");
    assert(Row(6, -1) == "300");
    assert(Row(6, -1) == "240");
    unsigned char item[0x38] = {}, list_item[0x80] = {};
    rows.assign(8, 0); rows[7] = reinterpret_cast<u64>(item);
    list_items.assign(8, 0); list_items[7] = reinterpret_cast<u64>(list_item);
    *reinterpret_cast<u32*>(list_item+0x18) = 0xf;
    ShowRow(rows[7], false); assert(list_item[0x18] == 7);
    ShowRow(rows[7], true); assert(list_item[0x18] == 15);
    std::vector<u8> memory(0x2bf0000); // (the Tacho options are read at 0x2beeffd)
    image = memory.data();
    *reinterpret_cast<u64*>(image+InputEventMeta) = 123;
    void* vtable[] = {reinterpret_cast<void*>(event_type)};
    unsigned char event[32] = {};
    *reinterpret_cast<void***>(event) = vtable;
    *reinterpret_cast<u32*>(event+0x18) = 9;
    language_item_original = native_event;
    guest_ui_thread = std::this_thread::get_id();
    RequestRefresh();
    std::thread wrong_thread([] { PollRefresh(); });
    wrong_thread.join();
    assert(refresh_requested); // Never touch guest objects from the SDL/render thread.
    PollRefresh();
    assert(!refresh_requested); // An idle input poll refreshes the page without a UI event.
    RequestRefresh(); // Closing ImGui queues work for the guest UI thread.
    assert(LanguageItemHook(item,event,nullptr,nullptr,nullptr,nullptr) == 17);
    assert(native_events == 1 && !refresh_requested); // Refresh keeps native Back handling.
    assert(rows.empty() && list_items.empty());
    RequestRefresh();
    PollRefresh();
    assert(refresh_requested); // Closed pages no longer expose guest pointers.
    refresh_requested = false;
    alignas(8) u8 anchor[0x120] = {}, selector[0x120] = {}, button[0x120] = {};
    alignas(8) u8 root[0x120] = {}, table[0x28] = {};
    u64 children[] = {reinterpret_cast<u64>(selector),reinterpret_cast<u64>(button)};
    *reinterpret_cast<u64*>(item+0x10) = reinterpret_cast<u64>(anchor);
    *reinterpret_cast<u64*>(anchor+0x40) = reinterpret_cast<u64>(selector);
    *reinterpret_cast<u64*>(selector+0x40) = reinterpret_cast<u64>(root);
    *reinterpret_cast<const char**>(selector+0x28) = "BbGraphicsNativeSelector";
    *reinterpret_cast<const char**>(button+0x28) = "BbGraphicsNativeRestart";
    *reinterpret_cast<u64*>(root+0x48) = reinterpret_cast<u64>(table);
    *reinterpret_cast<u32*>(table+0x10) = 2;
    *reinterpret_cast<u64*>(table+0x20) = reinterpret_cast<u64>(children);
    auto controls = Controls(reinterpret_cast<u64>(item));
    assert(controls.selector == children[0] && controls.button == children[1]);
    // The native asset replaces the old text subtree; bind directly to its instance.
    *reinterpret_cast<u64*>(item+0x10) = reinterpret_cast<u64>(selector);
    controls = Controls(reinterpret_cast<u64>(item));
    assert(controls.selector == children[0] && controls.button == children[1]);
    assert(FindNativeChild(controls.root,"BbGraphicsNativeRestart") == children[1]);
    alignas(8) u8 instances[0x40] = {}, title[0x120] = {}, value[0x120] = {};
    u64 instance_values[] = {0, reinterpret_cast<u64>(selector),
        reinterpret_cast<u64>(title), reinterpret_cast<u64>(value)};
    *reinterpret_cast<const char**>(title+0x28) = "[NameText]";
    *reinterpret_cast<const char**>(value+0x28) = "[ItemText]";
    *reinterpret_cast<u64*>(selector+0x10) = reinterpret_cast<u64>(instances);
    *reinterpret_cast<u32*>(instances+0x10) = sizeof(instance_values);
    *reinterpret_cast<u64*>(instances+0x18) = reinterpret_cast<u64>(instance_values);
    u64 instance_keys[] = {0, 0x1100, 0x2200, 0x3300};
    *reinterpret_cast<u64*>(instances+0x28) = reinterpret_cast<u64>(instance_keys);
    assert(NativeInstance(children[0], 0x2200) == reinterpret_cast<u64>(title));
    assert(NativeInstance(children[0], 0x3300) == reinterpret_cast<u64>(value));
    assert(NativeInstance(children[0], 0x4400) == 0);
    assert(FindNativeChild(children[0], "[NameText]") == reinterpret_cast<u64>(title));
    assert(FindNativeChild(children[0], "[ItemText]") == reinterpret_cast<u64>(value));
    assert(FindNativeChild(children[0], "absent") == 0); // Map includes itself.
    *reinterpret_cast<u32*>(instances+0x10) = 8193;
    assert(FindNativeChild(children[0], "[NameText]") == 0);
    *reinterpret_cast<u32*>(instances+0x10) = sizeof(instance_values);
    UpdateWidgets(reinterpret_cast<u64>(item),RestartRow);
    assert(*reinterpret_cast<float*>(selector+0xe0) == 0);
    assert(*reinterpret_cast<float*>(button+0xe0) == 1);
    ShowRow(reinterpret_cast<u64>(item),false);
    assert(*reinterpret_cast<float*>(root+0xe0) == 0);
    ShowRow(reinterpret_cast<u64>(item),true);
    assert(*reinterpret_cast<float*>(root+0xe0) == 1);
    for (float width : {1920.0f, 2560.0f, 3840.0f}) {
        *reinterpret_cast<float*>(root+0x90) = width;
        *reinterpret_cast<float*>(root+0x94) = 1080;
        PlaceDescription(reinterpret_cast<u64>(value), reinterpret_cast<u64>(root));
        const float text_width = *reinterpret_cast<float*>(value+0x90);
        assert(*reinterpret_cast<float*>(value+0x60)-text_width/2 == 64);
        assert(*reinterpret_cast<float*>(value+0x64) == 950);
        assert(text_width <= width/2-128);
    }
    std::puts("Graphics controls tests passed");
    alignas(8) u8 viewport[0x120] = {}, scroll[0x120] = {};
    *reinterpret_cast<u64*>(root+0x40) = reinterpret_cast<u64>(scroll);
    *reinterpret_cast<u64*>(scroll+0x40) = reinterpret_cast<u64>(viewport);
    *reinterpret_cast<u32*>(viewport+0xc) = 0x48c002;
    UnclipGraphicsList(reinterpret_cast<u64>(root));
    assert(*reinterpret_cast<u32*>(viewport+0xc) == 0x48d000);
    assert(*reinterpret_cast<u32*>(scroll+0xc) == 0);
}

// The Leaderboards' row hook on code that runs: the moved start of the handler must leave the init event's class in rax
// (the game reads it there), and the focus, the records and Cross must reach runtime_ttrun.c.
static u64 PS4_SYSV_ABI row_event_type(void* event) { return *reinterpret_cast<u64*>(static_cast<u8*>(event) + 0x28); }
static void leaderboard_test(u64 shift) {
    using namespace BbGraphicsTab;
    constexpr std::size_t Size = 0x2ac0000;
    u8* code = static_cast<u8*>(AllocateCode(Size));
    assert(code);
    u8* at = code + LeaderboardItemEvent - shift;
    std::memcpy(at, LeaderboardItemCode, sizeof LeaderboardItemCode);
    const s32 displacement = s32(InitEventMeta) - s32(LeaderboardItemEvent - shift + 18);
    std::memcpy(at + 14, &displacement, 4);
    // mov rax,[rax]; pop rbx; pop r12; pop r14; pop r15; pop rbp; ret
    std::memcpy(at + 18, "\x48\x8b\x00\x5b\x41\x5c\x41\x5e\x41\x5f\x5d\xc3", 12);
    alignas(8) u8 metas[5][0x48] = {}; // init, gain focus, lose focus, another entry, input
    const u64 globals[] = {InitEventMeta, GainFocusMeta, LoseFocusMeta, LeaderboardEntryMeta, InputEventMeta};
    for (int i = 0; i < 5; ++i) *reinterpret_cast<u64*>(code + globals[i]) = reinterpret_cast<u64>(metas[i]);
    InstallLeaderboardRows(code, Size);
    assert(at[0] == 0x48 && at[1] == 0xb8 && at[10] == 0xff && at[11] == 0xe0);
    const auto handler = reinterpret_cast<VscFn>(at);
    void* vtable[] = {reinterpret_cast<void*>(row_event_type)};
    char names[2][16] = {"Ryu7w7", "venvs"};
    alignas(8) u8 rows_[2][0x108] = {}, entry[0xb8] = {}, placeable[0x40] = {}, project[0x60] = {};
    *reinterpret_cast<u64*>(placeable + 0x20) = reinterpret_cast<u64>(project);
    *reinterpret_cast<u64*>(project) = reinterpret_cast<u64>(code + ProjectVtable);
    const auto send = [&](int kind, int row, u64 at20 = 0, u32 at18 = 0) {
        alignas(8) u8 event[0x30] = {};
        *reinterpret_cast<void***>(event) = vtable;
        *reinterpret_cast<u32*>(event + 0x18) = at18;
        *reinterpret_cast<u64*>(event + 0x20) = at20;
        *reinterpret_cast<u64*>(event + 0x28) = reinterpret_cast<u64>(metas[kind]);
        return handler(rows_[row], event, placeable, nullptr, nullptr, nullptr);
    };
    for (int i = 0; i < 2; ++i) {
        *reinterpret_cast<u64*>(entry + 0x88) = reinterpret_cast<u64>(names[i]);
        *reinterpret_cast<u64*>(rows_[i] + 0x100) = 100 + i;
        *reinterpret_cast<float*>(entry + 0x98) = 96.5f + i;
        assert(send(0, i, reinterpret_cast<u64>(entry)) == reinterpret_cast<u64>(metas[0])); // rax kept
    }
    assert(!tt_pid);
    send(1, 0);
    assert(tt_pid == 100 && tt_seconds == 96.5f && tt_name == "Ryu7w7" && tt_screen == project);
    assert(send(4, 0, 0, 8) == 0 && tt_watched == 1);                                  // Cross: the run
    assert(send(4, 0, 0, 11) == 0 && tt_kept == 1);                                     // Triangle: the ghost
    assert(send(4, 1, 0, 8) == reinterpret_cast<u64>(metas[0]) && tt_watched == 1);   // a row without the focus
    assert(send(4, 0, 0, 1) == reinterpret_cast<u64>(metas[0]) && tt_watched == 1);   // down: the game's
    tt_has_run = 0;
    assert(send(4, 0, 0, 8) == reinterpret_cast<u64>(metas[0]));                       // no run: the game's
    tt_has_run = 1;
    *reinterpret_cast<u64*>(rows_[0] + 0x100) = 7;
    *reinterpret_cast<float*>(entry + 0x98) = 120.25f;
    send(3, 0, reinterpret_cast<u64>(entry));                                          // the list scrolled under the focus
    assert(tt_pid == 7 && tt_seconds == 120.25f);
    entry[0xb1] = 1;
    send(3, 0, reinterpret_cast<u64>(entry));                                          // a board of points
    assert(tt_seconds == 0.0f);
    send(1, 1);
    send(2, 0);                                                                        // the row left before: the new one stays
    assert(tt_pid == 101 && tt_seconds == 97.5f && tt_name == "venvs");
    send(2, 1);
    assert(!tt_pid);
    tt_watched = tt_kept = 0;
    tt_screen = nullptr;
    lb_rows.clear();
    std::puts("Leaderboards rows tests passed");
}

// Time Trial's ghost list: the two detours on code that runs, and which item and row are the kept ghost's.
static void ghost_list_test(u64 shift) {
    using namespace BbGraphicsTab;
    constexpr std::size_t Size = 0x2ac0000;
    u8* code = static_cast<u8*>(AllocateCode(Size));
    assert(code);
    u8 *list_code = code + GhostListFill - shift, *row_code = code + GhostRowEvent - shift;
    std::memcpy(list_code, GhostListCode, sizeof GhostListCode);
    // mov dword [rdx+0xc], 2; add rsp,0x78; pops; ret: a list it fills
    std::memcpy(list_code + 17, "\xc7\x42\x0c\x02\x00\x00\x00\x48\x83\xc4\x78\x5b\x41\x5c\x41\x5d\x41\x5e\x41\x5f\x5d\xc3", 22);
    std::memcpy(row_code, GhostRowCode, sizeof GhostRowCode);
    // xor byte [rdi+0x4c],1; add rsp,0x98; pops; ret: a row ticked
    std::memcpy(row_code + 20, "\x80\x77\x4c\x01\x48\x81\xc4\x98\x00\x00\x00\x5b\x41\x5c\x41\x5d\x41\x5e\x41\x5f\x5d\xc3", 22);
    alignas(8) u8 metas[2][0x48] = {};
    *reinterpret_cast<u64*>(code + InitEventMeta) = reinterpret_cast<u64>(metas[0]);
    *reinterpret_cast<u64*>(code + InputEventMeta) = reinterpret_cast<u64>(metas[1]);
    InstallGhostRows(code, Size);
    alignas(8) u8 list[0x28] = {}, self[0x60] = {}, item[0xa8] = {};
    const auto fill = reinterpret_cast<VscFn>(list_code), handler = reinterpret_cast<VscFn>(row_code);
    gh_listed = gh_names = 0, gh_picked = -1;
    fill(self, nullptr, list, nullptr, nullptr, nullptr);
    assert(gh_listed == 1);
    fill(self, nullptr, list, nullptr, nullptr, nullptr);   // full already: the game leaves it as it is
    assert(gh_listed == 1);
    void* vtable[] = {reinterpret_cast<void*>(row_event_type)};
    const auto send = [&](int kind, u32 type) {
        alignas(8) u8 event[0x30] = {};
        *reinterpret_cast<void***>(event) = vtable;
        *reinterpret_cast<u32*>(event + 0x18) = type;
        *reinterpret_cast<u64*>(event + 0x20) = kind ? 0 : reinterpret_cast<u64>(item);
        *reinterpret_cast<u64*>(event + 0x28) = reinterpret_cast<u64>(metas[kind]);
        handler(self, event, nullptr, nullptr, nullptr, nullptr);
    };
    send(0, 0);
    assert(gh_names == 1 && !gh_named);                     // the name is the player's only meanwhile
    item[0xa0] = 1;
    send(0, 0);
    item[0xa0] = 0, item[0x98] = 1;
    send(0, 0);
    assert(gh_names == 1);                                  // the player's own best, a challenge's: the game's
    self[0x4c] = 0;
    send(1, 5);
    assert(gh_picked == -1);
    self[0x4c] = 0;
    send(1, 8);
    assert(gh_picked == 1);
    send(1, 8);
    assert(gh_picked == 0);
    gh_picked = -1, self[0x4d] = 1;
    send(1, 8);
    self[0x4d] = 0, self[0x50] = 1;
    send(1, 8);
    assert(gh_picked == -1);
    std::puts("Ghost list tests passed");
}

int main(int argc, char** argv) {
    controls_test();
    ghost_list_test(0);
    ghost_list_test(0x10);
    leaderboard_test(0);
    leaderboard_test(0x10);
    using namespace BbGraphicsTab;
    image = nullptr; // (the images of the tests above are gone)
    auto& settings = BbSettings::Get();
    // controls_test changed other rows: start from their saved values.
    settings.startup_render_res = settings.render_res;
    settings.startup_temporal = settings.temporal;
    settings.startup_dlss_quality = settings.dlss_quality;
    settings.startup_output_res = settings.output_res;
    for (int g = 0; g < BbSettings::GamePatchCount; ++g)
        settings.startup_game_patches[g] = settings.game_patches[g].load();
    settings.aspect_ratio = BbSettings::Aspect16x9;
    settings.startup_aspect_ratio = BbSettings::Aspect16x9;
    settings.ultrawide = 1;
    assert(Row(1, 0) == "16:9");
    assert(Row(1, 1) == "16:10");
    assert(settings.aspect_w == 1920 && settings.aspect_h == 1200 && settings.ultrawide == 0);
    assert(NeedsRestart());
    assert(Row(1, 1) == "21:9");
    assert(settings.aspect_w == 3440 && settings.aspect_h == 1440);
    assert(Row(1, 1) == "32:9");
    assert(settings.aspect_w == 5120 && settings.aspect_h == 1440);
    assert(Row(1, 1) == "16:9");
    assert(!NeedsRestart());
    for (int temporal = 0; temporal < BbSettings::TemporalCount; ++temporal) {
        settings.temporal = temporal;
        assert(!NeedsRestart()); // Provider changes at the current render size are live.
    }
    settings.dlss_quality = (settings.startup_dlss_quality + 1) % BbSettings::DlssQualityCount;
    settings.output_res = (settings.startup_output_res + 1) % BbSettings::OutputCount;
    settings.fps_limit = 120;
    assert(!NeedsRestart());
    BbSettings::render_size_pending = true;
    assert(NeedsRestart());
    BbSettings::render_size_pending = false;
    BbSettings::resolution_pending = true;
    assert(NeedsRestart());
    BbSettings::resolution_pending = false;
    settings.game_patches[0] = !settings.startup_game_patches[0];
    assert(NeedsRestart());
    settings.game_patches[0] = settings.startup_game_patches[0];
    assert(!NeedsRestart());
    settings.native_live_graphics = true;
    for (int g : {0, 1}) {
        settings.game_patches[g] = !settings.startup_game_patches[g];
        assert(!NeedsRestart());
        settings.game_patches[g] = settings.startup_game_patches[g];
    }
    settings.game_patches[2] = !settings.startup_game_patches[2];
    assert(NeedsRestart());
    settings.game_patches[2] = settings.startup_game_patches[2];
    settings.native_live_graphics = false;
    settings.shad_live_graphics = true;
    for (int g : {0, 1}) {
        settings.game_patches[g] = !settings.startup_game_patches[g];
        assert(!NeedsRestart());
        settings.game_patches[g] = settings.startup_game_patches[g];
    }
    assert(Description(0).find("live") != std::string::npos);
    assert(Description(4).find("immediately") != std::string::npos);
    assert(Description(5).find("immediately") != std::string::npos);
    settings.native_scene_height = 1200;
    settings.native_resolution_requested = false;
    settings.temporal = BbSettings::TemporalDlss;
    settings.dlss_quality = 2;
    assert(Row(0, 0) == "1200p");
    assert(Row(0, 1) == "1440p");
    assert(settings.native_resolution_requested && settings.dlss_quality == 0);
    settings.SetRenderResolution(1); // ImGui uses the same mutation as the native row.
    assert(Row(0, 0) == "720p");
    settings.fps_limit = 90;
    assert(Row(6, 0) == "90");
    settings.model_lod = settings.startup_model_lod + 1;
    assert(NeedsRestart() && settings.GraphicsRestartRequired());
    settings.model_lod = settings.startup_model_lod;
    settings.ultrawide = 1;
    settings.SetAspectRatio(BbSettings::Aspect16x9);
    assert(settings.ultrawide == 0 && !settings.GraphicsRestartRequired());
    settings.shad_live_graphics = false;
    for (const auto& [width, height] : {std::pair{2560, 1600}, std::pair{2880, 1800}, std::pair{3840, 2400}}) {
        settings.SetAspectRatio(BbSettings::Aspect16x9);
        settings.aspect_w = width;
        settings.aspect_h = height;
        assert(Row(1, 1) == "16:10");
        assert(settings.aspect_w == width && settings.aspect_h == height);
    }
    assert(std::strcmp(TabLabel(21), "ﺍﻟﺮﺳﻮﻣﻴﺎﺕ") == 0);
    assert(std::strcmp(TabLabel(1), "Graphics") == 0);
    assert(std::strcmp(TabLabel(2), "Graphismes") == 0);
    if (argc == 3) {
        std::ifstream input(argv[1], std::ios::binary);
        assert(input);
        std::vector<u8> image{std::istreambuf_iterator<char>(input), {}};
        check(std::move(image), std::stoul(argv[2], nullptr, 16));
        return 0;
    }
    for (u64 shift : {0u, 0x10u}) {
        std::vector<u8> image(0x2af3000);
        const auto put = [&](u64 at, const void* bytes, std::size_t n) {
            std::memcpy(image.data() + at, bytes, n);
        };
        put(RegionQueryCall - shift, RegionQueryCode, sizeof(RegionQueryCode));
        for (u64 site : {Open2 - shift, LanguageItemEvent - shift, Intern - shift, Unref - shift})
            put(site, Open2Prologue, sizeof(Open2Prologue));
        for (u64 site : {Hide, Show, LoadMap2 - shift})
            put(site, PlaceablePrologue, sizeof(PlaceablePrologue));
        put(IconMaterial - shift, IconMaterialCode, sizeof(IconMaterialCode));
        put(PlayAnimation, PlayAnimationCode, sizeof(PlayAnimationCode));
        put(PinGetter, "\x48\x89\xf8\x48\x85\xf6\x74\x12", 8);
        put(StringPin, "\x55\x48\x89\xe5\x53\x50\x48\x89\xf0", 9);
        put(Release - shift, "\x48\x85\xff\x74\x05\xe9", 6);
        put(LoadMap2 - shift + 0x3e, "\x48\x8d\x0d", 3);
        const s32 displacement = (shift ? 0x1df8cd0 : StringPinDefault) - (LoadMap2 - shift + 0x45);
        put(LoadMap2 - shift + 0x41, &displacement, 4);
        check(std::move(image), shift);
    }
}
