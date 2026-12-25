// SPDX-License-Identifier: GPL-2.0-or-later
#include "bbport_low_latency.h"
#include "bbport_overlay.h"
#include "bbport_overlay_d3d11.h"
#ifdef _WIN32
#include <imgui_impl_dx11.h>
#endif
#include "bbport_graphics_tab.h"

#include <algorithm>
#include <atomic>
#include <cctype>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <deque>
#include <mutex>
#include <string>
#include <thread>
#include <unordered_map>

#include <SDL3/SDL.h>
#include <cstdlib>
#include <cstring>
#include <ctime>
#include <filesystem>
#include <fstream>
#include <memory>
#include <vector>
#include <miniz.h>
#include "bbport_perf.h"
#include "bbport_settings.h"
#include "bbport_rtl.h"
#include "bbport_voice.h"
#include "../../src/runtime_friends.h"
#include "../../src/runtime_http.h"
#include "../../src/runtime_spectate.h"
#include "../../src/runtime_chat.h"
#include "../../src/runtime_name_colors.h"
#include "../../src/runtime_replay_list.h"
#include "../../src/runtime_time_text.h"
#include "../../src/runtime_net_ping.h"
#include "../../src/runtime_avatars.h"
#include "../../src/runtime_party_room.h"
extern "C" int runtime_room_members(char out[][24], int max);   // src/runtime_public_itemless.c: the party's roster
#include <cctype>
#include <map>
#include "imgui.h"
#include "imgui_internal.h" // RegisterUserTexture: the trophy pictures
#include "imgui_impl_vulkan.h"
#include "video_core/renderer_vulkan/vk_instance.h"
#include "video_core/renderer_vulkan/vk_scheduler.h"

// DejaVu Sans (Cyrillic), embedded (third_party/fonts, Bitstream Vera license).
#ifdef _WIN32
asm(".section .rdata,\"dr\"\n"
    ".balign 16\n"
    ".global bb_font_ttf\n"
    "bb_font_ttf:\n"
    ".incbin \"" BB_FONT_PATH "\"\n"
    ".global bb_font_ttf_end\n"
    "bb_font_ttf_end:\n"
    ".text\n");
#else
asm(".section .rodata\n"
    ".balign 16\n"
    ".hidden bb_font_ttf\n"
    ".global bb_font_ttf\n"
    "bb_font_ttf:\n"
    ".incbin \"" BB_FONT_PATH "\"\n"
    ".hidden bb_font_ttf_end\n"
    ".global bb_font_ttf_end\n"
    "bb_font_ttf_end:\n"
    ".previous\n");
#endif
extern "C" const unsigned char bb_font_ttf[];
// src/runtime.h: a private room's member for the list by team
struct TeamLobbyMember {
    char name[40];
    int team, ready, local;
};
extern "C" int runtime_online_team_lobby(TeamLobbyMember* out, int max, int* teams);
// 1 while the online RANKED Mode Select screen shows (src/runtime_online_mode.c): the rules notice shows there only.
extern "C" int runtime_online_mode_select_screen(void);
// The rules notice's texts from RyuNET (src/runtime_ranked.c, the server's ranked_rules.go, edited in its admin
// panel): the rules' count, 0 none to show, -1 no answer yet (the built-in Polswid notice below).
extern "C" int runtime_ranked_rules(char* title, size_t title_size, char* subtitle, size_t subtitle_size, int* kinds,
                                    char (*texts)[1280], int max);
// Elimination mode's notices (src/runtime_elimination.c): 1 while one shows; NULL buffers only ask that.
extern "C" int runtime_elimination_banner(char* title, size_t title_size, char* detail, size_t detail_size,
                                          float* age, int* won);
// Elimination mode's spectator (src/runtime_elimination.c): 1 while the player out watches; the racer watched.
extern "C" int runtime_free_camera_on(void);
extern "C" int runtime_free_camera_legend(int* follow);  // Tacho: src/runtime_free_camera.c
extern "C" int runtime_free_camera_recording(float* seconds_so_far);  // flyby takes: src/runtime_free_camera.c
extern "C" int runtime_elimination_spectator(char* name, size_t size, int* place, int* lap, int* wide_on);
struct FriendPictureRow {  // Tacho: src/runtime.h (the invite list's rows, runtime_online_mode.c)
    char name[40];
    float x0, y0, x1, y1;
    int shown;
};
extern "C" int runtime_friend_rows(FriendPictureRow* out, int max);
struct OnlinePlayerCard {  // Tacho: src/runtime.h (runtime_online_mode.c)
    char name[32];
    char tier[64];
    char rank_word[32];
    int tier_index, mmr, position, placements, ready;
};
extern "C" int runtime_online_player_card(OnlinePlayerCard* out);
extern "C" int runtime_online_mode_choice(char* icon, size_t icon_size, char* title, size_t title_size, char* text,
                                          size_t text_size);
extern "C" int runtime_online_team_color(int team, unsigned char rgb[3], char* name, size_t size);
extern "C" int runtime_online_team_points(int team);   // the room's points so far, -1 none
extern "C" int runtime_online_player_points(const char* name, int teams[4]);   // a player's own points by team, 0 nobody has any
extern "C" void runtime_online_team_text(int which, int team, char* out, size_t size);   // 0 title, 1 hint
// The background Ranked search (src/runtime_ranked_queue.c): RankedTab and RankedQueueBanner.
extern "C" int runtime_ranked_queue_banner(int* state, int* mode, int* count, int* needed, int* seconds);
extern "C" int runtime_ranked_queue_banner_text(char* title, size_t title_size, char* detail, size_t detail_size);
extern "C" void runtime_ranked_queue_request(int what);   // 0/1 search Normal/Itemless, 2 cancel (game thread)
extern "C" int runtime_ranked_queue_available(void);      // 0 (the default): the search and its page are off
extern "C" int runtime_net_is_online(void);
extern "C" int runtime_public_match_active(void);
extern "C" int runtime_replay_race_active(void);   // a race running (time trial, bots, online), not a replay

extern "C" int runtime_online_team_draw(char names[][48], int max, int* next);   // the track draw: its tracks, 0 none
extern "C" const unsigned char bb_font_ttf_end[];

extern "C" void runtime_restart(void); // bb-probe (probe.c)
extern "C" const char* runtime_np_get_online_name(void); // the player's nickname (src/runtime_np_online.c)
extern "C" {
struct RuntimeVoiceMarker { char name[24]; float x, y, scale; int shown; }; // src/runtime.h
int runtime_voice_markers(struct RuntimeVoiceMarker* out, int max);  // src/runtime_replay_play.c
int runtime_voice_glyph(void); // 1: the game's fonts have the loudspeaker, the nickname shows it
}

namespace BbOverlay {

namespace {

std::mutex imgui_mutex; // the ImGui context: window thread (input) and present thread
bool initialized = false;
std::atomic<bool> menu_open{false};
// OpenMenu (a game thread): opened on the window thread.
std::atomic<bool> open_request{false};
bool quit_dialog_open = false; // guarded by imgui_mutex
bool dm_dialog_open = false; // guarded by imgui_mutex
// SacredFire: the ultrawide question at start (first start, or every start with ultrawide_ask).
std::atomic<bool> ultrawide_prompt{false};
bool ultrawide_prompt_checked = false;
std::atomic<bool> pad_rescan_requested{false}; // SacredFire: the menu's "Rescan controllers"
// SacredFire: what each controller port plays with now (runtime_pad.c's pad thread, SetPadStatus).
struct PadStatus {
    std::string name; // "" none, "keyboard", or the gamepad's name
    bool pressing = false;
};
std::mutex pad_status_mutex;
PadStatus pad_status[4];
bool l3_down = false, r3_down = false;
bool dirty = false; // Autosaved during editing, with a final flush on close.
float base_scale = 1.0f;

// The game's text dialog (ImeDialog, the character name), typed on the keyboard: drawn while it
// is open. In fullscreen the window title that showed it is not visible (issues #17, #19).
std::mutex prompt_mutex;
std::atomic<bool> prompt_active{false};
std::string prompt_title, prompt_text;

// v0.4: notices over the game (an unlocked trophy), one at a time, each for a few seconds, in the
// launcher's look: the trophy's picture, its grade, name and what it was for.
struct Notice {
    std::string title, name, detail;
    int kind = 0; // trophy grade: 1 bronze, 2 silver, 3 gold, 4 platinum, 0 unknown
    std::shared_ptr<std::vector<unsigned char>> rgba; // the picture, RGBA, icon_size x icon_size
    ImTextureData* texture = nullptr;                // made from rgba on the present thread
    std::chrono::steady_clock::time_point start{};
};
std::mutex notice_mutex;
std::deque<Notice> notices;
constexpr float kNoticeSeconds = 7.0f;
constexpr int kIconSize = 128;
std::vector<std::unique_ptr<ImTextureData>> notice_textures; // kept: a handful per session

/// An 8-bit, non-interlaced PNG (grey, RGB, grey+alpha, RGBA) to RGBA, scaled (box filter) to out_w x out_h.
bool DecodePngTo(const unsigned char* png, size_t size, std::vector<unsigned char>& out, int out_w, int out_h) {
    if (size < 33 || std::memcmp(png, "\x89PNG\r\n\x1a\n", 8) != 0) return false;
    auto be32 = [](const unsigned char* p) { return uint32_t(p[0]) << 24 | uint32_t(p[1]) << 16 | uint32_t(p[2]) << 8 | p[3]; };
    uint32_t w = 0, h = 0;
    int channels = 0;
    std::vector<unsigned char> idat;
    for (size_t at = 8; at + 12 <= size;) {
        const uint32_t len = be32(png + at);
        const unsigned char* type = png + at + 4;
        if (at + 12 + len > size) return false;
        const unsigned char* data = png + at + 8;
        if (!std::memcmp(type, "IHDR", 4) && len >= 13) {
            w = be32(data);
            h = be32(data + 4);
            const int depth = data[8], color = data[9], interlace = data[12];
            channels = color == 0 ? 1 : color == 2 ? 3 : color == 4 ? 2 : color == 6 ? 4 : 0;
            if (depth != 8 || interlace || !channels || !w || !h || w > 4096 || h > 4096) return false;
        } else if (!std::memcmp(type, "IDAT", 4)) {
            idat.insert(idat.end(), data, data + len);
        } else if (!std::memcmp(type, "IEND", 4)) {
            break;
        }
        at += 12 + len;
    }
    if (!channels || idat.empty()) return false;
    const size_t stride = size_t(w) * channels;
    std::vector<unsigned char> raw((stride + 1) * h);
    mz_ulong raw_size = mz_ulong(raw.size());
    if (mz_uncompress(raw.data(), &raw_size, idat.data(), mz_ulong(idat.size())) != MZ_OK || raw_size != raw.size()) return false;
    std::vector<unsigned char> pixels(stride * h);
    for (uint32_t y = 0; y < h; ++y) {
        const unsigned char filter = raw[y * (stride + 1)];
        const unsigned char* src = &raw[y * (stride + 1) + 1];
        unsigned char* row = &pixels[y * stride];
        const unsigned char* up = y ? &pixels[(y - 1) * stride] : nullptr;
        for (size_t x = 0; x < stride; ++x) {
            const int a = x >= size_t(channels) ? row[x - channels] : 0, b = up ? up[x] : 0,
                      c = up && x >= size_t(channels) ? up[x - channels] : 0;
            int v = src[x];
            switch (filter) {
            case 1: v += a; break;
            case 2: v += b; break;
            case 3: v += (a + b) / 2; break;
            case 4: {
                const int p = a + b - c, pa = std::abs(p - a), pb = std::abs(p - b), pc = std::abs(p - c);
                v += pa <= pb && pa <= pc ? a : pb <= pc ? b : c;
                break;
            }
            default: break;
            }
            row[x] = (unsigned char)v;
        }
    }
    // Box filter to out_w x out_h (trophy pictures are 240 x 240 -> kIconSize).
    out.assign(size_t(out_w) * out_h * 4, 0);
    for (int oy = 0; oy < out_h; ++oy) {
        for (int ox = 0; ox < out_w; ++ox) {
            const uint32_t x0 = uint64_t(ox) * w / out_w, x1 = std::max(x0 + 1, uint32_t(uint64_t(ox + 1) * w / out_w));
            const uint32_t y0 = uint64_t(oy) * h / out_h, y1 = std::max(y0 + 1, uint32_t(uint64_t(oy + 1) * h / out_h));
            uint32_t sum[4]{}, n = 0;
            for (uint32_t y = y0; y < y1; ++y) {
                for (uint32_t x = x0; x < x1; ++x, ++n) {
                    const unsigned char* px = &pixels[y * stride + x * channels];
                    const unsigned char r = px[0], g = channels >= 3 ? px[1] : px[0], bl = channels >= 3 ? px[2] : px[0];
                    const unsigned char al = channels == 4 ? px[3] : channels == 2 ? px[1] : 255;
                    sum[0] += r; sum[1] += g; sum[2] += bl; sum[3] += al;
                }
            }
            for (int k = 0; k < 4; ++k) out[(size_t(oy) * out_w + ox) * 4 + k] = (unsigned char)(sum[k] / n);
        }
    }
    return true;
}

bool DecodePng(const unsigned char* png, size_t size, std::vector<unsigned char>& out) {
    return DecodePngTo(png, size, out, kIconSize, kIconSize);
}

// Tacho: the players' Discord pictures (src/runtime_avatars.c; the server sends Discord's default
// one to players without a picture). Made into textures on the drawing thread, kept for the session.
constexpr int kAvatarSize = 64;
struct AvatarPicture {
    std::unique_ptr<ImTextureData> texture; // null: none to show (an initial in a circle instead)
};
std::map<std::string, AvatarPicture> avatar_pictures; // by lower-case nickname; imgui_mutex

void TakeAvatars() {
    char who[RA_NAME];
    unsigned char* png = nullptr;
    size_t size = 0;
    for (int n = 0; n < 8 && runtime_avatar_take(who, &png, &size); ++n) {  // a few per frame
        AvatarPicture& pic = avatar_pictures[who];
        std::vector<unsigned char> rgba;
        if (png && DecodePngTo(png, size, rgba, kAvatarSize, kAvatarSize)) {
            pic.texture = std::make_unique<ImTextureData>();
            pic.texture->Create(ImTextureFormat_RGBA32, kAvatarSize, kAvatarSize);
            std::memcpy(pic.texture->GetPixels(), rgba.data(), rgba.size());
            pic.texture->UsedRect = {0, 0, (unsigned short)kAvatarSize, (unsigned short)kAvatarSize};
            ImGui::RegisterUserTexture(pic.texture.get());
        }
        runtime_avatar_free(png);
    }
}

/// The player's picture in a circle of `size` pixels at the cursor (a line's height when 0), then
/// SameLine. Until it arrives, or with none, a coloured circle with the nickname's initial.
void Avatar(const char* name, float size = 0.0f) {
    if (!name || !*name) return;
    if (size <= 0.0f) size = ImGui::GetFrameHeight();
    std::string key(name);
    for (char& c : key) c = (char)std::tolower((unsigned char)c);
    auto it = avatar_pictures.find(key);
    if (it == avatar_pictures.end()) runtime_avatar_want(name);
    const ImVec2 p = ImGui::GetCursorScreenPos();
    ImGui::Dummy(ImVec2(size, size));
    ImDrawList* dl = ImGui::GetWindowDrawList();
    const ImVec2 q(p.x + size, p.y + size), mid(p.x + size * 0.5f, p.y + size * 0.5f);
    if (it != avatar_pictures.end() && it->second.texture) {
        dl->AddImageRounded(ImTextureRef(it->second.texture->GetTexRef()), p, q, ImVec2(0, 0), ImVec2(1, 1),
                            IM_COL32_WHITE, size * 0.5f);
    } else {
        unsigned hash = 2166136261u;
        for (char c : key) hash = (hash ^ (unsigned char)c) * 16777619u;
        static const ImU32 colors[] = {IM_COL32(88, 101, 242, 255), IM_COL32(117, 126, 138, 255), IM_COL32(59, 165, 93, 255),
                                       IM_COL32(250, 166, 26, 255), IM_COL32(237, 66, 69, 255), IM_COL32(235, 69, 158, 255)};
        dl->AddCircleFilled(mid, size * 0.5f, colors[hash % 6]);
        char initial[2] = {(char)std::toupper((unsigned char)name[0]), 0};
        const ImVec2 t = ImGui::CalcTextSize(initial);
        dl->AddText(ImVec2(mid.x - t.x * 0.5f, mid.y - t.y * 0.5f), IM_COL32_WHITE, initial);
    }
    ImGui::SameLine();
}

// Tacho: fondo del menu (Insert / L3+R3): <BB_ART_DIR>/ctr-overlay-background.png (el lanzador pone BB_ART_DIR = su
// carpeta art). Se carga una vez, en el hilo que dibuja; sin archivo, el menu queda como siempre.
constexpr int kMenuBgW = 960, kMenuBgH = 540;
ImTextureData* MenuBackground() {
    static std::unique_ptr<ImTextureData> texture;
    static bool tried = false;
    if (tried) return texture.get();
    tried = true;
    const char* dir = std::getenv("BB_ART_DIR");
    if (!dir || !*dir) return nullptr;
    std::error_code ec;
    const std::filesystem::path file =
        std::filesystem::path(std::u8string(reinterpret_cast<const char8_t*>(dir))) / "ctr-overlay-background.png";
    const auto size = std::filesystem::file_size(file, ec);
    if (ec || size == 0 || size > (64u << 20)) return nullptr;
    std::ifstream in(file, std::ios::binary);
    std::vector<unsigned char> png(size_t(size), 0);
    if (!in.read(reinterpret_cast<char*>(png.data()), std::streamsize(png.size()))) return nullptr;
    std::vector<unsigned char> rgba;
    if (!DecodePngTo(png.data(), png.size(), rgba, kMenuBgW, kMenuBgH)) return nullptr;
    texture = std::make_unique<ImTextureData>();
    texture->Create(ImTextureFormat_RGBA32, kMenuBgW, kMenuBgH);
    std::memcpy(texture->GetPixels(), rgba.data(), rgba.size());
    texture->UsedRect = {0, 0, (unsigned short)kMenuBgW, (unsigned short)kMenuBgH};
    ImGui::RegisterUserTexture(texture.get());
    return texture.get();
}

/// La imagen detras del contenido de la ventana actual (recortada para llenarla sin deformarse), con una capa
/// oscura encima para que el texto se lea.
void DrawMenuBackground() {
    ImTextureData* bg = MenuBackground();
    if (!bg) return;
    ImDrawList* dl = ImGui::GetWindowDrawList();
    const ImVec2 p = ImGui::GetWindowPos(), sz = ImGui::GetWindowSize();
    if (sz.x <= 0.0f || sz.y <= 0.0f) return;
    const float win = sz.x / sz.y, img = float(kMenuBgW) / float(kMenuBgH);
    ImVec2 uv0(0.0f, 0.0f), uv1(1.0f, 1.0f);
    if (win > img) {   // ventana mas ancha: recorta arriba y abajo
        const float v = img / win;
        uv0.y = (1.0f - v) * 0.5f, uv1.y = 1.0f - uv0.y;
    } else {           // mas alta: recorta a los lados
        const float u = win / img;
        uv0.x = (1.0f - u) * 0.5f, uv1.x = 1.0f - uv0.x;
    }
    const float rounding = ImGui::GetStyle().WindowRounding;
    const ImVec2 q(p.x + sz.x, p.y + sz.y);
    // semitransparente: se ve el juego detras (ventana con fondo al 30 %, imagen al ~45 %, capa oscura suave)
    dl->AddImageRounded(ImTextureRef(bg->GetTexRef()), p, q, uv0, uv1, IM_COL32(255, 255, 255, 115), rounding);
    dl->AddRectFilled(p, q, IM_COL32(4, 18, 48, 105), rounding);   // un poco mas oscura: el texto claro resalta
}

/// The notice to draw now (its age in seconds), dropping finished ones. Present thread, with the
/// ImGui context: makes the picture's texture the first time.
Notice* CurrentNotice(float& age) {
    std::scoped_lock lock{notice_mutex};
    const auto now = std::chrono::steady_clock::now();
    while (!notices.empty()) {
        Notice& n = notices.front();
        if (n.start == std::chrono::steady_clock::time_point{}) {
            n.start = now;
        }
        age = std::chrono::duration<float>(now - n.start).count();
        if (age < kNoticeSeconds) {
            if (!n.texture && n.rgba && !n.rgba->empty()) {
                auto texture = std::make_unique<ImTextureData>();
                texture->Create(ImTextureFormat_RGBA32, kIconSize, kIconSize);
                std::memcpy(texture->GetPixels(), n.rgba->data(), n.rgba->size());
                texture->UsedRect = {0, 0, (unsigned short)kIconSize, (unsigned short)kIconSize};
                ImGui::RegisterUserTexture(texture.get());
                n.texture = texture.get();
                notice_textures.push_back(std::move(texture));
            }
            return &n;
        }
        notices.pop_front();
    }
    return nullptr;
}

// The launcher's palette (launcher/windows/launcher.cpp ApplyTheme).
const ImVec4 kMenuAccent{1.0f, 0.54f, 0.12f, 1.0f};
const ImVec4 kMenuGrey{0.86f, 0.89f, 0.95f, 1.0f};   // Tacho: 0.58/0.61/0.70 casi no se leia sobre el fondo transparente
const ImVec4 kMenuYellow{1.0f, 0.78f, 0.30f, 1.0f};
const ImVec4 kMenuText{0.92f, 0.93f, 0.96f, 1.0f};

void ApplyMenuTheme() {
    ImGuiStyle& st = ImGui::GetStyle();
    st.WindowRounding = 12.0f;
    st.ChildRounding = 8.0f;
    st.FrameRounding = 6.0f;
    st.PopupRounding = 8.0f;
    st.GrabRounding = 6.0f;
    st.TabRounding = 6.0f;
    st.ScrollbarRounding = 8.0f;
    st.WindowPadding = ImVec2(16.0f, 12.0f);
    st.FramePadding = ImVec2(10.0f, 5.0f);
    st.ItemSpacing = ImVec2(10.0f, 7.0f);
    st.WindowBorderSize = 1.0f;
    st.TabBarOverlineSize = 2.0f;
    st.SeparatorTextBorderSize = 2.0f;
    st.WindowTitleAlign = ImVec2(0.0f, 0.5f);
    ImVec4* c = st.Colors;
    const ImVec4 bg{0.067f, 0.075f, 0.102f, 0.96f}, panel{0.098f, 0.110f, 0.149f, 1.0f}, card{0.118f, 0.133f, 0.188f, 1.0f},
        frame{0.149f, 0.169f, 0.231f, 1.0f}, hover{0.184f, 0.208f, 0.314f, 1.0f}, active{0.220f, 0.251f, 0.388f, 1.0f},
        border{0.173f, 0.192f, 0.259f, 1.0f};
    c[ImGuiCol_Text] = kMenuText;
    c[ImGuiCol_TextDisabled] = ImVec4(0.78f, 0.83f, 0.92f, 1.0f);   // Tacho: antes 0.45/0.48/0.56 (no se veia)
    c[ImGuiCol_WindowBg] = bg;
    c[ImGuiCol_PopupBg] = panel;
    c[ImGuiCol_Border] = border;
    c[ImGuiCol_TitleBg] = ImVec4(0.16f, 0.11f, 0.24f, 1.0f);
    c[ImGuiCol_TitleBgActive] = ImVec4(0.16f, 0.11f, 0.24f, 1.0f);
    c[ImGuiCol_TitleBgCollapsed] = panel;
    c[ImGuiCol_FrameBg] = frame;
    c[ImGuiCol_FrameBgHovered] = hover;
    c[ImGuiCol_FrameBgActive] = active;
    c[ImGuiCol_Button] = frame;
    c[ImGuiCol_ButtonHovered] = hover;
    c[ImGuiCol_ButtonActive] = active;
    c[ImGuiCol_CheckMark] = kMenuAccent;
    c[ImGuiCol_SliderGrab] = kMenuAccent;
    c[ImGuiCol_SliderGrabActive] = ImVec4(1.0f, 0.63f, 0.26f, 1.0f);
    c[ImGuiCol_Header] = ImVec4(1.0f, 0.54f, 0.12f, 0.20f);
    c[ImGuiCol_HeaderHovered] = ImVec4(1.0f, 0.54f, 0.12f, 0.32f);
    c[ImGuiCol_HeaderActive] = ImVec4(1.0f, 0.54f, 0.12f, 0.45f);
    c[ImGuiCol_Separator] = border;
    c[ImGuiCol_Tab] = panel;
    c[ImGuiCol_TabHovered] = hover;
    c[ImGuiCol_TabSelected] = card;
    c[ImGuiCol_TabSelectedOverline] = kMenuAccent;
    c[ImGuiCol_TabDimmed] = panel;
    c[ImGuiCol_TabDimmedSelected] = card;
    c[ImGuiCol_ScrollbarBg] = ImVec4(0, 0, 0, 0);
    c[ImGuiCol_ScrollbarGrab] = hover;
    c[ImGuiCol_ResizeGrip] = ImVec4(0, 0, 0, 0);
    c[ImGuiCol_NavCursor] = kMenuAccent;
    c[ImGuiCol_PlotHistogram] = kMenuAccent;
}

/// A section title in the accent colour.
void MenuSection(const char* label) {
    ImGui::Spacing();
    ImGui::PushStyleColor(ImGuiCol_Text, kMenuAccent);
    char text[256];
    std::snprintf(text, sizeof(text), "\xE2\x97\x86  %s", label);   // Tacho: rombo antes de cada apartado
    ImGui::SeparatorText(text);
    ImGui::PopStyleColor();
}

// Tacho: el menu con una columna a la izquierda (icono + nombre de cada apartado) en vez de pestanas arriba, que ya
// no cabian. Cada apartado sigue siendo su bloque "if (SideTab(...)) { ... }": la columna se dibuja con los apartados
// que se registraron en el cuadro anterior (asi el contenido no cambia de orden ni de codigo).
struct SideTabs {
    std::vector<std::pair<std::string, std::string>> prev, cur;   // icono, nombre
    std::string selected;
};
SideTabs side_tabs;

bool SideTab(const char* icon, const char* label, bool bring_up = false) {
    side_tabs.cur.emplace_back(icon, label);
    if (bring_up) side_tabs.selected = label;
    if (side_tabs.selected.empty()) side_tabs.selected = label;
    return side_tabs.selected == label;
}

void DrawSideColumn(float width, float height) {
    ImGui::PushStyleColor(ImGuiCol_ChildBg, ImVec4(0.02f, 0.06f, 0.16f, 0.45f));
    ImGui::PushStyleVar(ImGuiStyleVar_ChildRounding, 10.0f * base_scale);
    ImGui::BeginChild("##side", ImVec2(width, height), ImGuiChildFlags_AlwaysUseWindowPadding, ImGuiWindowFlags_NoScrollbar);
    ImGui::PushStyleColor(ImGuiCol_Header, ImVec4(kMenuAccent.x, kMenuAccent.y, kMenuAccent.z, 0.85f));
    ImGui::PushStyleColor(ImGuiCol_HeaderHovered, ImVec4(kMenuAccent.x, kMenuAccent.y, kMenuAccent.z, 0.45f));
    ImGui::PushStyleColor(ImGuiCol_HeaderActive, ImVec4(kMenuAccent.x, kMenuAccent.y, kMenuAccent.z, 1.0f));
    ImGui::PushStyleVar(ImGuiStyleVar_SelectableTextAlign, ImVec2(0.0f, 0.5f));
    for (const auto& [icon, label] : side_tabs.prev) {
        char text[192];
        std::snprintf(text, sizeof(text), " %s   %s###side_%s", icon.c_str(), label.c_str(), label.c_str());
        if (ImGui::Selectable(text, side_tabs.selected == label, 0, ImVec2(0.0f, 36.0f * base_scale))) {
            side_tabs.selected = label;
        }
    }
    ImGui::PopStyleVar();
    ImGui::PopStyleColor(3);
    ImGui::EndChild();
    ImGui::PopStyleVar();
    ImGui::PopStyleColor();
}

/// Al final del cuadro: la columna del siguiente usa estos apartados; si el elegido ya no esta, el primero.
void SideTabsFinish() {
    bool found = false;
    for (const auto& entry : side_tabs.cur) found = found || entry.second == side_tabs.selected;
    if (!found && !side_tabs.cur.empty()) side_tabs.selected = side_tabs.cur.front().second;
    side_tabs.prev.swap(side_tabs.cur);
    side_tabs.cur.clear();
}

// Present rate for the FPS counter.
std::chrono::steady_clock::time_point last_present{};
float frame_ms_avg = 0.0f;
// Heights of the corner counters last drawn (the ping counter goes under the FPS one, notices
// under both); the ping one is 0 while it is not shown.
float corner_fps_height = 0.0f, corner_ping_height = 0.0f;

float PixelDensity(SDL_WindowID id);

void SetOpen(bool value) {
    if (menu_open.exchange(value) == value) {
        return;
    }
    // The system cursor shows over the menu (window.cpp); ImGui learns where it is now, not at
    // the next motion: mouse motion is not passed on while the menu is closed.
    if (value) {
        if (SDL_Window* window = SDL_GetMouseFocus()) {
            float x = 0.0f, y = 0.0f;
            SDL_GetMouseState(&x, &y);
            const float density = PixelDensity(SDL_GetWindowID(window));
            ImGui::GetIO().AddMousePosEvent(x * density, y * density);
        }
    }
    if (!value) dm_dialog_open = false;
    if (!value && dirty) {
        dirty = false;
        BbSettings::Save();
        BbGraphicsTab::RequestRefresh();
    }
}

ImGuiKey KeyFromSdl(SDL_Keycode key) {
    switch (key) {
    case SDLK_TAB: return ImGuiKey_Tab;
    case SDLK_LEFT: return ImGuiKey_LeftArrow;
    case SDLK_RIGHT: return ImGuiKey_RightArrow;
    case SDLK_UP: return ImGuiKey_UpArrow;
    case SDLK_DOWN: return ImGuiKey_DownArrow;
    case SDLK_PAGEUP: return ImGuiKey_PageUp;
    case SDLK_PAGEDOWN: return ImGuiKey_PageDown;
    case SDLK_HOME: return ImGuiKey_Home;
    case SDLK_END: return ImGuiKey_End;
    case SDLK_DELETE: return ImGuiKey_Delete;
    case SDLK_BACKSPACE: return ImGuiKey_Backspace;
    case SDLK_SPACE: return ImGuiKey_Space;
    case SDLK_RETURN: return ImGuiKey_Enter;
    case SDLK_KP_ENTER: return ImGuiKey_KeypadEnter;
    case SDLK_ESCAPE: return ImGuiKey_Escape;
    case SDLK_LCTRL: return ImGuiKey_LeftCtrl;
    case SDLK_RCTRL: return ImGuiKey_RightCtrl;
    case SDLK_LSHIFT: return ImGuiKey_LeftShift;
    case SDLK_RSHIFT: return ImGuiKey_RightShift;
    case SDLK_LALT: return ImGuiKey_LeftAlt;
    case SDLK_RALT: return ImGuiKey_RightAlt;
    default: return ImGuiKey_None;
    }
}

ImGuiKey KeyFromGamepad(u8 button) {
    switch (button) {
    case SDL_GAMEPAD_BUTTON_SOUTH: return ImGuiKey_GamepadFaceDown;
    case SDL_GAMEPAD_BUTTON_EAST: return ImGuiKey_GamepadFaceRight;
    case SDL_GAMEPAD_BUTTON_WEST: return ImGuiKey_GamepadFaceLeft;
    case SDL_GAMEPAD_BUTTON_NORTH: return ImGuiKey_GamepadFaceUp;
    case SDL_GAMEPAD_BUTTON_DPAD_UP: return ImGuiKey_GamepadDpadUp;
    case SDL_GAMEPAD_BUTTON_DPAD_DOWN: return ImGuiKey_GamepadDpadDown;
    case SDL_GAMEPAD_BUTTON_DPAD_LEFT: return ImGuiKey_GamepadDpadLeft;
    case SDL_GAMEPAD_BUTTON_DPAD_RIGHT: return ImGuiKey_GamepadDpadRight;
    case SDL_GAMEPAD_BUTTON_LEFT_SHOULDER: return ImGuiKey_GamepadL1;
    case SDL_GAMEPAD_BUTTON_RIGHT_SHOULDER: return ImGuiKey_GamepadR1;
    case SDL_GAMEPAD_BUTTON_START: return ImGuiKey_GamepadStart;
    case SDL_GAMEPAD_BUTTON_BACK: return ImGuiKey_GamepadBack;
    default: return ImGuiKey_None;
    }
}

float PixelDensity(SDL_WindowID id) {
    SDL_Window* window = SDL_GetWindowFromID(id);
    const float density = window ? SDL_GetWindowPixelDensity(window) : 1.0f;
    return density > 0.0f ? density : 1.0f;
}

// Marks the settings dirty when a widget changed them.
template <typename T>
void Store(std::atomic<T>& target, T value, bool changed) {
    if (changed) {
        target = value;
        dirty = true;
    }
}

// The widget runs before `v` is read: in one call, the order the arguments are evaluated in is
// unspecified (GCC went right to left; clang, the Windows build, left to right stored the old value).
void Checkbox(const char* label, std::atomic<bool>& value) {
    bool v = value;
    const bool changed = ImGui::Checkbox(label, &v);
    Store(value, v, changed);
}

void Slider(const char* label, std::atomic<float>& value, float lo, float hi) {
    float v = value;
    const bool changed = ImGui::SliderFloat(label, &v, lo, hi, "%.2f");
    Store(value, v, changed);
}

void Hint(const char* text) {
    ImGui::SameLine();
    ImGui::TextDisabled("(?)");
    if (ImGui::BeginItemTooltip()) {
        ImGui::PushTextWrapPos(ImGui::GetFontSize() * 30.0f);
        ImGui::TextUnformatted(text);
        ImGui::PopTextWrapPos();
        ImGui::EndTooltip();
    }
}

// RyuNET friends (src/runtime_friends.c): the Friends tab and its notices.

const char* FriendResultText(const std::string& action, const char* word) {
    const std::string w = word;
    if (w == "sent") {
        return action == "invite" ? BbSettings::MenuText("Invitation sent to %s", "Приглашение отправлено: %s")
                                  : BbSettings::MenuText("Friend request sent to %s", "Запрос отправлен: %s");
    }
    if (w == "friends") return BbSettings::MenuText("%s is now your friend", "%s теперь ваш друг");
    if (w == "removed") return BbSettings::MenuText("Removed: %s", "Удалено: %s");
    if (w == "busy") return BbSettings::MenuText("%s has too many pending requests", "У %s слишком много запросов");
    if (w == "full") return BbSettings::MenuText("The friend list is full", "Список друзей заполнен");
    if (w == "unknown") return BbSettings::MenuText("No registered player is called %s", "Нет игрока с ником %s");
    if (w == "not_friends") return BbSettings::MenuText("%s is not your friend", "%s не ваш друг");
    if (w == "none") return BbSettings::MenuText("That request is gone", "Этого запроса больше нет");
    if (w == "refused") return BbSettings::MenuText("The server refused it", "Сервер отказал");
    return BbSettings::MenuText("Could not reach the server", "Сервер недоступен");
}

/// The player's picture from RyuNET (server avatar.go: their Discord or Steam picture, the account
/// linked first; 404 without one), kept for this session. Missing ones are asked again after 10 min.
struct PictureEntry {
    std::string png;
    std::chrono::steady_clock::time_point asked;
};
std::mutex picture_mutex;
std::unordered_map<std::string, PictureEntry> pictures;

bool PictureNick(const std::string& nick) {
    if (nick.size() < 3 || nick.size() > 16) return false;
    for (const char ch : nick) {
        if (!std::isalnum(static_cast<unsigned char>(ch)) && ch != '_' && ch != '-') return false;
    }
    return true;
}

std::string PlayerPicture(const std::string& nick) {
    std::string key = nick;
    for (char& ch : key) ch = static_cast<char>(std::tolower(static_cast<unsigned char>(ch)));
    const auto now = std::chrono::steady_clock::now();
    {
        std::scoped_lock lock{picture_mutex};
        const auto it = pictures.find(key);
        if (it != pictures.end() && (!it->second.png.empty() || now - it->second.asked < std::chrono::minutes(10))) {
            return it->second.png;
        }
    }
    std::string png;
    char* reply = nullptr;
    size_t reply_size = 0;
    const std::string target = "/ryunet/avatar?name=" + nick;
    if (runtime_ryunet_transfer("GET", target.c_str(), nullptr, 0, &reply, &reply_size, 1u << 20) == 200 && reply &&
        reply_size > 8 && !std::memcmp(reply, "PNG", 4)) {
        png.assign(reply, reply_size);
    }
    std::free(reply);
    std::scoped_lock lock{picture_mutex};
    if (pictures.size() > 256) pictures.clear();
    pictures[key] = PictureEntry{png, now};
    return png;
}

/// A friend's notice with their picture: asked in the background, the notice shows when it is
/// known (or without one).
void NotifyWithPicture(const std::string& title, const std::string& name, const std::string& detail, int kind) {
    if (!PictureNick(name)) {
        Notify(title, name, detail, kind, nullptr, 0);
        return;
    }
    std::thread([title, name, detail, kind] {
        const std::string png = PlayerPicture(name);
        Notify(title, name, detail, kind, png.empty() ? nullptr : png.data(), png.size());
    }).detach();
}

/// Friend notices: checked every frame. The menu's options leave out friends coming online, or
/// every notice from friends (the Invite button's own result still shows).
void PollFriends() {
    const auto& s = BbSettings::Get();
    // A newer release (run.py update_notice: BB_UPDATE_AVAILABLE), once, after the boot screens.
    static const auto started = std::chrono::steady_clock::now();
    static bool update_told = false;
    if (!update_told && std::chrono::steady_clock::now() - started > std::chrono::seconds(15)) {
        update_told = true;
        if (const char* tag = std::getenv("BB_UPDATE_AVAILABLE"); tag && *tag) {
            Notify(BbSettings::MenuText("Update available", "Доступно обновление"), tag,
                   BbSettings::MenuText("Update from the launcher", "Обновите через лаунчер"), 6, nullptr, 0);
        }
    }
    static bool privacy_sent = false;
    if (!privacy_sent) { // the server learns "appear offline" once per game
        privacy_sent = true;
        runtime_friends_set_hidden(s.friends_hide_me);
        runtime_party_server_set_closed(s.room_closed);
        runtime_spectate_set_share(s.spectate_share);
        runtime_chat_set_enabled(s.chat_enabled);
        runtime_chat_set_public(s.chat_public);
        runtime_chat_set_in_race(s.chat_in_race);
        runtime_chat_start();
        runtime_name_colors_start();
    }
    // The server administrators' messages: always shown, whatever the
    // friends options say.
    char message[RF_MESSAGE];
    while (runtime_friends_take_message(message)) {
        Notify(BbSettings::MenuText("Message from the server", "Сообщение сервера"), message, "", 7, nullptr, 0);
    }
    // The race's new host after the old one left mid-race: always shown (not a friends notice).
    char host[24];
    for (int self = 0; runtime_public_itemless_take_host_change(host, &self);) {
        runtime_avatar_want(host);
        NotifyWithPicture(BbSettings::MenuText("New host", "Новый хост"), host,
                          self ? BbSettings::MenuText("You are now the host", "Теперь вы хост")
                               : BbSettings::MenuText("is now the host", "теперь хост"), 5);
    }
    char name[RF_NAME];
    for (int kind; (kind = runtime_friends_take_event(name));) {
        const bool own = kind == RF_EVENT_INVITED || kind == RF_EVENT_NO_ONE_ONLINE ||
                         (kind >= RF_EVENT_ROOM_KICKED && kind <= RF_EVENT_KICKED_OUT);
        if ((s.friends_no_notices && !own) || (s.friends_hide_activity && kind == RF_EVENT_ONLINE)) {
            continue;
        }
        const char *title = "", *detail = "";
        std::string shown = name;
        switch (kind) {
        case RF_EVENT_DM:
            title = BbSettings::MenuText("Direct message", "Личное сообщение");
            detail = BbSettings::MenuText("Insert > Friends > chat icon", "Insert > Друзья > значок чата");
            break;
        case RF_EVENT_ONLINE:
            title = BbSettings::MenuText("Friend online", "Друг в сети");
            detail = BbSettings::MenuText("has come online", "в сети");
            break;
        case RF_EVENT_REQUEST:
            title = BbSettings::MenuText("Friend request", "Запрос в друзья");
            detail = BbSettings::MenuText("Menu (Insert / L3+R3) > Friends to accept",
                                          "Меню (Insert / L3+R3) > Друзья, чтобы принять");
            break;
        case RF_EVENT_INVITE:
            title = BbSettings::MenuText("Invitation", "Приглашение");
            detail = BbSettings::MenuText("invites you to their room: Menu > Friends > Join",
                                          "зовёт вас в свою комнату: Меню > Друзья > Войти");
            break;
        case RF_EVENT_INVITED: {
            // The game's Invite button: every friend online ("+N" for several).
            title = BbSettings::MenuText("Invitation sent", "Приглашение отправлено");
            if (name[0] == '+') {
                char count[64];
                std::snprintf(count, sizeof count, BbSettings::MenuText("%d friends", "друзей: %d"), std::atoi(name + 1));
                shown = count;
            }
            break;
        }
        case RF_EVENT_NO_ONE_ONLINE:
            title = BbSettings::MenuText("Invitation", "Приглашение");
            shown = BbSettings::MenuText("No friend online", "Нет друзей в сети");
            detail = BbSettings::MenuText("Add friends in Menu (Insert / L3+R3) > Friends",
                                          "Добавьте друзей: Меню (Insert / L3+R3) > Друзья");
            break;
        case RF_EVENT_ACCEPTED:
            title = BbSettings::MenuText("New friend", "Новый друг");
            detail = BbSettings::MenuText("accepted your request", "принял ваш запрос");
            break;
        // joining a room (src/runtime_party_room.h): name is its host
        case RF_EVENT_ROOM_CLOSED:
            title = BbSettings::MenuText("Closed group", "Закрытая группа");
            detail = BbSettings::MenuText("this player has their group closed: ask them for an invitation",
                                          "у этого игрока закрытая группа: попросите приглашение");
            break;
        case RF_EVENT_ROOM_KICKED:
            title = BbSettings::MenuText("Can't join yet", "Пока нельзя войти");
            detail = BbSettings::MenuText("kicked you: you can join again in a few seconds", "выгнал вас: войти снова можно через несколько секунд");
            break;
        case RF_EVENT_ROOM_FULL:
            title = BbSettings::MenuText("Room full", "Комната заполнена");
            detail = BbSettings::MenuText("has no free place in their room", "в комнате нет мест");
            break;
        case RF_EVENT_KICKED_OUT:
            title = BbSettings::MenuText("Kicked from the room", "Вас выгнали из комнаты");
            detail = BbSettings::MenuText("kicked you from their room", "выгнал вас из своей комнаты");
            break;
        default: continue;
        }
        if (kind == RF_EVENT_INVITED || kind == RF_EVENT_NO_ONE_ONLINE) {
            Notify(title, shown, detail, 5, nullptr, 0);
        } else {
            runtime_avatar_want(shown.c_str()); // the friends list's pictures: the notice shows it too
            NotifyWithPicture(title, shown, detail, 5);
        }
    }
}

constexpr ImVec4 kFriendGreen{0.36f, 0.85f, 0.47f, 1.0f};

/// A filled green dot (online) or a grey ring (offline), the height of a line of text.
void StatusDot(bool online) {
    const float size = ImGui::GetFontSize();
    const ImVec2 p = ImGui::GetCursorScreenPos();
    const ImVec2 centre(p.x + size * 0.5f, p.y + ImGui::GetFrameHeight() * 0.5f);
    ImDrawList* dl = ImGui::GetWindowDrawList();
    if (online) {
        dl->AddCircleFilled(centre, size * 0.3f, ImGui::GetColorU32(kFriendGreen));
    } else {
        dl->AddCircle(centre, size * 0.28f, ImGui::GetColorU32(kMenuGrey), 0, 1.5f * base_scale);
    }
    ImGui::Dummy(ImVec2(size, ImGui::GetFrameHeight()));
}

// The community's Discord server: bug reports, questions, ban appeals.
constexpr const char* kCommunityDiscord = "https://discord.gg/PAT5SJzdXw";

void CommunityDiscordLine(const char* why) {
    ImGui::TextDisabled("%s", why);
    ImGui::AlignTextToFramePadding();
    ImGui::TextUnformatted(kCommunityDiscord + 8); // without https://
    ImGui::SameLine();
    if (ImGui::SmallButton(BbSettings::MenuText("Open", "Открыть"))) SDL_OpenURL(kCommunityDiscord);
    ImGui::SameLine();
    if (ImGui::SmallButton(BbSettings::MenuText("Copy link", "Копировать"))) SDL_SetClipboardText(kCommunityDiscord);
}

// The Report tab's player (filled in by a search result's Report button in the Friends tab, which
// also brings that tab up).
char g_report_who[RF_NAME] = "";
bool g_show_report_tab = false;

// Report tab: a player, to the server's administrators.
void ReportSection(const RfView& view, char (&who)[RF_NAME]) {
    static int reason = 0;
    static char comment[RF_REPORT_COMMENT] = "";
    static bool sent_here = false;
    static const char* const reasons[] = {"cheating", "name", "chat", "behavior", "other"};
    MenuSection(BbSettings::MenuText("Report a player", "Пожаловаться на игрока"));
    ImGui::SetNextItemWidth(ImGui::GetFontSize() * 11.0f);
    ImGui::InputTextWithHint("##report_who", BbSettings::MenuText("Nickname", "Ник"), who, sizeof who);
    ImGui::SameLine();
    const char* labels[] = {BbSettings::MenuText("Cheating / hacks", "Читы / взлом"),
                            BbSettings::MenuText("Offensive name", "Оскорбительный ник"),
                            BbSettings::MenuText("Offensive chat", "Оскорбления в чате"),
                            BbSettings::MenuText("Behavior", "Поведение"), BbSettings::MenuText("Other reason", "Другое")};
    ImGui::SetNextItemWidth(ImGui::GetFontSize() * 11.0f);
    ImGui::Combo("##report_reason", &reason, labels, 5);
    ImGui::TextDisabled("%s", BbSettings::MenuText("Comment (optional): what happened, which track, when",
                                                   "Комментарий (необязательно): что случилось, трасса, когда"));
    ImGui::InputTextMultiline("##report_comment", comment, 301,
                              ImVec2(ImGui::GetFontSize() * 23.0f, ImGui::GetTextLineHeight() * 3.5f));
    ImGui::BeginDisabled(view.reporting || std::strlen(who) < 3);
    if (ImGui::Button(BbSettings::MenuText("Send report", "Отправить жалобу"))) {
        runtime_friends_report(who, reasons[reason], comment);
        sent_here = true;
    }
    ImGui::EndDisabled();
    const std::string result = view.report_result;
    if (view.reporting) {
        ImGui::TextDisabled("%s", BbSettings::MenuText("Sending...", "Отправка..."));
    } else if (sent_here && !result.empty()) {
        if (result == "sent") {
            ImGui::TextColored(kFriendGreen, "%s", BbSettings::MenuText("Report sent. Thank you: the administrators will review it.",
                                                                       "Жалоба отправлена. Спасибо: администраторы её рассмотрят."));
            who[0] = '\0';
            comment[0] = '\0';
            reason = 0;
        } else {
            const char* why = result == "already"   ? BbSettings::MenuText("You already reported this player today.", "Вы уже жаловались на этого игрока сегодня.")
                              : result == "limit"   ? BbSettings::MenuText("You have sent the most reports for today.", "Лимит жалоб на сегодня исчерпан.")
                              : result == "unknown" ? BbSettings::MenuText("No registered player has that nickname.", "Нет игрока с таким ником.")
                              : result == "self"    ? BbSettings::MenuText("You cannot report yourself.", "Нельзя пожаловаться на себя.")
                                                    : BbSettings::MenuText("The report could not be sent; try again later.", "Не удалось отправить жалобу; попробуйте позже.");
            ImGui::TextColored(ImVec4(1.0f, 0.45f, 0.40f, 1.0f), "%s", why);
        }
        if (result == "sent") sent_here = false; // the fields are cleared; the next report starts anew
    }
    ImGui::Spacing();
    CommunityDiscordLine(BbSettings::MenuText("Bugs, questions or a ban appeal: our Discord",
                                              "Ошибки, вопросы или обжалование бана: наш Discord"));
}

/// The players in the room the game talks to, with their round trip (src/runtime_net_ping.h), as
/// lines of text: in the Room tab and in the corner counter (show_ping). Their count.
int PingLines(bool pictures = false) {
    PingPeer peers[PING_MAX_PEERS];
    const int count = runtime_net_ping_view(peers, PING_MAX_PEERS);
    int older = 0;
    for (int i = 0; i < count; ++i) {
        const PingPeer& p = peers[i];
        if (p.ms == PING_OLDER_PORT) {
            ++older;
            continue;
        }
        const char* name = p.name[0] ? p.name : "...";
        if (pictures && p.name[0]) {   // Tacho: la foto de Discord del jugador (menu, apartado Sala)
            ImGui::AlignTextToFramePadding();
            Avatar(p.name);
        }
        if (p.ms == PING_NO_ANSWER) {
            ImGui::TextColored(kMenuGrey, "%s  -", name);
            continue;
        }
        const ImVec4 color = p.ms < 80 ? kFriendGreen : p.ms < 150 ? kMenuYellow : ImVec4{1.0f, 0.42f, 0.38f, 1.0f};
        ImGui::Text("%s", name);
        ImGui::SameLine();
        ImGui::TextColored(color, "%d ms", p.ms);
    }
    if (older) {
        ImGui::TextColored(kMenuGrey, BbSettings::MenuText("+%d with an older version (no ping)",
                                                           "+%d со старой версией (без пинга)"),
                           older);
    }
    return count;
}

bool InOnlineRoom() {
    PingPeer peers[PING_MAX_PEERS];
    return runtime_net_ping_view(peers, PING_MAX_PEERS) > 0;
}

// The chat of a room (src/runtime_chat.c).
std::atomic<bool> chat_typing{false}; // the keyboard is the chat's, with no menu open
std::atomic<bool> chat_closing{false}; // it was, and the key that closed it may still be down
bool chat_focus = false;
char chat_input[RC_SEND] = "";
RcLine chat_lines[RC_LINES];
int chat_line_count = 0, chat_status = RC_STATUS_OK;
unsigned chat_seen = 0;

bool ChatShowing() {
    return BbSettings::Get().chat_enabled && runtime_chat_available();
}

/// New lines since the last look; true when there are.
bool ChatRefresh() {
    if (const unsigned serial = runtime_chat_serial(); serial != chat_seen) {
        chat_seen = runtime_chat_view(chat_lines, RC_LINES, &chat_line_count, &chat_status);
        return true;
    }
    return false;
}

const char* ChatOwnName() {
    const char* me = std::getenv("BB_ONLINE_NAME");
    return me ? me : "";
}

void ChatLine(const RcLine& line) {
    const bool mine = !SDL_strcasecmp(line.nick, ChatOwnName());
    float own[3];
    const ImVec4 color = runtime_name_color(line.nick, own) ? ImVec4(own[0], own[1], own[2], 1.0f)
                         : mine                             ? kFriendGreen
                                                            : kMenuYellow;
    // The room's host: a crown before the name (DejaVu has the glyph; the room list shows one too).
    if (runtime_room_host_is(line.nick))
        ImGui::TextColored(color, "♛ %s:", line.nick);
    else
        ImGui::TextColored(color, "%s:", line.nick);
    ImGui::SameLine();
    if (!BbRtl::HasRtl(line.text)) {
        ImGui::TextWrapped("%s", line.text);
        return;
    }
    // Arabic, Persian, Hebrew: joined letters in display order (bbport_rtl.h), wrapped by words as TextWrapped
    // would, each line under the first.
    const float wrap = ImGui::GetCurrentWindow()->DC.TextWrapPos;
    const float x = ImGui::GetCursorPosX();
    const float right = wrap > 0.0f ? wrap : x + ImGui::GetContentRegionAvail().x;
    const float width = std::max(right - x, ImGui::GetFontSize() * 4.0f);
    const auto lines = BbRtl::WrapVisual(line.text, width, width,
                                         [](const std::string& s) { return ImGui::CalcTextSize(s.c_str()).x; });
    ImGui::BeginGroup();
    for (const std::string& text : lines) ImGui::TextUnformatted(text.c_str());
    ImGui::EndGroup();
}

/// The lines over the lobby, the races and the results, with no menu open. T writes (HandleEvent). During a race the
/// box keeps small and light: the last 4 lines, a fainter background.
void ChatBox() {
    ChatRefresh();
    const bool racing = runtime_chat_racing() != 0;
    const int kShown = racing ? 4 : 6;
    const ImGuiIO& io = ImGui::GetIO();
    const float em = ImGui::GetFontSize();
    const bool typing = chat_typing;
    // After 30 s with no new line and no typing only the "T: write" hint stays, without a background;
    // a new line or T brings the box back (user, 20/11).
    static unsigned box_seen = 0;
    static auto last_activity = std::chrono::steady_clock::now();
    const auto now = std::chrono::steady_clock::now();
    if (chat_seen != box_seen || typing) {
        box_seen = chat_seen;
        last_activity = now;
    }
    const bool idle = now - last_activity > std::chrono::seconds(30);
    ImGui::SetNextWindowPos(ImVec2(em, io.DisplaySize.y * 0.86f), ImGuiCond_Always, ImVec2(0.0f, 1.0f));
    ImGui::SetNextWindowBgAlpha(typing ? 0.80f : idle ? 0.0f : racing ? 0.22f : 0.40f);
    ImGuiWindowFlags flags = ImGuiWindowFlags_NoDecoration | ImGuiWindowFlags_AlwaysAutoResize |
                             ImGuiWindowFlags_NoFocusOnAppearing | ImGuiWindowFlags_NoSavedSettings;
    if (!typing) {
        flags |= ImGuiWindowFlags_NoInputs | ImGuiWindowFlags_NoNav;
    }
    ImGui::Begin("##chat", nullptr, flags);
    ImGui::PushTextWrapPos(em * 26.0f);
    for (int i = idle ? chat_line_count : std::max(0, chat_line_count - kShown); i < chat_line_count; ++i) {
        ChatLine(chat_lines[i]);
    }
    ImGui::PopTextWrapPos();
    if (typing) {
        if (chat_focus) {
            ImGui::SetKeyboardFocusHere();
            chat_focus = false;
        }
        ImGui::SetNextItemWidth(em * 26.0f);
        const bool enter = ImGui::InputTextWithHint("##chat_input", BbSettings::MenuText("Write a message", "Введите сообщение"),
                                                    chat_input, sizeof chat_input, ImGuiInputTextFlags_EnterReturnsTrue);
        if (enter || ImGui::IsKeyPressed(ImGuiKey_Escape)) {
            if (enter && chat_input[0]) {
                runtime_chat_send(chat_input);
            }
            chat_input[0] = '\0';
            chat_typing = false;
        }
    } else {
        ImGui::TextDisabled("%s", BbSettings::MenuText("T: write   L3+R3 > Room", "T: написать   L3+R3 > Комната"));
    }
    ImGui::End();
}

/// In the Room tab: the same chat for a controller, muting and reporting.
void ChatSection() {
    auto& s = BbSettings::Get();
    MenuSection(BbSettings::MenuText("Room chat", "Чат комнаты"));
    bool on = s.chat_enabled;
    if (ImGui::Checkbox(BbSettings::MenuText("Show the chat", "Показывать чат"), &on)) {
        Store(s.chat_enabled, on, true);
        runtime_chat_set_enabled(on);
    }
    if (!on) {
        return;
    }
    bool open_rooms = s.chat_public;
    if (ImGui::Checkbox(BbSettings::MenuText("Also in public lobbies", "Также в публичных лобби"), &open_rooms)) {
        Store(s.chat_public, open_rooms, true);
        runtime_chat_set_public(open_rooms);
    }
    bool races = s.chat_in_race;
    if (ImGui::Checkbox(BbSettings::MenuText("Also during races", "Также во время гонок"), &races)) {
        Store(s.chat_in_race, races, true);
        runtime_chat_set_in_race(races);
    }
    if (!runtime_chat_available()) {
        ImGui::TextDisabled("%s", s.chat_in_race
            ? BbSettings::MenuText("It works in rooms, from joining one until you leave it.",
                                   "Работает в комнатах: с момента входа и до выхода.")
            : BbSettings::MenuText("It works in rooms: in the lobby, and once you finish the race.",
                                   "Работает в комнатах: в лобби и после финиша."));
        return;
    }
    const bool fresh = ChatRefresh();
    const float em = ImGui::GetFontSize();
    ImGui::BeginChild("##chat_log", ImVec2(em * 27.0f, ImGui::GetTextLineHeightWithSpacing() * 8.0f), ImGuiChildFlags_Borders);
    for (int i = 0; i < chat_line_count; ++i) {
        ChatLine(chat_lines[i]);
    }
    if (fresh) {
        ImGui::SetScrollHereY(1.0f);
    }
    ImGui::EndChild();
    ImGui::SetNextItemWidth(em * 21.0f);
    bool send = ImGui::InputTextWithHint("##chat_menu", BbSettings::MenuText("Write a message", "Введите сообщение"), chat_input,
                                         sizeof chat_input, ImGuiInputTextFlags_EnterReturnsTrue);
    if (send) {
        ImGui::SetKeyboardFocusHere(-1);
    }
    ImGui::SameLine();
    send |= ImGui::Button(BbSettings::MenuText("Send", "Отправить"));
    if (send && chat_input[0]) {
        runtime_chat_send(chat_input);
        chat_input[0] = '\0';
    }
    if (chat_status != RC_STATUS_OK) {
        const char* why =
            chat_status == RC_STATUS_WAIT      ? BbSettings::MenuText("Too fast: wait a moment.", "Слишком быстро: подождите.")
            : chat_status == RC_STATUS_REFUSED ? BbSettings::MenuText("The chat does not let you in this room right now.",
                                                                      "Сейчас чат этой комнаты вам недоступен.")
                                               : BbSettings::MenuText("The message could not be sent.", "Не удалось отправить сообщение.");
        ImGui::TextColored(kMenuYellow, "%s", why);
    }
    ImGui::Spacing();
    // Who can be muted or reported: the players of the room and who wrote.
    std::vector<std::string> players;
    const auto add = [&](const char* nick) {
        if (nick[0] && SDL_strcasecmp(nick, ChatOwnName()) &&
            std::find(players.begin(), players.end(), nick) == players.end()) {
            players.emplace_back(nick);
        }
    };
    PingPeer peers[PING_MAX_PEERS];
    const int count = runtime_net_ping_view(peers, PING_MAX_PEERS);
    for (int i = 0; i < count; ++i) {
        add(peers[i].name);
    }
    for (int i = 0; i < chat_line_count; ++i) {
        add(chat_lines[i].nick);
    }
    if (!players.empty()) {
        ImGui::Spacing();
        ImGui::TextDisabled("%s", BbSettings::MenuText("Players in the chat", "Игроки в чате"));
    }
    for (const std::string& nick : players) {
        ImGui::PushID(nick.c_str());
        ImGui::TextUnformatted(nick.c_str());
        ImGui::SameLine(em * 11.0f);
        const bool muted = runtime_chat_muted(nick.c_str());
        if (ImGui::SmallButton(muted ? BbSettings::MenuText("Unmute", "Включить звук") : BbSettings::MenuText("Mute", "Заглушить"))) {
            runtime_chat_mute(nick.c_str(), !muted);
        }
        ImGui::SameLine();
        if (ImGui::SmallButton(BbSettings::MenuText("Report", "Пожаловаться"))) {
            std::snprintf(g_report_who, sizeof g_report_who, "%s", nick.c_str());
            g_show_report_tab = true;
        }
        ImGui::PopID();
    }
    ImGui::Spacing();
}


// The menu's Ranked page: the background search (runtime_ranked_queue.c), the same as the Online menu's button.
void RankedTab() {
    MenuSection(BbSettings::MenuText("Background Ranked search", "Фоновый поиск рейтингового матча"));
    int state = 0, mode = 0, count = 0, needed = 0, seconds = 0;
    const bool on = runtime_ranked_queue_banner(&state, &mode, &count, &needed, &seconds);
    if (on) {
        if (state == 2) {
            ImGui::TextWrapped("%s", BbSettings::MenuText("The match is ready: open Online > Ranked to join it.",
                                                          "Матч готов: откройте Онлайн > Рейтинг, чтобы войти."));
        } else {
            const char* format = mode ? BbSettings::MenuText("Searching Ranked Itemless: %d/%d players (%d:%02d)",
                                                             "Поиск рейтингового матча без предметов: %d/%d игроков (%d:%02d)")
                                      : BbSettings::MenuText("Searching Ranked Normal: %d/%d players (%d:%02d)",
                                                             "Поиск обычного рейтингового матча: %d/%d игроков (%d:%02d)");
            ImGui::TextWrapped(format, count, needed > 0 ? needed : count, seconds / 60, seconds % 60);
        }
        if (ImGui::Button(BbSettings::MenuText("Cancel the search", "Отменить поиск"))) runtime_ranked_queue_request(2);
    } else {
        const bool can = runtime_net_is_online() && !runtime_public_match_active();
        ImGui::BeginDisabled(!can);
        if (ImGui::Button(BbSettings::MenuText("Search Ranked Normal", "Искать обычный рейтинговый матч"))) runtime_ranked_queue_request(0);
        ImGui::SameLine();
        if (ImGui::Button(BbSettings::MenuText("Search Ranked Itemless", "Искать рейтинговый матч без предметов"))) runtime_ranked_queue_request(1);
        ImGui::EndDisabled();
        if (!can) ImGui::TextDisabled("%s", BbSettings::MenuText("Online only, and not during public matchmaking.",
                                                                  "Только онлайн и не во время публичного подбора."));
    }
    Hint(BbSettings::MenuText(
        "Look for a Ranked match while you play time trial, private rooms or races with bots; public matchmaking "
        "stays closed meanwhile. When enough players are waiting, the match is ready.",
        "Ищите рейтинговый матч, пока играете в гонку на время, приватные комнаты или с ботами; публичный подбор "
        "в это время закрыт. Когда наберётся достаточно игроков, матч готов."));
}

/// The host's part of the Room tab (src/runtime_party_room.h): who may join their group or private room, and a
/// Kick button by each player. Shown while this player owns the session they are in.
void RoomHostSection() {
    auto& s = BbSettings::Get();
    int server_closed = 0;
    if (!runtime_party_server_room_host(&server_closed)) return;
    MenuSection(BbSettings::MenuText("Who can join your group", "Кто может войти в вашу группу"));
    int closed = s.room_closed ? 1 : 0;
    bool changed = ImGui::RadioButton(BbSettings::MenuText("Open: any friend can join", "Открытая: может войти любой друг"),
                                      &closed, 0);
    changed |= ImGui::RadioButton(BbSettings::MenuText("Closed: only players you invite", "Закрытая: только приглашённые"),
                                  &closed, 1);
    if (changed) {
        s.room_closed = closed != 0;
        BbSettings::Save();
        runtime_party_server_set_closed(closed);
    }
    ImGui::TextDisabled("%s", BbSettings::MenuText(
        "Closed: friends can't use Join on your group or private room; an invitation from you (Friends > Invite, or "
        "the game's Invite) lets that player in for 5 minutes. It applies to every room you host.",
        "Закрытая: друзья не могут нажать «Войти» в вашу группу или комнату; ваше приглашение (Друзья > Пригласить "
        "или «Пригласить» в игре) впускает игрока на 5 минут. Действует для всех ваших комнат."));

    // Kick: the party's roster (not in a public match: those players are the matchmaking's, not the host's)
    if (runtime_public_match_active()) return;
    char members[8][24];
    const int n = runtime_room_members(members, 8);
    const char* me = runtime_np_get_online_name();
    static char asking[24] = "";   // the player whose kick waits for a confirmation
    int shown = 0;
    for (int i = 0; i < n; ++i) {
        if (!members[i][0] || (me && !SDL_strcasecmp(members[i], me))) continue;
        if (!shown++) ImGui::Spacing();
        ImGui::PushID(i);
        ImGui::AlignTextToFramePadding();
        Avatar(members[i]);
        ImGui::TextUnformatted(members[i]);
        ImGui::SameLine();
        if (!std::strcmp(asking, members[i])) {
            if (ImGui::Button(BbSettings::MenuText("Kick: yes", "Выгнать: да"))) {
                runtime_party_server_kick(members[i]);
                asking[0] = 0;
            }
            ImGui::SameLine();
            if (ImGui::Button(BbSettings::MenuText("Cancel", "Отмена"))) asking[0] = 0;
        } else if (ImGui::Button(BbSettings::MenuText("Kick", "Выгнать"))) {
            std::snprintf(asking, sizeof asking, "%s", members[i]);
        }
        ImGui::PopID();
    }
    if (shown) {
        ImGui::TextDisabled("%s", BbSettings::MenuText(
            "A kicked player leaves the room and can't come back for 10 seconds. Players with an older version are "
            "not sent out by their game.",
            "Выгнанный игрок покидает комнату и не может вернуться 10 секунд. Игроков со старой версией "
            "их игра не выводит."));
    }
}

void RoomTab() {
    auto& s = BbSettings::Get();
    ChatSection();
    RoomHostSection();
    MenuSection(BbSettings::MenuText("Players in the room", "Игроки в комнате"));
    if (!InOnlineRoom()) {
        ImGui::TextDisabled("%s", BbSettings::MenuText("You are not in an online room right now.",
                                                       "Сейчас вы не в онлайн-комнате."));
    } else {
        PingLines(true);
    }
    ImGui::Spacing();
    bool ping = s.show_ping;
    if (ImGui::Checkbox(BbSettings::MenuText("Ping counter in corner", "Счётчик пинга в углу"), &ping)) {
        s.show_ping = ping;
        BbSettings::Save();
    }
    ImGui::TextDisabled("%s", BbSettings::MenuText("Round trip to each player in your online room, in ms. Players with an "
                                                   "older version show no ping.",
                                                   "Задержка до каждого игрока в вашей онлайн-комнате, в мс. У игроков "
                                                   "со старой версией пинга нет."));
}

/// A loudspeaker with sound waves, `size` high, at `at` (top left): who is talking (voice chat).
void SpeakerIcon(ImDrawList* dl, ImVec2 at, float size, ImU32 color) {
    const float s = size;
    const ImVec2 box0(at.x, at.y + s * 0.35f), box1(at.x + s * 0.25f, at.y + s * 0.65f);
    dl->AddRectFilled(box0, box1, color, s * 0.04f);
    dl->AddTriangleFilled(ImVec2(at.x + s * 0.2f, at.y + s * 0.35f), ImVec2(at.x + s * 0.5f, at.y + s * 0.1f),
                          ImVec2(at.x + s * 0.5f, at.y + s * 0.9f), color);
    dl->AddRectFilled(ImVec2(at.x + s * 0.2f, at.y + s * 0.35f), ImVec2(at.x + s * 0.5f, at.y + s * 0.65f), color);
    const ImVec2 c(at.x + s * 0.5f, at.y + s * 0.5f);
    dl->PathArcTo(c, s * 0.22f, -0.8f, 0.8f, 8);
    dl->PathStroke(color, ImDrawFlags_None, s * 0.08f);
    dl->PathArcTo(c, s * 0.4f, -0.8f, 0.8f, 10);
    dl->PathStroke(color, ImDrawFlags_None, s * 0.08f);
}

/// A loudspeaker right of the nickname the game shows above each talking racer's kart (its HUD kart
/// markers, in the game's 1920x1080 UI units from the screen's centre, y down; mapped into the
/// 16:9 picture in the window).
void VoiceOverKarts(const std::vector<std::string>& speaking) {
    RuntimeVoiceMarker markers[8];
    const int n = runtime_voice_markers(markers, 8);
    if (n <= 0) return;
    const ImGuiViewport* viewport = ImGui::GetMainViewport();
    const float w = viewport->Size.x, h = viewport->Size.y;
    const float vw = std::min(w, h * 16.0f / 9.0f), vh = vw * 9.0f / 16.0f;
    const float ox = viewport->Pos.x + (w - vw) * 0.5f, oy = viewport->Pos.y + (h - vh) * 0.5f;
    const float base = vh / 1080.0f;
    ImDrawList* dl = ImGui::GetForegroundDrawList();
    for (int i = 0; i < n; ++i) {
        if (!markers[i].shown) continue;
        bool talking = false;
        for (const std::string& nick : speaking) talking |= !SDL_strcasecmp(nick.c_str(), markers[i].name);
        if (!talking) continue;
        const float x = ox + (960.0f + markers[i].x) / 1920.0f * vw, y = oy + (540.0f + markers[i].y) / 1080.0f * vh;
        // right of the nickname, scaled as the game scales the marker with the distance (k), so it
        // stays by the name from near and far: the marker's point is where its text ends, a little
        // below the letters' middle (measured on screen); white, with a thin dark edge, as the name
        const float k = base * std::clamp(markers[i].scale, 0.2f, 3.0f);
        // measured on screen: the letters' middle is 72 units (scaled) above the marker's point, and
        // the drawing fills about two thirds of its box, so 44 units match the letters' height
        const float size = 44.0f * k;
        const ImVec2 at(x + 14.0f * k, y - 72.0f * k - size * 0.5f);
        const float edge = std::max(1.0f, size * 0.07f);
        for (const ImVec2 d : {ImVec2(-edge, 0), ImVec2(edge, 0), ImVec2(0, -edge), ImVec2(0, edge)})
            SpeakerIcon(dl, ImVec2(at.x + d.x, at.y + d.y), size, IM_COL32(20, 20, 30, 200));
        SpeakerIcon(dl, at, size, IM_COL32(255, 255, 255, 255));
    }
}

/// The Voice tab: voice chat on or off, push to talk or open microphone, the microphone, its
/// level and a test, the others' volume.
void VoiceTab() {
    auto& s = BbSettings::Get();
    MenuSection(BbSettings::MenuText("Voice chat", "Голосовой чат"));
    Checkbox(BbSettings::MenuText("Voice chat in private rooms", "Голосовой чат в частных комнатах"), s.voice_enabled);
    Hint(BbSettings::MenuText("Everyone in the room needs it turned on to hear each other. The voice goes through "
                              "the RyuNET server, only to the players of your room.",
                              "Чтобы слышать друг друга, его должны включить все в комнате. Голос идёт через "
                              "сервер RyuNET только игрокам вашей комнаты."));
    const char* state = "";
    ImVec4 color(0.7f, 0.7f, 0.7f, 1.0f);
    switch (BbVoice::Now()) {
    case BbVoice::State::Off: state = BbSettings::MenuText("Off", "Выключен"); break;
    case BbVoice::State::NoRoom:
        state = BbSettings::MenuText("On: join a private room to talk", "Включён: войдите в частную комнату");
        break;
    case BbVoice::State::Joining:
        state = BbSettings::MenuText("Connecting to the room's voice...", "Подключение к голосу комнаты...");
        break;
    case BbVoice::State::Connected:
        state = BbSettings::MenuText("Connected: the room hears you", "Подключено: комната вас слышит");
        color = ImVec4(0.45f, 0.85f, 0.5f, 1.0f);
        break;
    case BbVoice::State::NoServer:
        state = BbSettings::MenuText("No connection to the server", "Нет связи с сервером");
        color = ImVec4(1.0f, 0.75f, 0.3f, 1.0f);
        break;
    case BbVoice::State::NoMicrophone:
        state = BbSettings::MenuText("No microphone found", "Микрофон не найден");
        color = ImVec4(1.0f, 0.75f, 0.3f, 1.0f);
        break;
    }
    ImGui::TextColored(color, "%s", state);

    MenuSection(BbSettings::MenuText("How you talk", "Как говорить"));
    bool open = s.voice_open_mic;
    if (ImGui::RadioButton(BbSettings::MenuText("Push to talk", "Нажать и говорить"), !open)) Store(s.voice_open_mic, false, true);
    ImGui::SameLine();
    if (ImGui::RadioButton(BbSettings::MenuText("Open microphone", "Открытый микрофон"), open)) Store(s.voice_open_mic, true, true);
    static bool waiting_key = false;
    if (!s.voice_open_mic) {
        const char* key_name = SDL_GetScancodeName(SDL_Scancode(s.voice_key.load()));
        ImGui::Text("%s: %s", BbSettings::MenuText("Talk key", "Клавиша"), key_name && *key_name ? key_name : "?");
        ImGui::SameLine();
        if (waiting_key) {
            ImGui::TextColored(ImVec4(1.0f, 0.8f, 0.3f, 1.0f), "%s",
                               BbSettings::MenuText("Press a key... (Esc cancels)", "Нажмите клавишу... (Esc — отмена)"));
            int count = 0;
            const bool* keys = SDL_GetKeyboardState(&count);
            for (int k = SDL_SCANCODE_A; keys && k < count; ++k) {
                if (!keys[k]) continue;
                if (k != SDL_SCANCODE_ESCAPE) Store(s.voice_key, k, true);
                waiting_key = false;
                break;
            }
        } else if (ImGui::SmallButton(BbSettings::MenuText("Change", "Изменить"))) {
            waiting_key = true;
        }
    } else {
        waiting_key = false;
    }

    MenuSection(BbSettings::MenuText("Microphone", "Микрофон"));
    {
        std::string current;
        {
            std::lock_guard lk{BbSettings::PortsMutex()};
            current = s.voice_input.data();
        }
        const char* system = BbSettings::MenuText("System default", "Системный по умолчанию");
        if (ImGui::BeginCombo("##voice_input", current.empty() ? system : current.c_str())) {
            const auto pick = [&](const std::string& name) {
                std::lock_guard lk{BbSettings::PortsMutex()};
                std::snprintf(s.voice_input.data(), s.voice_input.size(), "%s", name.c_str());
                dirty = true;
            };
            if (ImGui::Selectable(system, current.empty())) pick("");
            for (const std::string& name : BbVoice::InputDevices())
                if (ImGui::Selectable(name.c_str(), name == current)) pick(name);
            ImGui::EndCombo();
        }
    }
    {
        int gain = int(s.voice_mic_gain * 100.0f + 0.5f);
        const bool changed = ImGui::SliderInt(BbSettings::MenuText("Microphone volume", "Громкость микрофона"), &gain, 0,
                                              400, "%d%%");
        Store(s.voice_mic_gain, std::clamp(gain, 0, 400) / 100.0f, changed);
    }
    // the level, with the open microphone's threshold marked on it
    const float level = BbVoice::MicLevel();
    ImGui::ProgressBar(std::clamp(level, 0.0f, 1.0f), ImVec2(ImGui::GetFontSize() * 14.0f, 0.0f), "");
    if (s.voice_open_mic) {
        const ImVec2 r0 = ImGui::GetItemRectMin(), r1 = ImGui::GetItemRectMax();
        const float x = r0.x + (r1.x - r0.x) * std::clamp(s.voice_threshold.load(), 0.0f, 1.0f);
        ImGui::GetWindowDrawList()->AddLine(ImVec2(x, r0.y), ImVec2(x, r1.y), IM_COL32(255, 200, 60, 255), 2.0f);
    }
    ImGui::SameLine();
    ImGui::TextUnformatted(BbSettings::MenuText("Level", "Уровень"));
    if (s.voice_open_mic) {
        int threshold = int(s.voice_threshold * 100.0f + 0.5f);
        const bool changed = ImGui::SliderInt(BbSettings::MenuText("Opens at", "Срабатывает от"), &threshold, 1, 60,
                                              "%d%%");
        Store(s.voice_threshold, std::clamp(threshold, 1, 60) / 100.0f, changed);
    }
    const bool testing = BbVoice::Testing();
    if (ImGui::Button(testing ? BbSettings::MenuText("Stop the test", "Остановить проверку")
                              : BbSettings::MenuText("Test the microphone", "Проверить микрофон"))) {
        BbVoice::SetTest(!testing);
    }
    Hint(BbSettings::MenuText("You hear yourself; nothing is sent.", "Вы слышите себя; ничего не отправляется."));

    MenuSection(BbSettings::MenuText("Others", "Другие"));
    Checkbox(BbSettings::MenuText("Proximity in races", "Близость в гонках"), s.voice_proximity);
    Hint(BbSettings::MenuText("In a race, each player sounds as loud as their kart is near, from the side it is on. "
                              "In the lobby everyone sounds the same.",
                              "В гонке каждого игрока слышно тем громче, чем ближе его карт, и с той стороны, где он. "
                              "В лобби все звучат одинаково."));
    if (s.voice_proximity) {
        Checkbox(BbSettings::MenuText("Swap left and right", "Поменять лево и право"), s.voice_swap_sides);
    }
    {
        int volume = int(s.voice_volume * 100.0f + 0.5f);
        const bool changed = ImGui::SliderInt(BbSettings::MenuText("Others' volume", "Громкость других"), &volume, 0, 200,
                                              "%d%%");
        Store(s.voice_volume, std::clamp(volume, 0, 200) / 100.0f, changed);
    }
}

void ReportTab() {
    static RfView view;
    static unsigned seen = ~0u;
    if (const unsigned serial = runtime_friends_serial(); serial != seen) {
        runtime_friends_view(&view);
        seen = view.serial;
    }
    if (view.state == RF_OFF) {
        ImGui::TextWrapped("%s", BbSettings::MenuText(
                                     "Reporting a player needs online play on and a nickname of your own (launcher > Online).",
                                     "Для жалобы нужен онлайн и свой ник (лаунчер > Онлайн)."));
        return;
    }
    ReportSection(view, g_report_who);
}

// Spectator build: the races in RaceReplay (src/runtime_replay.c records them), newest first.
void ReplaysTab() {
    static RrListEntry list[RR_LIST_MAX];
    static int listed = -1, page = 0;
    static double listed_at = -100.0;
    const double now = ImGui::GetTime();
    if (listed < 0 || now - listed_at > 10.0) {  // each race's file header is read: not every frame
        listed = runtime_replay_list(list, RR_LIST_MAX);
        listed_at = now;
    }
    ImGui::TextWrapped("%s", BbSettings::MenuText(
                                 "Every race is recorded. Watch one from the main menu: L1 / R1 lap, L2 / R2 racer, "
                                 "Square pause, Up / Down speed, Left / Right rewind and fast forward; leave with the pause "
                                 "menu's Quit.",
                                 "Каждая гонка записывается."));
    const bool can_start = runtime_replay_can_start() != 0;
    if (runtime_replay_playing()) {
        ImGui::TextColored(kFriendGreen, "%s", BbSettings::MenuText("A replay is on.", "Идёт повтор."));
    } else if (!can_start) {
        // What holds the button, in the player's words (runtime_replay_can_start logs the same).
        const char* why = runtime_replay_blocked_reason();
        const bool online = why && (!std::strcmp(why, "an online lobby is on screen") || !std::strcmp(why, "a public match") ||
                                     !std::strcmp(why, "a private room") || !std::strcmp(why, "players in the room"));
        const bool loading = why && !std::strcmp(why, "the game is not up");
        ImGui::PushTextWrapPos(0.0f);
        ImGui::TextColored(kMenuYellow, "%s",
                           online    ? BbSettings::MenuText("Replays start outside the online mode: leave the room or lobby "
                                                            "(back to the main menu) and try again.",
                                                            "Повторы запускаются вне онлайна: выйдите из комнаты в главное меню.")
                           : loading ? BbSettings::MenuText("The game is still loading: try again in a moment.",
                                                            "Игра ещё загружается.")
                                     : BbSettings::MenuText("Replays start from the menus, not during a race.",
                                                            "Повторы запускаются из меню, не во время гонки."));
        if (why) ImGui::TextDisabled("(%s)", why);
        ImGui::PopTextWrapPos();
    }
    // managing them: the shared "replays" folder next to bbport.ini (export copies a race there, import takes the
    // races put there), and deleting one (asked twice)
    static std::string status;
    static double status_at = -100.0;
    static char confirm_delete[64] = "";
    const auto say = [&](const std::string& text) {
        status = text;
        status_at = now;
    };
    if (ImGui::Button(BbSettings::MenuText("Import", "Импорт"))) {
        const int copied = runtime_replay_import();
        char text[160];
        if (copied < 0) {
            std::snprintf(text, sizeof text, "%s",
                          BbSettings::MenuText("No races in the replays folder: put .crr files there first.",
                                               "В папке replays нет гонок."));
        } else {
            std::snprintf(text, sizeof text, BbSettings::MenuText("%d new race(s) imported.", "Импортировано: %d."), copied);
        }
        say(text);
        listed = -1;
    }
    ImGui::SameLine();
    if (ImGui::Button(BbSettings::MenuText("Open folder", "Открыть папку"))) {
        char folder[700];
        runtime_replay_folder(folder, sizeof folder);
        std::string url = "file:///";
        for (const char* c = folder; *c; ++c) url += *c == '\\' ? '/' : *c;
        SDL_OpenURL(url.c_str());
    }
    ImGui::SameLine();
    ImGui::TextDisabled("%s", BbSettings::MenuText("(the replays folder next to the game)", "(папка replays рядом с игрой)"));
    if (!status.empty() && now - status_at < 6.0) ImGui::TextColored(kFriendGreen, "%s", status.c_str());
    if (!listed) {
        ImGui::TextDisabled("%s", BbSettings::MenuText("No races recorded yet.", "Записанных гонок пока нет."));
        return;
    }
    // a page of RR_LIST_PAGE at a time, newest first, with the pages to go through
    const int pages = (listed + RR_LIST_PAGE - 1) / RR_LIST_PAGE;
    page = std::clamp(page, 0, pages - 1);
    if (pages > 1) {
        ImGui::BeginDisabled(page == 0);
        if (ImGui::ArrowButton("##newer", ImGuiDir_Left)) --page;
        ImGui::EndDisabled();
        ImGui::SameLine();
        ImGui::Text(BbSettings::MenuText("Page %d / %d", "Стр. %d / %d"), page + 1, pages);
        ImGui::SameLine();
        ImGui::BeginDisabled(page + 1 >= pages);
        if (ImGui::ArrowButton("##older", ImGuiDir_Right)) ++page;
        ImGui::EndDisabled();
        ImGui::SameLine();
    }
    ImGui::TextDisabled(BbSettings::MenuText("%d races, newest first", "Гонок: %d, новые сверху"), listed);
    if (ImGui::BeginTable("##replays", 7, ImGuiTableFlags_RowBg | ImGuiTableFlags_SizingFixedFit)) {
        ImGui::TableSetupColumn("");
        ImGui::TableSetupColumn(BbSettings::MenuText("Track", "Трасса"));
        ImGui::TableSetupColumn(BbSettings::MenuText("Player", "Игрок"));
        ImGui::TableSetupColumn(BbSettings::MenuText("Place", "Место"));
        ImGui::TableSetupColumn(BbSettings::MenuText("Date (UTC) and length", "Дата (UTC) и длительность"));
        ImGui::TableSetupColumn("");
        ImGui::TableSetupColumn("");
        ImGui::TableHeadersRow();
        const int first = page * RR_LIST_PAGE, last = std::min(listed, first + RR_LIST_PAGE);
        for (int i = first; i < last; ++i) {
            const RrListEntry& e = list[i];
            ImGui::PushID(i);
            ImGui::TableNextRow();
            ImGui::TableNextColumn();
            ImGui::BeginDisabled(!can_start);
            if (ImGui::SmallButton(BbSettings::MenuText("Watch", "Смотреть")) && runtime_replay_play_file(e.file)) {
                SetOpen(false);
            }
            ImGui::EndDisabled();
            ImGui::TableNextColumn();
            ImGui::TextUnformatted(e.track);
            ImGui::TableNextColumn();
            ImGui::TextUnformatted(e.player);
            ImGui::TableNextColumn();
            if (e.place) ImGui::Text("#%d", e.place);
            else ImGui::TextDisabled("-");
            ImGui::TableNextColumn();
            ImGui::TextDisabled("%s  %d:%02d", e.when, (int)e.duration / 60, (int)e.duration % 60);
            ImGui::TableNextColumn();
            if (ImGui::SmallButton(BbSettings::MenuText("Export", "Экспорт"))) {
                char saved[200] = "", text[300];
                if (runtime_replay_export(e.file, saved, sizeof saved)) {
                    std::snprintf(text, sizeof text, BbSettings::MenuText("Exported to the replays folder: %s",
                                                                          "Сохранено в папку replays: %s"), saved);
                } else {
                    std::snprintf(text, sizeof text, "%s", BbSettings::MenuText("Could not export it.", "Не удалось экспортировать."));
                }
                say(text);
            }
            ImGui::TableNextColumn();
            if (!std::strcmp(confirm_delete, e.file)) {
                if (ImGui::SmallButton(BbSettings::MenuText("Sure? Delete", "Точно удалить?"))) {
                    say(runtime_replay_delete(e.file) ? BbSettings::MenuText("Deleted.", "Удалено.")
                                                      : BbSettings::MenuText("Could not delete it.", "Не удалось удалить."));
                    confirm_delete[0] = 0;
                    listed = -1;
                }
            } else if (ImGui::SmallButton(BbSettings::MenuText("Delete", "Удалить"))) {
                std::snprintf(confirm_delete, sizeof confirm_delete, "%s", e.file);
            }
            ImGui::PopID();
        }
        ImGui::EndTable();
    }
}

// Direct messages use the friends worker exclusively. No shared input or send path with room chat.
int UnreadFrom(const RfDmView& inbox, const char* name) {
    int count = 0;
    for (int i = 0; i < inbox.count; ++i) {
        const RfDmLine& line = inbox.lines[i];
        if (line.unread && !SDL_strcasecmp(name, line.peer)) ++count;
    }
    return count;
}

bool MessageBubble(const char* name, int unread) {
    const float h = ImGui::GetFrameHeight();
    ImGui::PushStyleVar(ImGuiStyleVar_FrameRounding, h * 0.28f);
    ImGui::PushStyleColor(ImGuiCol_Button, ImVec4(0.08f, 0.26f, 0.46f, 0.95f));
    // A real button retains keyboard/gamepad navigation. Draw the glyph so every font supports it.
    const bool pressed = ImGui::Button("##private_message", ImVec2(h * 1.35f, h));
    ImGui::PopStyleColor();
    ImGui::PopStyleVar();
    const ImVec2 pos = ImGui::GetItemRectMin();
    const auto pt = [pos, h](float x, float y) { return ImVec2(pos.x + h * x, pos.y + h * y); };
    ImDrawList* dl = ImGui::GetWindowDrawList();
    const ImU32 ink = ImGui::GetColorU32(ImVec4(0.92f, 0.98f, 1.00f, 1.0f));
    dl->AddRectFilled(pt(0.26f, 0.17f), pt(1.09f, 0.72f), ink, h * 0.18f);
    dl->AddTriangleFilled(pt(0.45f, 0.59f), pt(0.72f, 0.59f), pt(0.40f, 0.88f), ink);
    for (int i = -1; i <= 1; ++i)
        dl->AddCircleFilled(pt(0.675f + i * 0.196f, 0.45f), h * 0.057f, IM_COL32(18, 66, 108, 255));
    if (unread) {
        dl->AddCircleFilled(pt(1.11f, 0.21f), h * 0.20f, IM_COL32(12, 39, 70, 255));
        dl->AddCircleFilled(pt(1.11f, 0.21f), h * 0.14f, ImGui::GetColorU32(kMenuYellow));
    }
    if (ImGui::IsItemHovered() || ImGui::IsItemFocused()) {
        ImGui::BeginTooltip();
        ImGui::Text(BbSettings::MenuText("Message %s", "Написать %s"), name);
        if (unread) ImGui::TextColored(kMenuYellow, BbSettings::MenuText("%d unread", "Непрочитанных: %d"), unread);
        ImGui::EndTooltip();
    }
    return pressed;
}

void PrivateConversation(const RfView& view, const RfDmView& inbox, const char* clicked) {
    struct Conversation {
        std::string peer;
        char draft[RF_DM_TEXT]{};
        unsigned completed = 0;
        int feedback = 0;
        long long shown = 0;
        bool focus = true, scroll = true;
    };
    static Conversation chat;
    const char* title = BbSettings::MenuText("Private chat###friend_chat", "Личный чат###friend_chat");
    if (clicked) {
        chat = {};
        chat.peer = clicked;
        chat.completed = inbox.completed;
        dm_dialog_open = true;
        ImGui::OpenPopup(title);
    }
    if (!ImGui::IsPopupOpen(title)) {
        dm_dialog_open = false;
        if (!chat.peer.empty()) chat = {};
        return;
    }
    const RfFriend* recipient = nullptr;
    if (view.state == RF_READY || view.state == RF_UNREACHABLE) {
        for (int i = 0; i < view.friend_count; ++i)
            if (chat.peer == view.friends[i].name) recipient = &view.friends[i];
    }
    const ImGuiViewport* viewport = ImGui::GetMainViewport();
    const float em = ImGui::GetFontSize();
    ImGui::SetNextWindowPos(viewport->GetWorkCenter(), ImGuiCond_Always, ImVec2(0.5f, 0.5f));
    ImGui::SetNextWindowSize(ImVec2(std::min(30.0f * em, viewport->WorkSize.x * 0.94f),
                                    std::min(27.0f * em, viewport->WorkSize.y * 0.92f)));
    ImGui::SetNextWindowBgAlpha(0.99f);
    if (!ImGui::BeginPopupModal(title, &dm_dialog_open, ImGuiWindowFlags_NoResize | ImGuiWindowFlags_NoMove |
                               ImGuiWindowFlags_NoSavedSettings)) {
        if (!dm_dialog_open) chat = {};
        return;
    }
    if (!recipient || ImGui::IsKeyPressed(ImGuiKey_Escape) || ImGui::IsKeyPressed(ImGuiKey_GamepadFaceRight)) {
        ImGui::CloseCurrentPopup();
        ImGui::EndPopup();
        dm_dialog_open = false;
        chat = {};
        return;
    }
    const char* peer = chat.peer.c_str();
    if (chat.completed != inbox.completed) {
        chat.completed = inbox.completed;
        if (!SDL_strcasecmp(peer, inbox.peer)) {
            chat.feedback = inbox.result;
            if (chat.feedback == 200) {
                chat.draft[0] = 0;
                chat.scroll = true;
            }
        }
        chat.focus = true;
    }
    ImGui::PushID(peer);
    Avatar(peer, ImGui::GetFrameHeight() * 1.55f);
    ImGui::BeginGroup();
    ImGui::TextUnformatted(peer);
    ImGui::TextColored(recipient->online ? kFriendGreen : kMenuGrey, "%s", recipient->online
                       ? BbSettings::MenuText("Online", "В сети") : BbSettings::MenuText("Offline", "Не в сети"));
    ImGui::EndGroup();
    bool muted = runtime_chat_muted(peer);
    const char* mute_label = BbSettings::MenuText("Mute chat", "Без чата");
    const ImGuiStyle& style = ImGui::GetStyle();
    const float mute_width = ImGui::GetFrameHeight() + style.ItemInnerSpacing.x + ImGui::CalcTextSize(mute_label).x;
    const float mute_x = ImGui::GetCursorScreenPos().x + ImGui::GetContentRegionAvail().x - mute_width;
    if (mute_x > ImGui::GetItemRectMax().x + style.ItemSpacing.x)
        ImGui::SameLine(mute_x - ImGui::GetWindowPos().x);
    if (ImGui::Checkbox(mute_label, &muted)) runtime_chat_mute(peer, muted);
    ImGui::PushStyleColor(ImGuiCol_Text, kMenuGrey);
    ImGui::TextWrapped("%s", BbSettings::MenuText("30 min history. HTTP is unencrypted. Avoid sensitive info.",
                                                   "История 30 мин. HTTP без шифрования."));
    ImGui::PopStyleColor();

    const float row = ImGui::GetTextLineHeightWithSpacing();
    const float log_h = ImGui::GetContentRegionAvail().y - ImGui::GetFrameHeightWithSpacing() - 2.0f * row;
    ImGui::PushStyleColor(ImGuiCol_ChildBg, ImVec4(0.025f, 0.07f, 0.13f, 0.87f));
    if (ImGui::BeginChild("##dm_log", ImVec2(0.0f, std::max(2.0f * row, log_h)), ImGuiChildFlags_Borders)) {
        const bool bottom = ImGui::GetScrollY() >= ImGui::GetScrollMaxY() - row * 0.5f;
        long long last = 0;
        for (int i = 0; !muted && i < inbox.count; ++i) {
            const auto& line = inbox.lines[i];
            if (SDL_strcasecmp(peer, line.peer)) continue;
            last = line.id;
            std::time_t stamp = (std::time_t)line.at;
            std::tm t{};
#ifdef _WIN32
            localtime_s(&t, &stamp);
#else
            localtime_r(&stamp, &t);
#endif
            ImGui::TextColored(line.mine ? ImVec4(0.48f, 0.79f, 1.0f, 1.0f) : kFriendGreen, "%s",
                               line.mine ? BbSettings::MenuText("You", "Вы") : peer);
            ImGui::SameLine();
            ImGui::TextDisabled("%02d:%02d", t.tm_hour, t.tm_min);
            ImGui::TextWrapped("%s", line.text);
            ImGui::Spacing();
        }
        if (!last) ImGui::TextDisabled("%s", muted ? BbSettings::MenuText("Chat muted", "Чат отключён")
                                                   : BbSettings::MenuText("No recent messages", "Нет сообщений"));
        if (last && (chat.scroll || (chat.shown != last && bottom))) ImGui::SetScrollHereY(1.0f);
        if (last && bottom && chat.shown == last && UnreadFrom(inbox, peer)) runtime_dm_read(peer);
        chat.shown = last;
        chat.scroll = false;
    }
    ImGui::EndChild();
    ImGui::PopStyleColor();

    const bool available = inbox.status == 200 && view.state == RF_READY;
    const bool can_type = !muted && !inbox.pending && available;
    const char* send_label = BbSettings::MenuText("Send", "Отправить");
    const float send_width = ImGui::CalcTextSize(send_label).x + 2.0f * style.FramePadding.x;
    const float input_width = ImGui::GetContentRegionAvail().x - send_width - style.ItemSpacing.x;
    ImGui::BeginDisabled(!can_type);
    ImGui::PushID((int)chat.completed);
    if (chat.focus && can_type) {
        ImGui::SetKeyboardFocusHere();
        chat.focus = false;
    }
    ImGui::SetNextItemWidth(input_width >= 5.0f * em ? input_width : -1.0f);
    const bool enter = ImGui::InputTextWithHint("##dm_input", BbSettings::MenuText("Message", "Сообщение"),
                                                chat.draft, sizeof chat.draft, ImGuiInputTextFlags_EnterReturnsTrue);
    if (ImGui::IsItemEdited()) chat.feedback = 0;
    ImGui::PopID();
    int len = 0;
    for (const unsigned char* p = (const unsigned char*)chat.draft; *p; ++p) len += (*p & 192) != 128;
    const bool valid = len <= 160 && chat.draft[std::strspn(chat.draft, " \t\n\r")];
    if (input_width >= 5.0f * em) ImGui::SameLine();
    ImGui::BeginDisabled(!valid);
    const bool send = ImGui::Button(send_label);
    ImGui::EndDisabled();
    ImGui::EndDisabled();
    if ((send || enter) && can_type && valid)
        chat.feedback = runtime_dm_send(peer, chat.draft) ? 0 : 403;
    const char* status = muted ? BbSettings::MenuText("Chat muted", "Чат отключён") :
        inbox.pending ? BbSettings::MenuText("Sending...", "Отправка...") :
        !inbox.status ? BbSettings::MenuText("Connecting...", "Подключение...") :
        !available ? BbSettings::MenuText("Chat unavailable. Retrying...", "Чат недоступен. Повтор...") :
        chat.feedback == 200 ? BbSettings::MenuText("Sent", "Отправлено") :
        chat.feedback == 429 ? BbSettings::MenuText("Wait before retrying", "Повторите позже") :
        chat.feedback == 403 ? BbSettings::MenuText("Check your friendship", "Проверьте список друзей") :
        chat.feedback == 400 ? BbSettings::MenuText("Check your message", "Проверьте сообщение") :
        chat.feedback ? BbSettings::MenuText("Send unconfirmed. Check before retrying.", "Отправка не подтверждена.") : "";
    ImGui::PushStyleColor(ImGuiCol_Text, len > 160 || (chat.feedback && chat.feedback != 200) ? kMenuYellow : kMenuGrey);
    ImGui::TextWrapped("%d/160    %s", len, status);
    ImGui::PopStyleColor();
    ImGui::PopID();
    ImGui::EndPopup();
}

void FriendsTab() {
    static RfView view;
    static unsigned seen = ~0u;
    static char query[RF_NAME] = "";
    static std::string last_action;
    if (const unsigned serial = runtime_friends_serial(); serial != seen) {
        runtime_friends_view(&view);
        seen = view.serial;
    }
    static RfDmView inbox{};
    runtime_dm_view(&inbox);
    const char* clicked = nullptr;
    if (view.state != RF_READY && view.state != RF_UNREACHABLE)
        PrivateConversation(view, inbox, nullptr);
    auto act = [](const char* action, const char* who) {
        last_action = action;
        runtime_friends_action(action, who);
    };

    if (view.state == RF_OFF) {
        ImGui::TextWrapped("%s", BbSettings::MenuText(
                                     "Friends need online play on and a nickname of your own (launcher > Online).",
                                     "Для друзей нужен онлайн и свой ник (лаунчер > Онлайн)."));
        return;
    }
    if (view.state == RF_WAITING) {
        ImGui::TextDisabled("%s", BbSettings::MenuText("Connecting to the server...", "Подключение к серверу..."));
        return;
    }
    if (view.state == RF_REFUSED) {
        ImGui::TextColored(kMenuYellow, "%s",
                           BbSettings::MenuText("The server did not accept this nickname for friends: it must be "
                                                "registered (it is when you log in once with this launcher).",
                                                "Сервер не принял этот ник для друзей: он должен быть "
                                                "зарегистрирован."));
        return;
    }
    if (view.state == RF_UNREACHABLE) {
        ImGui::TextColored(kMenuYellow, "%s", BbSettings::MenuText("The server is not answering; retrying...",
                                                                   "Сервер не отвечает; повтор..."));
    }
    // Tacho: tu foto de Discord y tu apodo arriba.
    if (const char* me = runtime_np_get_online_name(); me && *me) {
        Avatar(me, ImGui::GetFrameHeight() * 1.6f);
        ImGui::BeginGroup();
        ImGui::TextUnformatted(me);
        ImGui::TextColored(kMenuGrey, "%s", BbSettings::MenuText("Your picture is the one on your Discord account.",
                                                                 "Ваше фото — из вашего аккаунта Discord."));
        ImGui::EndGroup();
        ImGui::Spacing();
    }
    if (view.result[0] && !last_action.empty()) {
        char line[160];
        std::snprintf(line, sizeof line, FriendResultText(last_action, view.result), view.result_who);
        ImGui::TextColored(kMenuGrey, "%s", line);
    }

    // Tacho: invitaciones arriba y bien visibles, con un boton grande para entrar.
    if (view.invite_count) {
        MenuSection(BbSettings::MenuText("Invitations", "Приглашения"));
        for (int i = 0; i < view.invite_count; ++i) {
            const RfInvite& inv = view.invites[i];
            ImGui::PushID(i);
            ImGui::PushStyleColor(ImGuiCol_ChildBg, ImVec4(0.10f, 0.45f, 0.20f, 0.55f));
            ImGui::BeginChild("##invite", ImVec2(0.0f, ImGui::GetFrameHeight() * 1.9f), ImGuiChildFlags_AlwaysUseWindowPadding,
                              ImGuiWindowFlags_NoScrollbar);
            ImGui::AlignTextToFramePadding();
            Avatar(inv.from);
            ImGui::Text(BbSettings::MenuText("%s invites you to their room", "%s зовёт вас в комнату"), inv.from);
            char join[64];
            std::snprintf(join, sizeof join, "\xE2\x96\xB6  %s###join", BbSettings::MenuText("Join", "Войти"));
            ImGui::SameLine(ImGui::GetContentRegionMax().x - ImGui::CalcTextSize(join, nullptr, true).x -
                            ImGui::GetStyle().FramePadding.x * 2.0f);
            if (ImGui::Button(join)) {
                runtime_friends_join(inv.from);
                SetOpen(false);
            }
            ImGui::EndChild();
            ImGui::PopStyleColor();
            ImGui::PopID();
        }
    }

    int online = 0;
    for (int i = 0; i < view.friend_count; ++i) online += view.friends[i].online ? 1 : 0;
    char tab_friends[96], tab_requests[96], tab_add[64], tab_options[64];
    std::snprintf(tab_friends, sizeof tab_friends, "\xE2\x98\xBA  %s (%d/%d)###f_friends",
                  BbSettings::MenuText("Friends", "Друзья"), online, view.friend_count);
    std::snprintf(tab_requests, sizeof tab_requests, "\xE2\x9C\x89  %s (%d)###f_requests",
                  BbSettings::MenuText("Requests", "Запросы"), view.incoming_count);
    std::snprintf(tab_add, sizeof tab_add, "\xE2\x9C\x9A  %s###f_add", BbSettings::MenuText("Add", "Добавить"));
    std::snprintf(tab_options, sizeof tab_options, "\xE2\x9A\x99  %s###f_options", BbSettings::MenuText("Options", "Настройки"));
    if (!ImGui::BeginTabBar("##friends_tabs", ImGuiTabBarFlags_FittingPolicyResizeDown)) return;

    // --- Amigos: en linea arriba (abiertos), desconectados plegados; acciones en su columna ---
    if (ImGui::BeginTabItem(tab_friends)) {
        static std::string confirm_remove;
        {   // Spectator build: the last Spectate request
            int spectate = RS_IDLE;
            char who[32] = "";
            runtime_spectate_status(&spectate, who, sizeof who);
            const char* line = nullptr;
            switch (spectate) {
            case RS_FETCHING: line = BbSettings::MenuText("Looking for %s's live race...", "Ищем гонку %s в эфире..."); break;
            case RS_READY: line = BbSettings::MenuText("%s's last race is ready: main menu > REPLAYS (top of the list).",
                                                       "Последняя гонка %s готова: главное меню > REPLAYS (вверху)."); break;
            case RS_NONE: line = BbSettings::MenuText("%s has no recent race to watch.", "У %s нет недавних гонок."); break;
            case RS_REFUSED: line = BbSettings::MenuText("%s does not share races with you.", "%s не делится гонками с вами."); break;
            case RS_FAILED: line = BbSettings::MenuText("Could not download %s's race.", "Не удалось загрузить гонку %s."); break;
            case RS_LIVE: line = BbSettings::MenuText("Watching %s live.", "Смотрите %s в прямом эфире."); break;
            case RS_WAITING: line = BbSettings::MenuText("%s is live: waiting for the race to start...", "%s в эфире: ждём старта..."); break;
            case RS_BUSY: line = BbSettings::MenuText("%s's race loads once you leave the race or the online mode.",
                                                      "Гонка %s загрузится, когда вы выйдете из гонки или онлайн-режима."); break;
            case RS_PLAYING: line = BbSettings::MenuText("Playing %s's last race.", "Идёт последняя гонка %s."); break;
            case RS_FOLLOW: line = BbSettings::MenuText("Spectating %s: their next race loads by itself.",
                                                        "Смотрите %s: следующая гонка загрузится сама."); break;
            case RS_OLD: line = BbSettings::MenuText("%s's game is too old to be watched: they need to update it.",
                                                     "Чтобы смотреть гонки %s, нужно обновить игру."); break;
            default: break;
            }
            if (line) {
                char text[200];
                std::snprintf(text, sizeof text, line, who);
                ImGui::TextColored(spectate == RS_READY || spectate == RS_LIVE || spectate == RS_PLAYING || spectate == RS_FOLLOW
                                       ? kFriendGreen : kMenuGrey, "%s", text);
            }
        }
        if (!view.friend_count) {
            ImGui::TextDisabled("%s", BbSettings::MenuText("No friends yet: search for a nickname in Add.",
                                                           "Друзей пока нет: найдите ник во вкладке Добавить."));
        }
        if (online) {
            char all[96];
            std::snprintf(all, sizeof all, "\xE2\x9C\x89  %s###invite_all",
                          BbSettings::MenuText("Invite everyone online", "Пригласить всех в сети"));
            if (ImGui::Button(all)) {
                last_action = "invite";
                runtime_friends_invite_online();
            }
            Hint(BbSettings::MenuText("Sends an invitation to your room to every friend who is online.",
                                      "Приглашение в вашу комнату всем друзьям в сети."));
        }
        auto friends_table = [&](bool want_online) {
            if (!ImGui::BeginTable(want_online ? "##friends_on" : "##friends_off", 1,
                                   ImGuiTableFlags_RowBg | ImGuiTableFlags_SizingStretchProp | ImGuiTableFlags_PadOuterX)) {
                return;
            }
            ImGui::TableSetupColumn("##name", ImGuiTableColumnFlags_WidthStretch, 1.0f);
            for (int i = 0; i < view.friend_count; ++i) {
                const RfFriend& f = view.friends[i];
                if (bool(f.online) != want_online) continue;
                ImGui::PushID(f.name);
                ImGui::TableNextRow();
                ImGui::TableNextColumn();
                // Keep the message icon beside the name. Wrap other actions before they hit the row edge.
                const float right = ImGui::GetCursorScreenPos().x + ImGui::GetContentRegionAvail().x;
                const auto fit = [right](const char* label) {
                    const auto& style = ImGui::GetStyle();
                    const float width = ImGui::CalcTextSize(label, nullptr, true).x + 2.0f * style.FramePadding.x;
                    if (ImGui::GetItemRectMax().x + style.ItemSpacing.x + width <= right) ImGui::SameLine();
                };
                ImGui::AlignTextToFramePadding();
                Avatar(f.name);
                StatusDot(f.online);
                ImGui::SameLine();
                const float end = right - ImGui::GetWindowPos().x - ImGui::GetStyle().ItemSpacing.x -
                                  1.35f * ImGui::GetFrameHeight();
                ImGui::PushTextWrapPos(std::max(ImGui::GetCursorPosX() + 1.0f, end));
                ImGui::TextUnformatted(f.name);
                ImGui::PopTextWrapPos();
                ImGui::SameLine();
                if (MessageBubble(f.name, UnreadFrom(inbox, f.name))) clicked = f.name;
                char state[96];
                if (f.online && f.players > 1)
                    std::snprintf(state, sizeof state, BbSettings::MenuText("In a room (%d/%d)", "В комнате (%d/%d)"), f.players, f.max);
                else
                    std::snprintf(state, sizeof state, "%s", f.online ? BbSettings::MenuText("Online", "В сети")
                                                                    : BbSettings::MenuText("Offline", "Не в сети"));
                fit(state);
                ImGui::AlignTextToFramePadding();
                ImGui::TextColored(f.online ? kFriendGreen : kMenuGrey, "%s", state);
                if (f.online) {
                    char label[64];
                    std::snprintf(label, sizeof label, "\xE2\x9C\x89  %s###invite", BbSettings::MenuText("Invite", "Пригласить"));
                    fit(label);
                    if (ImGui::Button(label)) act("invite", f.name);
                    if (f.players > 1 && f.closed) {   // sala cerrada: solo con invitacion de ese amigo
                        fit(BbSettings::MenuText("Closed group", "Закрытая группа"));
                        ImGui::TextDisabled("%s", BbSettings::MenuText("Closed group", "Закрытая группа"));
                        if (ImGui::IsItemHovered())
                            ImGui::SetTooltip("%s", BbSettings::MenuText("Only players this friend invites can join.",
                                                                         "Войти могут только приглашённые этим другом."));
                    } else if (f.players > 1) {   // en una sala: entrar directo a la de ese amigo
                        std::snprintf(label, sizeof label, "\xE2\x96\xB6  %s###join", BbSettings::MenuText("Join", "Войти"));
                        fit(label);
                        if (ImGui::Button(label)) {
                            runtime_friends_join(f.name);
                            SetOpen(false);
                        }
                    }
                    // Spectator build: the friend's live race (else their newest shared race), then each next race
                    // of theirs by itself until Stop spectating.
                    char followed[32] = "";
                    const bool watching = runtime_spectate_following(followed, sizeof followed) && !std::strcmp(followed, f.name);
                    const char* watch = watching ? BbSettings::MenuText("Stop spectating", "Не смотреть")
                                                 : BbSettings::MenuText("Spectate (beta)", "Смотреть (бета)");
                    fit(watch);
                    if (ImGui::Button(watch)) {
                        if (watching) runtime_spectate_stop();
                        else runtime_spectate_watch(f.name);
                    }
                }
                fit(confirm_remove == f.name ? BbSettings::MenuText("Sure? Remove", "Точно удалить?") : "\xE2\x9C\x95");
                if (confirm_remove == f.name) {
                    if (ImGui::Button(BbSettings::MenuText("Sure? Remove", "Точно удалить?"))) {
                        act("remove", f.name);
                        confirm_remove.clear();
                    }
                } else if (ImGui::SmallButton("\xE2\x9C\x95###remove")) {
                    confirm_remove = f.name;
                }
                if (ImGui::IsItemHovered()) ImGui::SetTooltip("%s", BbSettings::MenuText("Remove", "Удалить"));
                ImGui::PopID();
            }
            ImGui::EndTable();
        };
        if (view.friend_count) {
            char head[64];
            std::snprintf(head, sizeof head, BbSettings::MenuText("Online (%d)###friends_online", "В сети (%d)###friends_online"), online);
            if (ImGui::CollapsingHeader(head, ImGuiTreeNodeFlags_DefaultOpen)) {
                if (!online) ImGui::TextDisabled("%s", BbSettings::MenuText("No friends online.", "Нет друзей в сети."));
                else friends_table(true);
            }
            if (view.friend_count > online) {
                bool offline_unread = false;
                for (int i = 0; i < view.friend_count; ++i)
                    if (!view.friends[i].online && UnreadFrom(inbox, view.friends[i].name)) offline_unread = true;
                static bool had_unread = false;
                if (offline_unread && !had_unread) ImGui::SetNextItemOpen(true);
                had_unread = offline_unread;
                std::snprintf(head, sizeof head, BbSettings::MenuText("Offline (%d)###friends_offline", "Не в сети (%d)###friends_offline"),
                              view.friend_count - online);
                if (ImGui::CollapsingHeader(head)) friends_table(false);
            }
        }
        ImGui::EndTabItem();
    }

    // --- Solicitudes: aceptar o rechazar todas de una vez, y las que tu mandaste ---
    if (ImGui::BeginTabItem(tab_requests)) {
        if (!view.incoming_count) {
            ImGui::TextDisabled("%s", BbSettings::MenuText("No friend requests.", "Нет запросов в друзья."));
        } else {
            char label[96];
            if (view.incoming_count > 1) {
                std::snprintf(label, sizeof label, "\xE2\x9C\x94  %s###accept_all", BbSettings::MenuText("Accept all", "Принять все"));
                if (ImGui::Button(label)) {
                    for (int i = 0; i < view.incoming_count; ++i) act("accept", view.incoming[i]);
                }
                ImGui::SameLine();
                std::snprintf(label, sizeof label, "\xE2\x9C\x95  %s###decline_all", BbSettings::MenuText("Decline all", "Отклонить все"));
                if (ImGui::Button(label)) {
                    for (int i = 0; i < view.incoming_count; ++i) act("decline", view.incoming[i]);
                }
            }
            if (ImGui::BeginTable("##requests", 2, ImGuiTableFlags_RowBg | ImGuiTableFlags_SizingStretchProp | ImGuiTableFlags_PadOuterX)) {
                ImGui::TableSetupColumn("##who", ImGuiTableColumnFlags_WidthStretch);
                ImGui::TableSetupColumn("##do", ImGuiTableColumnFlags_WidthFixed);
                for (int i = 0; i < view.incoming_count; ++i) {
                    ImGui::PushID(view.incoming[i]);
                    ImGui::TableNextRow();
                    ImGui::TableNextColumn();
                    ImGui::AlignTextToFramePadding();
                    Avatar(view.incoming[i]);
                    ImGui::TextUnformatted(view.incoming[i]);
                    ImGui::TableNextColumn();
                    std::snprintf(label, sizeof label, "\xE2\x9C\x94  %s###accept", BbSettings::MenuText("Accept", "Принять"));
                    if (ImGui::Button(label)) act("accept", view.incoming[i]);
                    ImGui::SameLine();
                    std::snprintf(label, sizeof label, "\xE2\x9C\x95  %s###decline", BbSettings::MenuText("Decline", "Отклонить"));
                    if (ImGui::Button(label)) act("decline", view.incoming[i]);
                    ImGui::PopID();
                }
                ImGui::EndTable();
            }
        }
        if (view.outgoing_count) {
            MenuSection(BbSettings::MenuText("Requests you sent:", "Ваши запросы:"));
            for (int i = 0; i < view.outgoing_count; ++i) {
                ImGui::PushID(2000 + i);
                ImGui::AlignTextToFramePadding();
                Avatar(view.outgoing[i]);
                ImGui::TextUnformatted(view.outgoing[i]);
                ImGui::SameLine();
                if (ImGui::SmallButton(BbSettings::MenuText("Cancel", "Отменить"))) act("remove", view.outgoing[i]);
                ImGui::PopID();
            }
        }
        ImGui::EndTabItem();
    }

    // --- Agregar: buscar por apodo ---
    if (ImGui::BeginTabItem(tab_add)) {
        ImGui::SetNextItemWidth(ImGui::GetFontSize() * 14.0f);
        const bool enter = ImGui::InputTextWithHint("##friend_search", BbSettings::MenuText("Nickname", "Ник"), query,
                                                    sizeof query, ImGuiInputTextFlags_EnterReturnsTrue);
        ImGui::SameLine();
        if ((ImGui::Button(BbSettings::MenuText("Search", "Найти")) || enter) && std::strlen(query) >= 2) {
            runtime_friends_search(query);
        }
        if (view.searching) {
            ImGui::TextDisabled("%s", BbSettings::MenuText("Searching...", "Поиск..."));
        } else if (view.search_query[0] && !view.search_count) {
            ImGui::TextDisabled(BbSettings::MenuText("No registered nickname starts with \"%s\"",
                                                     "Нет ников, начинающихся с \"%s\""),
                                view.search_query);
        }
        for (int i = 0; i < view.search_count; ++i) {
            const RfPlayer& p = view.search[i];
            const std::string relation = p.relation;
            ImGui::PushID(1000 + i);
            ImGui::AlignTextToFramePadding();
            Avatar(p.name);
            StatusDot(p.online);
            ImGui::SameLine();
            ImGui::TextUnformatted(p.name);
            ImGui::SameLine();
            if (relation == "friend") {
                ImGui::TextDisabled("%s", BbSettings::MenuText("Friend", "Друг"));
            } else if (relation == "sent") {
                ImGui::TextDisabled("%s", BbSettings::MenuText("Request sent", "Запрос отправлен"));
            } else if (relation == "received") {
                if (ImGui::Button(BbSettings::MenuText("Accept", "Принять"))) act("accept", p.name);
            } else if (ImGui::Button(BbSettings::MenuText("Add", "Добавить"))) {
                act("request", p.name);
            }
            ImGui::SameLine();
            if (ImGui::SmallButton(BbSettings::MenuText("Report", "Пожаловаться"))) {
                std::snprintf(g_report_who, sizeof g_report_who, "%s", p.name);
                g_show_report_tab = true;
            }
            ImGui::PopID();
        }
        ImGui::EndTabItem();
    }

    // --- Opciones ---
    if (ImGui::BeginTabItem(tab_options)) {
        auto& s = BbSettings::Get();
        Checkbox(BbSettings::MenuText("Don't show friends' activity", "Не показывать активность друзей"),
                 s.friends_hide_activity);
        Hint(BbSettings::MenuText("No notice when a friend comes online.", "Без уведомлений, когда друг заходит в сеть."));
        bool hide_me = s.friends_hide_me;
        if (ImGui::Checkbox(BbSettings::MenuText("Don't show my activity", "Не показывать мою активность"), &hide_me)) {
            Store(s.friends_hide_me, hide_me, true);
            runtime_friends_set_hidden(hide_me);
        }
        Hint(BbSettings::MenuText("Your friends see you offline and get no notice when you come online.",
                                  "Друзья видят вас не в сети и не получают уведомлений."));
        bool share_races = s.spectate_share;
        if (ImGui::Checkbox(BbSettings::MenuText("Let my friends watch my races", "Друзья могут смотреть мои гонки"),
                            &share_races)) {
            Store(s.spectate_share, share_races, true);
            runtime_spectate_set_share(share_races);
        }
        Hint(BbSettings::MenuText("While you race, your race is sent live to the server so your friends can watch it "
                                  "with Spectate.",
                                  "Пока вы едете, гонка идёт на сервер в прямом эфире, и друзья могут её смотреть."));
        Checkbox(BbSettings::MenuText("Don't show notifications", "Не показывать уведомления"), s.friends_no_notices);
        Hint(BbSettings::MenuText("No friend notices (requests, invitations, friends online). This tab still shows "
                                  "them.",
                                  "Без уведомлений от друзей (запросы, приглашения, друзья в сети). Эта вкладка "
                                  "их по-прежнему показывает."));
        ImGui::EndTabItem();
    }
    ImGui::EndTabBar();
    PrivateConversation(view, inbox, clicked);
}

void Menu() {
    auto& s = BbSettings::Get();
    const ImGuiViewport* viewport = ImGui::GetMainViewport();
    // Where it was moved last (bbport.ini menu_pos, a fraction of the screen), kept on screen.
    ImVec2 pos(viewport->WorkPos.x + 40.0f * base_scale, viewport->WorkPos.y + 40.0f * base_scale);
    if (s.menu_x >= 0.0f && s.menu_y >= 0.0f) {
        const float margin = 80.0f * base_scale;
        pos.x = viewport->WorkPos.x +
                std::clamp(s.menu_x * viewport->WorkSize.x, 0.0f, std::max(viewport->WorkSize.x - margin, 0.0f));
        pos.y = viewport->WorkPos.y +
                std::clamp(s.menu_y * viewport->WorkSize.y, 0.0f, std::max(viewport->WorkSize.y - margin, 0.0f));
    }
    ImGui::SetNextWindowPos(pos, ImGuiCond_Appearing);
    ImGui::SetNextWindowSize(ImVec2(860.0f * base_scale, 0.0f), ImGuiCond_Appearing);   // Tacho: 620 -> 860 (columna)
    ImGui::SetNextWindowBgAlpha(0.40f);   // Tacho: transparente, se ve el juego detras (0.30 era poco contraste)
    bool keep_open = true;
    // SacredFire: the menu title.
    if (!ImGui::Begin(
            BbSettings::MenuText("CTR Nitro-Fueled PC  ·  Insert / L3+R3###bbport_settings",
                                 "CTR Nitro-Fueled PC  ·  Insert / L3+R3###bbport_settings"),
            &keep_open, ImGuiWindowFlags_NoCollapse)) {
        ImGui::End();
        return;
    }
    DrawMenuBackground();   // Tacho: la imagen del CTR detras de pestanas y texto
    TakeAvatars();          // Tacho: fotos de Discord que llegaron (Amigos, Sala)
    // Moved: remembered (saved with the settings when the menu closes).
    if (!ImGui::IsWindowAppearing() && viewport->WorkSize.x > 0.0f && viewport->WorkSize.y > 0.0f) {
        const ImVec2 at = ImGui::GetWindowPos();
        const float fx = (at.x - viewport->WorkPos.x) / viewport->WorkSize.x;
        const float fy = (at.y - viewport->WorkPos.y) / viewport->WorkSize.y;
        if (std::abs(at.x - pos.x) >= 1.0f || std::abs(at.y - pos.y) >= 1.0f) {
            s.menu_x = fx;
            s.menu_y = fy;
            dirty = true;
        }
    }
    ImGui::TextColored(kMenuGrey, BbSettings::MenuText("%.0f FPS  (%.1f ms)", "%.0f FPS  (%.1f мс)"),
                       frame_ms_avg > 0.0f ? 1000.0f / frame_ms_avg : 0.0f, frame_ms_avg);

    // sacredfire: bbport's temporal upscalers, reactive mask and output scaling read the scene of
    // the game bbport was built for and stay off here (bbport_settings.cpp); their sections show
    // only with BB_UPSCALER_MENU=1, for experiments.
    static const bool upscaler_menu = std::getenv("BB_UPSCALER_MENU") != nullptr;
    if (upscaler_menu) {
    ImGui::SeparatorText(BbSettings::MenuText("Temporal upscaler", "Временной апскейлер"));
    const char* upscalers[] = {
        BbSettings::MenuText("Off", "Выкл"), "FSR 3.1", "FSR 4 (INT8)", "FSR 4.1.1 (INT8)",
        BbSettings::MenuText("TAA (native anti-aliasing)", "TAA (нативное сглаживание)")};
    static const char* later[] = {"DLSS", "XeSS"};
    int upscaler = s.upscaler;
    if (ImGui::BeginCombo(BbSettings::MenuText("Upscaler", "Апскейлер"), upscalers[upscaler])) {
        for (int i = 0; i < BbSettings::UpscalerCount; ++i) {
            const bool supported = i == BbSettings::UpscalerFsr4     ? s.fsr4_supported.load()
                                   : i == BbSettings::UpscalerFsr411 ? s.fsr411_supported.load()
                                                                     : true;
            ImGui::BeginDisabled(!supported);
            if (ImGui::Selectable(upscalers[i], i == upscaler)) {
                Store(s.upscaler, i, true);
            }
            ImGui::EndDisabled();
            if (!supported) {
                ImGui::SameLine();
                ImGui::TextDisabled("%s", BbSettings::MenuText("— not supported by this GPU",
                                                         "— не поддерживается видеокартой"));
            }
        }
        for (const char* name : later) {
            ImGui::BeginDisabled();
            ImGui::Selectable(name, false);
            ImGui::EndDisabled();
            ImGui::SameLine();
            ImGui::TextDisabled("%s", BbSettings::MenuText("— in development", "— в работе"));
        }
        ImGui::EndCombo();
    }
    if (const char* problem = s.fsr4_problem.load()) {
        ImGui::PushTextWrapPos();
        ImGui::TextColored(ImVec4(1.0f, 0.5f, 0.3f, 1.0f),
                           BbSettings::MenuText("FSR 4 unavailable: %s", "FSR 4 недоступен: %s"),
                           problem);
        if (!BbSettings::IsFsr4(s.upscaler))
            ImGui::TextUnformatted(BbSettings::MenuText(
                "The mode selected above is active. You can select FSR 4 again.",
                "Активен режим, выбранный выше. FSR 4 можно выбрать снова."));
        ImGui::PopTextWrapPos();
    }
    if (BbSettings::IsFsr4(s.upscaler)) {
        if (s.upscaler == BbSettings::UpscalerFsr411) {
            Hint(BbSettings::MenuText(
                "FSR 4.1.1 in INT8 mode: the model from AMD's 4.1.1 DLL, reproduced in Vulkan "
                "(output matches the DLL). One model for Native through Performance and another "
                "for Ultra Performance. Assets: tools/fsr4cap/build_assets.sh (requires the DLL "
                "and Proton).",
                "FSR 4.1.1 в режиме INT8: модель из DLL AMD 4.1.1, воспроизведённая в Vulkan "
                "(результат совпадает с DLL). Одна модель для Native..Performance и отдельная "
                "для Ultra Performance. Ассеты: tools/fsr4cap/build_assets.sh (нужны DLL и "
                "Proton)."));
        } else {
            Hint(BbSettings::MenuText(
                "FSR 4 in INT8 mode (v07 model from AMD FidelityFX SDK sources). Higher quality "
                "than FSR 3.1, but the pass is more demanding. Changing the preset rebuilds the "
                "model (a brief pause). Assets: tools/fetch_fsr4_assets.sh.",
                "FSR 4 в режиме INT8 (модель v07 из исходников AMD FidelityFX SDK). Качество выше, "
                "чем у FSR 3.1, но проход тяжелее. Смена пресета пересобирает модель (короткая "
                "пауза). Ассеты: tools/fetch_fsr4_assets.sh."));
        }
        Checkbox(BbSettings::MenuText("FSR 4: auto exposure", "FSR 4: авто-экспозиция"),
                 s.fsr4_auto_exposure);
        Checkbox(BbSettings::MenuText("FSR 4: invert jitter sign", "FSR 4: обратный знак jitter"),
                 s.fsr4_invert_jitter);
        Hint(BbSettings::MenuText(
            "For diagnosing ghosting: the FSR 4 network normalizes color by exposure and uses "
            "it to decide when to discard previous frames. Changes apply immediately, without a "
            "restart.",
            "Проверка при гостинге: сеть FSR 4 нормирует цвет по экспозиции и по ней решает, "
            "когда отбросить прошлые кадры. Меняются сразу, без перезапуска."));
    }
    const bool upscaler_on = s.upscaler != BbSettings::UpscalerOff;
    const bool taa = s.upscaler == BbSettings::UpscalerTaa;
    ImGui::BeginDisabled(!upscaler_on);
    ImGui::BeginDisabled(taa);
    int preset = taa ? BbSettings::NativeAA : s.preset.load();
    char preset_label[64];
    std::snprintf(preset_label, sizeof(preset_label), "%s (x%.1f)", BbSettings::PresetName(preset),
                  BbSettings::PresetScale(preset));
    if (ImGui::BeginCombo(BbSettings::MenuText("Preset", "Пресет"), preset_label)) {
        for (int i = 0; i < BbSettings::PresetCount; ++i) {
            char label[64];
            const float scale = BbSettings::PresetScale(i);
            const int output = s.output_res;
            std::snprintf(
                label, sizeof(label),
                BbSettings::MenuText("%s (x%.1f, render %dx%d)", "%s (x%.1f, рендер %dx%d)"),
                BbSettings::PresetName(i), scale,
                int(std::lround(BbSettings::OutputWidths[output] / scale / 2) * 2),
                int(std::lround(BbSettings::OutputHeights[output] / scale / 2) * 2));
            if (ImGui::Selectable(label, i == preset)) {
                Store(s.preset, i, true);
            }
        }
        ImGui::EndCombo();
    }
    ImGui::EndDisabled();
    if (taa) {
        ImGui::TextWrapped("%s", BbSettings::MenuText(
            "TAA anti-aliases the scene at output resolution, without an FSR model or upscaling. "
            "Your saved FSR preset is restored when you select FSR.",
            "TAA сглаживает сцену в разрешении вывода, без модели FSR и апскейлинга. "
            "Сохранённый пресет FSR восстановится при выборе FSR."));
    }
    ImGui::Text(
        BbSettings::MenuText("Active scene render: %d x %d", "Активный рендер сцены: %d x %d"),
        s.active_render_width.load(), s.active_render_height.load());
    if (BbSettings::FixedRenderSession()) {
        ImGui::Text(BbSettings::MenuText("Startup preset: %s", "Пресет при запуске: %s"),
                    BbSettings::PresetName(s.startup_preset));
        if (const char* automatic = std::getenv("BB_AUTO_RENDER_RES");
            automatic && automatic[0] == '1') {
            Hint(BbSettings::MenuText(
                "When output is not 1080p, the entire game renders at the preset resolution "
                "(startup patch): "
                "this is fastest on Steam Deck and weaker GPUs. Preset or output resolution "
                "changes "
                "require a restart. Enable Live resolution changes below to change them without "
                "restarting (post-processing then stays at 1080p, which is slower).",
                "При выводе не 1080p вся игра рисуется в разрешении пресета (патч при запуске): "
                "это быстрее всего на Steam Deck и слабых GPU. Смена пресета или разрешения "
                "вывода — после перезапуска. Пункт «Смена разрешения на лету» ниже включает "
                "смену без перезапуска (постобработка тогда остаётся в 1080p, медленнее)."));
        } else {
            Hint(BbSettings::MenuText(
                "BB_RENDER_RES fixes the scene size at startup. Remove this explicit environment "
                "variable to change resolution and presets without restarting the game.",
                "BB_RENDER_RES фиксирует размер сцены при запуске. Уберите эту явную переменную "
                "для смены разрешения и пресетов без перезапуска игры."));
        }
    } else {
        Hint(BbSettings::MenuText(
            "Native AA: FSR acts as anti-aliasing. Other presets reduce the scene render "
            "resolution "
            "relative to the output. The UI renders at output resolution. "
            "The preset applies from the next frame without restarting the game.",
            "Native AA: FSR работает как сглаживание. Остальные пресеты уменьшают разрешение "
            "отрисовки сцены относительно вывода. Интерфейс рисуется в разрешении вывода. "
            "Пресет применяется со следующего кадра без перезапуска игры."));
    }
    Checkbox(BbSettings::MenuText("Sharpening (RCAS)", "Резкость (RCAS)"), s.sharpen);
    ImGui::BeginDisabled(!s.sharpen);
    Slider(BbSettings::MenuText("Sharpness", "Сила резкости"), s.sharpness, 0.0f, 2.0f);
    Hint(BbSettings::MenuText(
        "Up to 1: the upscaler's own sharpening (RCAS). Above 1 adds another RCAS pass. "
        "Ctrl+click the slider to enter an exact value.",
        "До 1 — резкость самого апскейлера (RCAS). Выше 1 добавляется ещё один проход RCAS. "
        "Ctrl+клик по ползунку — ввести точное значение."));
    ImGui::EndDisabled();
    Checkbox(BbSettings::MenuText("Subpixel jitter", "Субпиксельный сдвиг (jitter)"), s.jitter);
    Hint(BbSettings::MenuText(
        "Each frame shifts the scene by a fraction of a pixel, letting the upscaler reconstruct "
        "more detail from multiple frames. Without it, only history-based anti-aliasing remains.",
        "Каждый кадр сцена сдвигается на долю пикселя, и апскейлер собирает из нескольких "
        "кадров больше деталей. Без него получается только сглаживание по истории."));

    ImGui::SeparatorText(BbSettings::MenuText("Reactive mask", "Маска реактивности"));
    ImGui::BeginDisabled(taa);
    Checkbox(BbSettings::MenuText("Enable mask", "Включить маску"), s.reactive);
    Hint(BbSettings::IsFsr4(s.upscaler)
             ? BbSettings::MenuText(
                   "Marks transparent effects (haze, light, water, particles). FSR 4 takes no "
                   "mask itself: its output is blended with the current frame there, so the "
                   "effects do not drag previous frames along.",
                   "Помечает прозрачные эффекты (дымку, свет, воду, частицы). FSR 4 сам маску не "
                   "принимает: там его результат смешивается с текущим кадром, и эффекты не "
                   "тянут за собой прошлые кадры.")
             : BbSettings::MenuText(
                   "Marks transparent effects (particles, haze) so the upscaler relies less on "
                   "previous frames. Reduces trails behind effects, but shimmering returns "
                   "underneath them.",
                   "Помечает прозрачные эффекты (частицы, дымку), чтобы апскейлер меньше "
                   "опирался на прошлые кадры. Меньше шлейфов за эффектами, но под ними "
                   "возвращается дрожание."));
    ImGui::BeginDisabled(!s.reactive);
    Slider(BbSettings::MenuText("Scale", "Масштаб"), s.reactive_scale, 0.0f, 4.0f);
    Slider(BbSettings::MenuText("Threshold", "Порог"), s.reactive_threshold, 0.0f, 1.0f);
    Slider(BbSettings::MenuText("Maximum", "Максимум"), s.reactive_max, 0.0f, 1.0f);
    bool show_mask = s.debug_view == BbSettings::DebugReactive;
    if (ImGui::Checkbox(BbSettings::MenuText("Show mask (debug)", "Показать маску (отладка)"),
                        &show_mask)) {
        s.debug_view = show_mask ? BbSettings::DebugReactive : BbSettings::DebugNone;
    }
    ImGui::EndDisabled();
    ImGui::EndDisabled();
    Checkbox(BbSettings::MenuText("Character motion vectors", "Векторы движения персонажей"),
             s.object_motion);
    Hint(BbSettings::MenuText(
        "Accurate vectors for animated objects: clothing and weapons break up less "
        "during movement. The static scene does not get an additional pass. "
        "Changes apply after restarting the game.",
        "Точные векторы для анимированных объектов: одежда и оружие меньше рассыпаются "
        "при движении. Статичная сцена не получает дополнительный проход. "
        "Изменение применяется после перезапуска игры."));
    bool show_motion = s.debug_view == BbSettings::DebugMotion;
    if (ImGui::Checkbox(BbSettings::MenuText("Show motion vectors (debug)",
                                             "Показать векторы движения (отладка)"),
                        &show_motion)) {
        s.debug_view = show_motion ? BbSettings::DebugMotion : BbSettings::DebugNone;
    }
    Hint(BbSettings::MenuText(
        "Red/green: horizontal/vertical motion (8 pixels = full brightness). "
        "Blue: the pixel received an accurate object vector, not just camera motion. "
        "The upscaler treats a moving object with no blue or red/green as "
        "stationary, causing trails.",
        "Красный/зелёный: движение по горизонтали/вертикали (8 пикселей = полная яркость). "
        "Синий: пиксель получил точный вектор объекта, а не только движение камеры. "
        "Движущийся предмет без синего и без красного/зелёного апскейлер считает "
        "неподвижным, отсюда шлейф."));
    ImGui::EndDisabled(); // upscaler off

    ImGui::SeparatorText(BbSettings::MenuText("Output resolution", "Разрешение вывода"));
    static const char* outputs[] = {"1280 x 720", "1920 x 1080", "2560 x 1440", "3840 x 2160"};
    int output = s.output_res;
    if (ImGui::BeginCombo(BbSettings::MenuText("Output resolution", "Разрешение вывода"),
                          outputs[output])) {
        for (int i = 0; i < BbSettings::OutputCount; ++i) {
            if (ImGui::Selectable(outputs[i], i == output)) {
                Store(s.output_res, i, true);
            }
        }
        ImGui::EndCombo();
    }
    if (BbSettings::FixedRenderSession()) {
        Hint(BbSettings::MenuText(
            "Size of the final frame and UI. The preset sets the scene size relative to "
            "the output: 4K Performance = 1920x1080. Applies after restarting the game.",
            "Размер готового кадра и интерфейса. Пресет задаёт размер сцены относительно "
            "вывода: 4K Performance = 1920x1080. Применяется после перезапуска игры."));
    } else {
        Hint(BbSettings::MenuText(
            "The final frame and UI size changes at the next frame boundary. "
            "The preset sets the scene size relative to the output: 4K Performance = 1920x1080. "
            "Changing the size resets FSR history and may cause a brief pause.",
            "Размер готового кадра и интерфейса меняется на границе следующего кадра. "
            "Пресет задаёт размер сцены относительно вывода: 4K Performance = 1920x1080. "
            "Смена размера сбрасывает историю FSR и может вызвать короткую паузу."));
    }
    const char* live_modes[] = {BbSettings::MenuText("Auto (based on GPU)", "Авто (по видеокарте)"),
                                BbSettings::MenuText("Off (faster)", "Выключена (быстрее)"),
                                BbSettings::MenuText("On", "Включена")};
    int live = s.live_resolution + 1;
    if (ImGui::BeginCombo(
            BbSettings::MenuText("Live resolution changes", "Смена разрешения на лету"),
            live_modes[live])) {
        for (int i = 0; i < 3; ++i) {
            if (ImGui::Selectable(live_modes[i], i == live)) {
                Store(s.live_resolution, i - 1, true);
            }
        }
        ImGui::EndCombo();
    }
    Hint(BbSettings::MenuText(
        "On: output resolution and preset change without restarting, but game post-processing "
        "stays at 1080p, which is noticeably slower on Steam Deck and older GPUs. "
        "Off: everything renders at the preset resolution, and changes require a restart. Auto "
        "enables this on powerful discrete GPUs. Applies after restarting the game.",
        "Включена: разрешение вывода и пресет меняются без перезапуска, но постобработка игры "
        "остаётся в 1080p — на Steam Deck и старых видеокартах это заметно медленнее. "
        "Выключена: всё рисуется в разрешении пресета, смена — через перезапуск. Авто включает "
        "её на мощных дискретных видеокартах. Применяется после перезапуска игры."));
    }
    // Game patches (patches/CrashTeamRacing.xml): bbport's own game-effect patches went with its
    // Bloodborne profile (removed 2026-10-09).
    // v0.4: the menu in tabs, in the launcher's look (ApplyMenuTheme).
    // Tacho: columna de apartados a la izquierda y el contenido a la derecha, con su propio desplazamiento.
    const float body_height = 470.0f * base_scale;
    DrawSideColumn(200.0f * base_scale, body_height);
    ImGui::SameLine();
    ImGui::BeginChild("##menu_body", ImVec2(0.0f, body_height), ImGuiChildFlags_None);
    // Tacho: los apartados de la columna, en este orden (Amigos primero). Los bloques de abajo usan estas banderas.
    const char* report_label = BbSettings::MenuText("Report", "Пожаловаться");
    if (g_show_report_tab) side_tabs.selected = report_label;   // "Reportar" desde Amigos: abre ese apartado
    g_show_report_tab = false;
    const bool friends_page = SideTab("\xE2\x98\xBA", BbSettings::MenuText("Friends", "Друзья"));       // carita
    const bool room_page = SideTab("\xE2\x9A\x91", BbSettings::MenuText("Room", "Комната"));            // bandera
    // estrella; the background search is still in development: no page unless BB_RANKED_QUEUE=1
    const bool ranked_page = runtime_ranked_queue_available() &&
                             SideTab("\xE2\x98\x85", BbSettings::MenuText("Ranked", "Рейтинг"));
    const bool voice_page = SideTab("\xE2\x99\xAA", BbSettings::MenuText("Voice", "Голос"));             // nota
    const bool replays_page = SideTab("\xE2\x96\xB6", BbSettings::MenuText("Replays", "Повторы"));      // play
    const bool report_page = SideTab("\xE2\x9A\xA0", report_label);                                     // aviso
    const bool settings_page = SideTab("\xE2\x98\x80", BbSettings::MenuText("Picture and performance",
                                                                            "Изображение и скорость"));  // sol
    const bool controllers_page = SideTab("\xE2\x9C\x9C", BbSettings::MenuText("Controllers", "Контроллеры"));   // cruceta
    // "Imagen y rendimiento": 4 pestanas arriba (General, Imagen, Juego, Rendimiento); solo se dibuja la elegida.
    int settings_sub = -1;
    if (settings_page && ImGui::BeginTabBar("##settings_tabs", ImGuiTabBarFlags_FittingPolicyResizeDown)) {
        const char* names[4] = {BbSettings::MenuText("General", "Общие"), BbSettings::MenuText("Picture", "Изображение"),
                                BbSettings::MenuText("Game", "Игра"), BbSettings::MenuText("Performance", "Производительность")};
        const char* icons[4] = {"\xE2\x9A\x99", "\xE2\x98\x80", "\xE2\x98\x85", "\xE2\x9A\xA1"};   // engrane sol estrella rayo
        for (int i = 0; i < 4; ++i) {
            char label[96];
            std::snprintf(label, sizeof label, "%s  %s###settings_%d", icons[i], names[i], i);
            if (ImGui::BeginTabItem(label)) {
                settings_sub = i;
                ImGui::EndTabItem();
            }
        }
        ImGui::EndTabBar();
    }
    if (settings_sub == 0) {   // General (antes su propio apartado)
    MenuSection(BbSettings::MenuText("Display", "Экран"));
    {
        Checkbox(BbSettings::MenuText("Fullscreen", "Полный экран"), s.fullscreen);
        Hint(BbSettings::MenuText("Fullscreen on the game's display (BB_DISPLAY). "
                                  "Applies at once; BB_FULLSCREEN=1 at start.",
                                  "Полный экран на дисплее игры (BB_DISPLAY). "
                                  "Сразу; BB_FULLSCREEN=1 при запуске."));
        Checkbox(BbSettings::MenuText("Borderless window", "Без рамок"), s.borderless);
        Hint(BbSettings::MenuText("Remove window borders in windowed mode.",
                                  "Убрать рамку окна в оконном режиме."));
    }

    // SacredFire: the game's volume (runtime_audio.c reads it for every buffer).
    MenuSection(BbSettings::MenuText("Sound", "Звук"));
    {
        int volume = s.volume;
        const bool changed = ImGui::SliderInt(BbSettings::MenuText("Volume", "Громкость"), &volume, 0, 200, "%d%%");
        Store(s.volume, std::clamp(volume, 0, 200), changed);
        Hint(BbSettings::MenuText("100% is the level the game was mixed at; above it the loudest peaks are "
                                  "rounded off. Applies at once.",
                                  "100% — уровень, на котором сведена игра; выше самые громкие пики "
                                  "сглаживаются. Сразу."));
        bool muted = s.muted;
        if (ImGui::Checkbox(BbSettings::MenuText("Mute (Ctrl+M)", "Без звука (Ctrl+M)"), &muted)) s.muted = muted;
        Hint(BbSettings::MenuText("The game's sound off, the volume above kept. Ctrl+M switches it from anywhere, "
                                  "the menu closed too. Back on when the game starts again.",
                                  "Звук игры выключен, громкость сохраняется. Ctrl+M переключает в любой момент, "
                                  "и при закрытом меню. Включается снова при следующем запуске."));
    }

    MenuSection(BbSettings::MenuText("Other", "Прочее"));
    Checkbox(BbSettings::MenuText("FPS counter in corner", "Счётчик FPS в углу"), s.show_fps);
    Checkbox(BbSettings::MenuText("Ping counter in corner", "Счётчик пинга в углу"), s.show_ping);
    {
        // Where trophy and friend notices show (NoticeBox), in NoticePosition order.
        const char* places[] = {BbSettings::MenuText("Top right", "Вверху справа"),
                                BbSettings::MenuText("Top left", "Вверху слева"),
                                BbSettings::MenuText("Bottom right", "Внизу справа"),
                                BbSettings::MenuText("Bottom left", "Внизу слева"),
                                BbSettings::MenuText("Top centre", "Вверху по центру"),
                                BbSettings::MenuText("Bottom centre", "Внизу по центру")};
        int place = std::clamp(s.notice_position.load(), 0, int(BbSettings::NoticeCount) - 1);
        ImGui::SetNextItemWidth(ImGui::GetFontSize() * 13.0f);
        if (ImGui::Combo(BbSettings::MenuText("Notifications position", "Положение уведомлений"), &place, places,
                         int(BbSettings::NoticeCount))) {
            Store(s.notice_position, place, true);
            Notify(BbSettings::MenuText("Notifications", "Уведомления"), BbSettings::MenuText("They show here", "Они появятся здесь"),
                   "", 0, nullptr, 0);
        }
        Hint(BbSettings::MenuText("Trophies, friends and other notices. Applies at once.",
                                  "Трофеи, друзья и другие уведомления. Сразу."));
    }
    {
        // Always readable, whatever the menu's language.
        static const char* languages[] = {"Auto", "English", "Русский", "Español", "Français", "Português", "Deutsch",
                                          "Italiano"};
        int language = s.automatic_menu_language ? 0 : 1 + int(s.menu_language.load());
        ImGui::SetNextItemWidth(ImGui::GetFontSize() * 10.0f);
        if (ImGui::Combo("Language / Idioma", &language, languages, int(std::size(languages)))) {
            s.automatic_menu_language = language == 0;
            s.menu_language = language == 0 ? BbSettings::AutomaticMenuLanguage()
                                            : BbSettings::MenuLanguage(language - 1);
            BbSettings::Save();
        }
    }
    /* (Tacho: fin de apartado, sin barra de pestanas) */
    }

    if (friends_page) FriendsTab();
    if (room_page) RoomTab();
    if (ranked_page) RankedTab();
    if (voice_page) VoiceTab();
    else if (BbVoice::Testing()) BbVoice::SetTest(false); // the test ends with the tab
    if (replays_page) ReplaysTab();
    if (report_page) ReportTab();

    if (settings_sub == 1) {   // Imagen
    MenuSection(BbSettings::MenuText("Resolution and upscaling", "Разрешение и апскейл"));
    // SacredFire: the scene resolution (render_res) replaces the 1080p Pro patch's checkbox; a
    // DLSS quality mode sets it instead (scripts/patches.py render_plan).
    const bool dlss_sized = s.temporal == BbSettings::TemporalDlss && s.dlss_quality > 0;
    const bool ultrawide = s.ultrawide == 1;
    const int ratio = std::clamp(s.aspect_ratio.load(), 0, BbSettings::AspectRatioCount - 1);
    if (ImGui::BeginCombo(BbSettings::MenuText("Aspect ratio", "Соотношение сторон"), BbSettings::AspectRatioNames[ratio])) {
        for (int i = 0; i < BbSettings::AspectRatioCount; ++i) {
            if (ImGui::Selectable(BbSettings::AspectRatioNames[i], i == ratio)) {
                s.SetAspectRatio(i);
                dirty = true;
            }
        }
        ImGui::EndCombo();
    }
    Hint(BbSettings::MenuText("Changes the display layout. Restart to apply.",
                              "Меняет формат изображения. Требуется перезапуск."));
    {
        static const char* labels[] = {"480p", "720p", "1080p", "1440p", "1620p", "2160p"};
        const int current = s.render_res;
        const char* preview =
            dlss_sized    ? BbSettings::MenuText("(DLSS quality decides)", "(решает качество DLSS)")
            : current >= 0 ? labels[current]
                           : BbSettings::MenuText("(game patches decide)", "(решают патчи)");
        char observed[32];
        if (s.LiveGraphics() && s.native_scene_height > 0 && (!s.native_resolution_requested || dlss_sized)) {
            std::snprintf(observed, sizeof(observed), "%dp", s.native_scene_height.load());
            preview = observed;
        }
        ImGui::BeginDisabled((dlss_sized || ultrawide) && !s.LiveGraphics());
        if (ImGui::BeginCombo(BbSettings::MenuText("Internal resolution", "Внутреннее разрешение"),
                              preview)) {
            for (int r = 0; r < BbSettings::RenderResCount; ++r) {
                if (ImGui::Selectable(labels[r], r == current)) {
                    s.SetRenderResolution(r);
                    dirty = true;
                    std::printf("Menu: render_res = %d (%s)\n", BbSettings::RenderResHeights[r],
                                s.LiveGraphics() ? "applies live" : "applies after the restart");
                }
            }
            ImGui::EndCombo();
        }
        ImGui::EndDisabled();
        if (s.LiveGraphics()) {
            Hint(BbSettings::MenuText("Changes the 3D scene resolution immediately. The UI keeps its current size.",
                                     "Разрешение 3D-сцены меняется сразу. Размер интерфейса сохраняется."));
        } else Hint(BbSettings::MenuText(
            "The size the game draws its 3D scene at. Above 1080p it uses the game's PS4 Pro path "
            "and the picture is output at 4K; on a 1080p screen that smooths jagged edges. 4K needs "
            "a strong GPU.",
            "Размер, в котором игра рисует 3D-сцену. Выше 1080p используется режим PS4 Pro, кадр "
            "выводится в 4K; на экране 1080p это сглаживает края. Для 4K нужна мощная видеокарта."));
    }
    // SacredFire: one upscaler at a time (bbport.ini temporal): FSR 1 (spatial) or the temporal
    // ones, FSR 3, DLSS and FSR 4 (vk_ctr_fsr3). Live; DLSS's quality mode and output need a
    // restart. FSR 4 is listed only with its model files and an INT8-capable GPU.
    {
        static constexpr const char* labels[BbSettings::TemporalCount] = {
            "Off", "AMD FSR 1", "AMD FSR 3 (experimental)", "NVIDIA DLSS (experimental)",
            "AMD FSR 4 (experimental)"};
        const int current = std::clamp(s.temporal.load(), 0, BbSettings::TemporalCount - 1);
        const bool fsr4 = BbSettings::Fsr4Available();
        if (ImGui::BeginCombo(BbSettings::MenuText("Upscaling", "Апскейл"), BbSettings::Label(labels[current]))) {
            for (int t = 0; t < BbSettings::TemporalCount; ++t) {
                if (t == BbSettings::TemporalFsr4 && !fsr4 && t != current) continue;
                if (ImGui::Selectable(BbSettings::Label(labels[t]), t == current)) {
                    Store(s.temporal, t, t != current);
                }
            }
            ImGui::EndCombo();
        }
        Hint(BbSettings::MenuText(
            "FSR 1 enlarges a smaller scene with sharper edges than the game's plain stretch. "
            "FSR 3 and DLSS rebuild detail over several frames from the game's depth and motion, "
            "and smooth edges even at the same resolution. DLSS needs an NVIDIA RTX card and FSR 4 "
            "a GPU with INT8 support (FSR 3 runs otherwise). Applies at once.",
            "FSR 1 увеличивает сцену чётче простого растяжения. FSR 3 и DLSS восстанавливают "
            "детали за несколько кадров. DLSS нужна видеокарта RTX. Применяется сразу."));
    }
    if (s.temporal == BbSettings::TemporalDlss) {
        static constexpr const char* qualities[BbSettings::DlssQualityCount] = {
            "Auto (internal resolution)", "DLAA (native)", "Quality", "Balanced", "Performance",
            "Ultra Performance"};
        const int quality = std::clamp(s.dlss_quality.load(), 0, BbSettings::DlssQualityCount - 1);
        if (ImGui::BeginCombo(BbSettings::MenuText("DLSS quality", "Качество DLSS"), BbSettings::Label(qualities[quality]))) {
            for (int q = 0; q < BbSettings::DlssQualityCount; ++q) {
                if (ImGui::Selectable(BbSettings::Label(qualities[q]), q == quality)) {
                    Store(s.dlss_quality, q, q != quality);
                }
            }
            ImGui::EndCombo();
        }
        Hint(BbSettings::MenuText(
            "Auto keeps the internal resolution above. The others render at NVIDIA's share of the "
            "DLSS output: Quality 67%, Balanced 58%, Performance 50%, Ultra Performance 33%, DLAA "
            "100%. Quality changes apply live; changing DLSS output requires a restart.",
            "Авто: внутреннее разрешение выше. Качество меняется сразу; вывод DLSS требует перезапуска."));
        if (quality > 0) {
            static constexpr const char* outputs[] = {"1920 x 1080", "3840 x 2160 (4K)"};
            const int output = s.dlss_output ? 1 : 0;
            if (ImGui::BeginCombo(BbSettings::MenuText("DLSS output", "Вывод DLSS"), outputs[output])) {
                for (int o = 0; o < 2; ++o) {
                    if (ImGui::Selectable(outputs[o], o == output)) {
                        Store(s.dlss_output, o, o != output);
                    }
                }
                ImGui::EndCombo();
            }
        }
        // Shown as transformer, transformer K, CNN (the indices of DlssModelNames: 0, 2, 1). A
        // change makes the renderers create a new DLSS feature (its preset is part of it).
        struct Model {
            int value;
            const char* label;
        };
        static constexpr Model models[] = {
            {0, "Transformer (recommended)"},
            {2, "Transformer K (lighter)"},
            {1, "CNN"},
        };
        const int model = std::clamp(s.dlss_model.load(), 0, BbSettings::DlssModelCount - 1);
        const char* preview = models[0].label;
        for (const auto& m : models) {
            if (m.value == model) preview = m.label;
        }
        if (ImGui::BeginCombo(BbSettings::MenuText("DLSS model", "Модель DLSS"), BbSettings::Label(preview))) {
            for (const auto& m : models) {
                if (ImGui::Selectable(BbSettings::Label(m.label), m.value == model)) {
                    Store(s.dlss_model, m.value, m.value != model);
                }
            }
            ImGui::EndCombo();
        }
        Hint(BbSettings::MenuText(
            "Transformer: NVIDIA's current model (DLSS 4), sharper and steadier, a little heavier. "
            "Transformer K: preset K in every mode, lighter than the default presets of Performance (M) "
            "and Ultra Performance (L). "
            "CNN: the older model (preset E), lighter; NVIDIA marks it deprecated. Applies at once.",
            "Transformer: текущая модель NVIDIA. Transformer K: пресет K во всех режимах, легче в "
            "Performance и Ultra Performance. CNN: старая, легче. Применяется сразу."));
    }
    if (s.temporal == BbSettings::TemporalFsr3 || s.temporal == BbSettings::TemporalFsr4) {
        Slider(BbSettings::MenuText("FSR sharpness", "Резкость FSR"), s.fsr3_sharpness, 0.0f, 1.0f);
    }

    /* (Tacho: fin de apartado, sin barra de pestanas) */
    }
    if (settings_sub == 2) {   // Tacho: Juego, pestana de "Imagen y rendimiento" (antes su propio apartado)
    MenuSection(BbSettings::MenuText("Game patches", "Патчи игры"));
    for (int g = 0; g < BbSettings::GamePatchCount; ++g) {
        const auto& patch = BbSettings::GamePatches[g];
        if (std::strcmp(patch.key, "patch_pro_1080p") == 0) continue; // see Internal resolution
        const bool before = s.game_patches[g];
        if (g == 1) {
            bool enabled = !before;
            if (ImGui::Checkbox(BbSettings::MenuText("Motion blur", "Размытие в движении"), &enabled))
                Store(s.game_patches[g], !enabled, true);
        } else Checkbox(BbSettings::MenuText(patch.label, patch.label_ru), s.game_patches[g]);
        if (before != s.game_patches[g]) {
            std::printf("Menu: %s = %d (%s)\n", patch.key, int(s.game_patches[g]),
                        s.LiveGraphics() && g < 2 ? "applies live" : "applies after the restart");
        }
    }
    Hint(BbSettings::MenuText(s.LiveGraphics() ? "FPS Unlock and Motion Blur apply live. Other game patches require a restart." :
                                                   "Game patch changes require a restart.",
                              "FPS Unlock и размытие в движении применяются сразу. Другие патчи требуют перезапуска."));

    /* (Tacho: fin de apartado, sin barra de pestanas) */
    }
    // SacredFire: controller ports for split screen. Each port takes one connected gamepad; the
    // runtime logs the matching user in and reads that pad for it. Port 1 is the player.
    if (controllers_page) {
    MenuSection(BbSettings::MenuText("Controllers (split screen)", "Контроллеры (разделённый экран)"));
    {
        bool split_auto = s.split_auto;
        if (ImGui::Checkbox(BbSettings::MenuText("Assign controllers automatically (each one connected is the next player)",
                                                 "Назначать контроллеры автоматически (каждый подключённый — следующий игрок)"),
                            &split_auto)) {
            s.split_auto = split_auto;
            BbSettings::Save();
        }
        ImGui::TextDisabled("%s", BbSettings::MenuText("Players 2-4 left on (none) get the controllers in the order they were "
                                                       "connected. Off: one person can switch controllers freely.",
                                                       "Игроки 2-4 с (нет) получают контроллеры в порядке подключения. "
                                                       "Выкл.: один человек может свободно менять контроллеры."));
        int count = 0;
        SDL_JoystickID* ids = SDL_GetGamepads(&count);
        // Identical controllers share one GUID and name: they are listed once ("x2"), and choosing
        // that entry for two ports gives each port one of them (runtime_pad.c). Listed twice, they
        // were two menu items with one ImGui ID (issue #43).
        std::vector<std::pair<std::string, std::string>> pads; // guid, label
        std::vector<int> copies;
        for (int i = 0; ids && i < count; ++i) {
            char guid[33];
            SDL_GUIDToString(SDL_GetGamepadGUIDForID(ids[i]), guid, sizeof guid);
            const auto known = std::find_if(pads.begin(), pads.end(), [&](const auto& pad) { return pad.first == guid; });
            if (known != pads.end()) {
                ++copies[size_t(known - pads.begin())];
                continue;
            }
            const char* name = SDL_GetGamepadNameForID(ids[i]);
            pads.emplace_back(guid, std::string(name ? name : "gamepad") + "  [" + std::string(guid).substr(0, 8) + "]");
            copies.push_back(1);
        }
        SDL_free(ids);
        for (size_t i = 0; i < pads.size(); ++i) {
            if (copies[i] > 1) pads[i].second += "  x" + std::to_string(copies[i]);
        }
        bool changed = false;
        for (int p = 0; p < BbSettings::ControllerPorts; ++p) {
            std::string current;
            {
                std::lock_guard lk{BbSettings::PortsMutex()};
                current = s.ports[size_t(p)].data();
            }
            // Ports 2-4 can take the keyboard: that player plays on it and port 1 keeps its gamepad.
            const char* keyboard = BbSettings::MenuText("Keyboard", "Клавиатура");
            std::string label = current.empty() ? (p == 0 ? BbSettings::MenuText("(first / last used)", "(первый / последний использованный)") : BbSettings::MenuText("(none)", "(нет)")) : current;
            if (p > 0 && current == "keyboard") label = keyboard;
            for (const auto& [guid, text] : pads) {
                if (guid == current) label = text;
            }
            char title[32];
            std::snprintf(title, sizeof title, "%s %d", BbSettings::MenuText("Port", "Порт"), p + 1);
            if (ImGui::BeginCombo(title, label.c_str())) {
                if (ImGui::Selectable(p == 0 ? BbSettings::MenuText("(first / last used)", "(первый / последний использованный)") : BbSettings::MenuText("(none)", "(нет)"), current.empty())) {
                    std::lock_guard lk{BbSettings::PortsMutex()};
                    s.ports[size_t(p)][0] = 0;
                    changed = true;
                }
                if (p > 0 && ImGui::Selectable(keyboard, current == "keyboard")) {
                    std::lock_guard lk{BbSettings::PortsMutex()};
                    for (auto& other : s.ports) {  // one player on the keyboard
                        if (std::strcmp(other.data(), "keyboard") == 0) other[0] = 0;
                    }
                    std::snprintf(s.ports[size_t(p)].data(), s.ports[size_t(p)].size(), "keyboard");
                    changed = true;
                }
                for (size_t i = 0; i < pads.size(); ++i) {
                    const auto& [guid, text] = pads[i];
                    ImGui::PushID(int(i));
                    if (ImGui::Selectable(text.c_str(), guid == current)) {
                        std::lock_guard lk{BbSettings::PortsMutex()};
                        std::snprintf(s.ports[size_t(p)].data(), s.ports[size_t(p)].size(), "%s", guid.c_str());
                        changed = true;
                    }
                    ImGui::PopID();
                }
                ImGui::EndCombo();
            }
            // What the port plays with right now, automatic ports and identical controllers
            // included; green while it presses something, to tell the controllers apart.
            PadStatus now;
            {
                std::lock_guard lk{pad_status_mutex};
                now = pad_status[p];
            }
            ImGui::Indent();
            if (now.name.empty()) {
                ImGui::TextColored(kMenuGrey, "%s", BbSettings::MenuText("No controller", "Нет контроллера"));
            } else {
                const char* with = now.name == "keyboard" ? keyboard : now.name.c_str();
                ImGui::TextColored(now.pressing ? kFriendGreen : kMenuText, "%s %s%s",
                                   BbSettings::MenuText("Playing:", "Играет:"), with,
                                   now.pressing ? BbSettings::MenuText("  (pressing)", "  (нажато)") : "");
            }
            ImGui::Unindent();
        }
        if (changed) {
            BbSettings::Save();
        }
        ImGui::TextDisabled("%s", BbSettings::MenuText("Press a button on a controller: its player's line turns green.",
                                                       "Нажмите кнопку на контроллере: строка его игрока станет зелёной."));
        ImGui::TextDisabled("%s", BbSettings::MenuText("Ports 2-4 log in as Player 2-4 while their gamepad is connected "
                                                       "(the keyboard: always; port 1 then has the gamepad only)",
                                                 "Порты 2-4 входят как Player 2-4, пока подключён их геймпад "
                                                 "(клавиатура: всегда; у порта 1 тогда только геймпад)"));
    }

    // SacredFire: the Steam Deck sometimes shows a controller connected after launch only to a
    // fresh enumeration; the runtime restarts SDL's gamepad subsystem on the next input sample.
    if (ImGui::Button(BbSettings::MenuText("Rescan controllers", "Переопознать контроллеры"))) {
        pad_rescan_requested.store(true, std::memory_order_relaxed);
    }
    Hint(BbSettings::MenuText("For a controller connected after the game started and not seen by it.",
                              "Для контроллера, подключённого после запуска игры и не замеченного ею."));
    /* (Tacho: fin de apartado, sin barra de pestanas) */
    }

    // SacredFire: performance (both apply at once).
    if (settings_sub == 3) {   // Tacho: Rendimiento, pestana de "Imagen y rendimiento"
    MenuSection(BbSettings::MenuText("Performance", "Производительность"));
    {
        // The fixed limits plus the launcher's custom one (e.g. 75 for a 75 Hz screen).
        const int current = s.fps_limit;
        const int custom = BbSettings::SessionFpsLimitCustom(current);
        int limits[BbSettings::FpsLimitCount + 1];
        const int count = BbSettings::FpsLimitChoices(custom, limits);
        auto name = [](int limit) -> std::string {
            if (limit == 0) return BbSettings::MenuText("No limit", "Без ограничения");
            if (limit == 72) return BbSettings::MenuText("72 (half of 144 Hz)", "72 (половина 144 Гц)");
            return std::to_string(limit);
        };
        // HeightLarge: with a custom limit the list has 9 entries; the default height shows 8.
        if (ImGui::BeginCombo(BbSettings::MenuText("FPS limit", "Ограничение FPS"), name(current).c_str(),
                              ImGuiComboFlags_HeightLarge)) {
            for (int i = 0; i < count; ++i) {
                if (ImGui::Selectable(name(limits[i]).c_str(), limits[i] == current)) {
                    Store(s.fps_limit, limits[i], true);
                }
            }
            ImGui::EndCombo();
        }
        Hint(BbSettings::MenuText(
            "With the 60 FPS patch the game runs as fast as your PC allows. 60 is the pace it was "
            "made for; on a 144 Hz screen without G-Sync/FreeSync, 72 divides the refresh evenly "
            "(240 does the same on a 240 Hz screen). Applies at once.",
            "С патчем 60 FPS игра идёт так быстро, как позволяет ПК. 60 — темп, для которого она "
            "сделана; на экране 144 Гц без G-Sync/FreeSync 72 делит частоту ровно (240 — то же "
            "на экране 240 Гц). Сразу."));
        // Low latency (bbport_low_latency.h): only where the GPU's driver has it.
        if (const int backend = s.low_latency_backend) {
            const char* const modes[] = {BbSettings::MenuText("Off", "Выкл."), BbSettings::MenuText("On", "Вкл."),
                                         BbSettings::MenuText("On + boost", "Вкл. + Boost")};
            const int current = std::clamp(s.low_latency.load(), 0, 2);
            const int count = backend == BbLatency::AntiLag ? 2 : 3;
            if (ImGui::BeginCombo(BbSettings::MenuText("Low latency", "Низкая задержка"),
                                  modes[std::min(current, count - 1)])) {
                for (int i = 0; i < count; ++i) {
                    if (ImGui::Selectable(modes[i], i == current)) {
                        Store(s.low_latency, i, true);
                    }
                }
                ImGui::EndCombo();
            }
            Hint(BbSettings::MenuText(
                "The driver starts each frame just in time, so your controls reach the screen sooner when the GPU is the limit. Boost also keeps the GPU clocks high. NVIDIA Reflex or AMD Anti-Lag 2, as your GPU has it. Applies at once.",
                "Драйвер начинает каждый кадр точно вовремя, и управление быстрее доходит до экрана, когда игру ограничивает видеокарта. Boost также держит высокие частоты видеокарты. NVIDIA Reflex или AMD Anti-Lag 2 — что есть у видеокарты. Сразу."));
            if (const float ms = BbLatency::MeasuredMs(); ms > 0.0f) {
                ImGui::TextDisabled("%s: %.1f ms", backend == BbLatency::AntiLag ? "AMD Anti-Lag 2" : "NVIDIA Reflex", ms);
            }
        }
        Checkbox(BbSettings::MenuText("Compile shaders in the background (experimental)",
                                      "Компилировать шейдеры в фоне (экспериментально)"),
                 s.async_pipelines);
        Hint(BbSettings::MenuText(
            "A shader seen for the first time no longer pauses the game: an effect may appear a "
            "frame or two late instead. Shaders seen before load at start either way. Experimental.",
            "Новый шейдер больше не останавливает игру: эффект может появиться на кадр-два позже. "
            "Уже виденные шейдеры загружаются при запуске в любом случае. Экспериментально."));
    }

    /* (Tacho: fin de apartado, sin barra de pestanas) */
    }
    ImGui::EndChild();   // Tacho: ##menu_body
    SideTabsFinish();

    const bool restart = s.GraphicsRestartRequired() || BbSettings::ResolutionNeedsRestart() ||
                         BbSettings::RenderSizeNeedsRestart();
    if (restart) {
        ImGui::TextColored(kMenuYellow, "%s",
                           BbSettings::MenuText("Changes apply after restarting the game",
                                                "Изменения применятся после перезапуска игры"));
        if (ImGui::Button(
                BbSettings::MenuText("Apply and restart game", "Применить и перезапустить игру"))) {
            BbSettings::Save();
            runtime_restart();
        }
    }


    ImGui::Separator();
    ImGui::Spacing();
    char close_label[96], quit_label[128];   // Tacho: iconos en los botones
    std::snprintf(close_label, sizeof(close_label), "\xE2\x9C\x95  %s###menu_close", BbSettings::MenuText("Close", "Закрыть"));
    std::snprintf(quit_label, sizeof(quit_label), "\xE2\x86\xAA  %s",
                  BbSettings::MenuText("Quit game###quit_game", "Выйти из игры###quit_game"));
    if (ImGui::Button(close_label)) {
        keep_open = false;
    }
    ImGui::SameLine();
    const char* quit_title = BbSettings::MenuText("Exit game###confirm_quit", "Выход из игры###confirm_quit");
    if (ImGui::Button(quit_label)) {
        quit_dialog_open = true;
        ImGui::OpenPopup(quit_title);
    }
    ImGui::SameLine();
    ImGui::TextDisabled("%s", BbSettings::MenuText("Settings are saved to bbport.ini",
                                             "Настройки сохраняются в bbport.ini"));
    ImGui::SetNextWindowPos(ImGui::GetMainViewport()->GetCenter(), ImGuiCond_Appearing, ImVec2(0.5f, 0.5f));
    if (ImGui::BeginPopupModal(quit_title, nullptr, ImGuiWindowFlags_AlwaysAutoResize)) {
        ImGui::TextUnformatted(BbSettings::MenuText("Are you sure you want to exit the game?", "Вы действительно хотите выйти из игры?"));
        if (ImGui::Button(BbSettings::MenuText("Confirm", "Подтвердить"))) {
            quit_dialog_open = false;
            ImGui::CloseCurrentPopup();
            QuitGame();
        }
        ImGui::SameLine();
        const bool back = ImGui::Button(BbSettings::MenuText("Back", "Назад"));
        ImGui::SetItemDefaultFocus();
        if (back || ImGui::IsKeyPressed(ImGuiKey_Escape) || ImGui::IsKeyPressed(ImGuiKey_GamepadFaceRight)) {
            quit_dialog_open = false;
            ImGui::CloseCurrentPopup();
        }
        ImGui::EndPopup();
    }
    ImGui::End();
    if (!keep_open) {
        SetOpen(false);
    }
}

void FpsCounter() {
    const ImGuiViewport* viewport = ImGui::GetMainViewport();
    const float pad = 12.0f * base_scale;
    ImGui::SetNextWindowPos(
        ImVec2(viewport->WorkPos.x + viewport->WorkSize.x - pad, viewport->WorkPos.y + pad),
        ImGuiCond_Always, ImVec2(1.0f, 0.0f));
    ImGui::SetNextWindowBgAlpha(0.5f);
    ImGui::Begin("##fps", nullptr,
                 ImGuiWindowFlags_NoDecoration | ImGuiWindowFlags_AlwaysAutoResize |
                     ImGuiWindowFlags_NoInputs | ImGuiWindowFlags_NoNav |
                     ImGuiWindowFlags_NoFocusOnAppearing);
    const auto& s = BbSettings::Get();
    ImGui::Text(BbSettings::MenuText("%.0f FPS  %.1f ms  %s", "%.0f FPS  %.1f мс  %s"),
                frame_ms_avg > 0.0f ? 1000.0f / frame_ms_avg : 0.0f, frame_ms_avg,
                s.upscaler == BbSettings::UpscalerFsr3     ? "FSR 3.1"
                : s.upscaler == BbSettings::UpscalerFsr4   ? "FSR 4"
                : s.upscaler == BbSettings::UpscalerFsr411 ? "FSR 4.1.1"
                : s.upscaler == BbSettings::UpscalerTaa    ? "TAA"
                                                           : "");
    corner_fps_height = ImGui::GetWindowHeight();
    ImGui::End();
}

/// While the sound is muted: a small reminder in the top left corner (Ctrl+M brings it back).
void MutedBadge() {
    const ImGuiViewport* viewport = ImGui::GetMainViewport();
    const float pad = 12.0f * base_scale;
    ImGui::SetNextWindowPos(ImVec2(viewport->WorkPos.x + pad, viewport->WorkPos.y + pad), ImGuiCond_Always);
    ImGui::SetNextWindowBgAlpha(0.5f);
    ImGui::Begin("##muted", nullptr,
                 ImGuiWindowFlags_NoDecoration | ImGuiWindowFlags_AlwaysAutoResize | ImGuiWindowFlags_NoInputs |
                     ImGuiWindowFlags_NoNav | ImGuiWindowFlags_NoFocusOnAppearing);
    ImGui::TextUnformatted(BbSettings::MenuText("Sound muted (Ctrl+M)", "Звук выключен (Ctrl+M)"));
    ImGui::End();
}

/// show_ping: the players in the online room and their round trip, in the top right corner under
/// the FPS counter; nothing outside a room.
void PingCounter() {
    const ImGuiViewport* viewport = ImGui::GetMainViewport();
    const float pad = 12.0f * base_scale;
    const float below = BbSettings::Get().show_fps ? corner_fps_height + 6.0f * base_scale : 0.0f;
    ImGui::SetNextWindowPos(
        ImVec2(viewport->WorkPos.x + viewport->WorkSize.x - pad, viewport->WorkPos.y + pad + below),
        ImGuiCond_Always, ImVec2(1.0f, 0.0f));
    ImGui::SetNextWindowBgAlpha(0.5f);
    ImGui::Begin("##ping", nullptr,
                 ImGuiWindowFlags_NoDecoration | ImGuiWindowFlags_AlwaysAutoResize |
                     ImGuiWindowFlags_NoInputs | ImGuiWindowFlags_NoNav |
                     ImGuiWindowFlags_NoFocusOnAppearing);
    PingLines();
    corner_ping_height = ImGui::GetWindowHeight() + 6.0f * base_scale;
    ImGui::End();
}

/// SPECTATOR (n): friends watching this player's race live, in the top right corner under the FPS
/// counter and the ping; nothing when nobody watches.
void SpectatorBadge(int viewers) {
    const ImGuiViewport* viewport = ImGui::GetMainViewport();
    const float pad = 12.0f * base_scale;
    const float below = (BbSettings::Get().show_fps ? corner_fps_height + 6.0f * base_scale : 0.0f) +
                        corner_ping_height;
    ImGui::SetNextWindowPos(
        ImVec2(viewport->WorkPos.x + viewport->WorkSize.x - pad, viewport->WorkPos.y + pad + below),
        ImGuiCond_Always, ImVec2(1.0f, 0.0f));
    ImGui::SetNextWindowBgAlpha(0.5f);
    ImGui::Begin("##spectators", nullptr,
                 ImGuiWindowFlags_NoDecoration | ImGuiWindowFlags_AlwaysAutoResize |
                     ImGuiWindowFlags_NoInputs | ImGuiWindowFlags_NoNav |
                     ImGuiWindowFlags_NoFocusOnAppearing);
    // a red "live" dot before the text
    const float dot = ImGui::GetTextLineHeight() * 0.3f;
    const ImVec2 at = ImGui::GetCursorScreenPos();
    ImGui::GetWindowDrawList()->AddCircleFilled(
        ImVec2(at.x + dot, at.y + ImGui::GetTextLineHeight() * 0.5f), dot, IM_COL32(230, 40, 40, 255));
    ImGui::Dummy(ImVec2(dot * 2.0f, ImGui::GetTextLineHeight()));
    ImGui::SameLine();
    ImGui::Text("SPECTATOR (%d)", viewers);
    ImGui::End();
}

/// Replay results (spectator build): when the recording player finished, as a race's own results screen does,
/// each racer's place, name and finish time on the right; the others fill in as they finish. The watched racer's
/// row is highlighted. Nothing is taken from the pad: the replay's controls go on underneath.
bool ReplayResultsShowing() {
    RrView v;
    return runtime_replay_view(&v) && v.results;
}

void ReplayResults(const RrView& v) {
    const float s = base_scale;
    const ImGuiViewport* viewport = ImGui::GetMainViewport();
    // the finished first, by their finish place; then the ones still racing, by their place now
    int order[8], n = 0;
    for (int i = 0; i < 8; ++i)
        if (v.racer[i].kind) order[n++] = i;
    std::sort(order, order + n, [&](int a, int b) {
        const auto& ra = v.racer[a];
        const auto& rb = v.racer[b];
        if ((ra.finished > 0) != (rb.finished > 0)) return ra.finished > 0;
        return (ra.finished > 0 ? ra.finished : ra.rank) < (rb.finished > 0 ? rb.finished : rb.rank);
    });
    ImGui::SetNextWindowPos(ImVec2(viewport->WorkPos.x + viewport->WorkSize.x - 48.0f * s,
                                   viewport->WorkPos.y + viewport->WorkSize.y * 0.5f),
                            ImGuiCond_Always, ImVec2(1.0f, 0.5f));
    ImGui::SetNextWindowSize(ImVec2(520.0f * s, 0.0f));
    ImGui::PushStyleVar(ImGuiStyleVar_WindowRounding, 10.0f * s);
    ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(22.0f * s, 18.0f * s));
    ImGui::PushStyleColor(ImGuiCol_WindowBg, ImVec4(0.05f, 0.25f, 0.55f, 0.90f));
    ImGui::Begin("##replay_results", nullptr,
                 ImGuiWindowFlags_NoDecoration | ImGuiWindowFlags_NoInputs | ImGuiWindowFlags_NoNav |
                     ImGuiWindowFlags_NoFocusOnAppearing | ImGuiWindowFlags_AlwaysAutoResize);
    ImGui::SetWindowFontScale(1.6f);
    ImGui::TextUnformatted(BbSettings::MenuText("RESULTS", "РЕЗУЛЬТАТЫ"));
    ImGui::SetWindowFontScale(1.25f);
    ImGui::Spacing();
    const float time_x = 520.0f * s - 22.0f * s - ImGui::CalcTextSize(runtime_time_thousandths ? "00:00:000" : "00:00:00").x;
    for (int k = 0; k < n; ++k) {
        const auto& r = v.racer[order[k]];
        const bool watched = order[k] == v.watch;
        const ImVec4 colour = watched ? ImVec4(1.0f, 0.82f, 0.25f, 1.0f) : ImVec4(1.0f, 1.0f, 1.0f, 1.0f);
        const int place = r.finished > 0 ? r.finished : (r.rank > 0 ? r.rank : k + 1);
        ImGui::TextColored(colour, "%d", place);
        ImGui::SameLine(46.0f * s);
        ImGui::TextColored(colour, "%s", r.name[0] ? r.name : "-");
        ImGui::SameLine(time_x);
        if (r.finished > 0 && r.time > 0.0f) {
            char time[24];
            race_time_text(time, sizeof time, r.time);
            ImGui::TextColored(colour, "%s", time);
        } else {
            ImGui::TextColored(ImVec4(0.75f, 0.82f, 0.95f, 1.0f), "%s", race_time_none());
        }
    }
    ImGui::SetWindowFontScale(1.0f);
    ImGui::Spacing();
    char followed[32] = "", footer[160];
    if (runtime_spectate_following(followed, sizeof followed)) {
        std::snprintf(footer, sizeof footer,
                      BbSettings::MenuText("Spectating %s: their next race loads by itself.",
                                           "Смотрите %s: следующая гонка загрузится сама."),
                      followed);
    } else {
        std::snprintf(footer, sizeof footer, "%s",
                      BbSettings::MenuText("Pause > Quit: back to the menu.", "Пауза > Выход: назад в меню."));
    }
    ImGui::TextColored(ImVec4(0.80f, 0.88f, 1.0f, 1.0f), "%s", footer);
    ImGui::End();
    ImGui::PopStyleColor();
    ImGui::PopStyleVar(2);
}

// RyuNET server announcements ("maintenance in 5 minutes"): the launcher writes
// ryunet_announce.txt next to bbport.ini (id, level, expires, text) and each new one is drawn
// over the picture for a few seconds. No input is taken: the game goes on underneath.
struct Announcement {
    std::string text;
    int level = 0; // 0 info, 1 warn, 2 urgent
    std::chrono::steady_clock::time_point until{};
};
std::mutex announce_mutex;
Announcement announce;
std::string announce_last_id;
std::chrono::steady_clock::time_point announce_checked{};
std::filesystem::file_time_type announce_stamp{};
constexpr float kAnnounceSeconds = 12.0f;

std::filesystem::path AnnouncePath() {
    const char* config = std::getenv("BB_CONFIG");
    const std::filesystem::path dir =
        config && *config ? std::filesystem::path(config).parent_path() : std::filesystem::path();
    return dir / "ryunet_announce.txt";
}

/// At most once a second: a new announcement in the file starts showing.
void PollAnnouncement() {
    const auto now = std::chrono::steady_clock::now();
    std::scoped_lock lock{announce_mutex};
    if (now - announce_checked < std::chrono::seconds(1)) {
        return;
    }
    announce_checked = now;
    std::error_code ec;
    const auto path = AnnouncePath();
    const auto stamp = std::filesystem::last_write_time(path, ec);
    if (ec || stamp == announce_stamp) {
        return;
    }
    announce_stamp = stamp;
    std::ifstream in(path, std::ios::binary);
    std::string line, id, text, level;
    long long expires = 0;
    while (std::getline(in, line)) {
        if (!line.empty() && line.back() == '\r') {
            line.pop_back();
        }
        if (line.rfind("id=", 0) == 0) {
            id = line.substr(3);
        } else if (line.rfind("level=", 0) == 0) {
            level = line.substr(6);
        } else if (line.rfind("expires=", 0) == 0) {
            expires = std::atoll(line.c_str() + 8);
        } else if (line.rfind("text=", 0) == 0) {
            text = line.substr(5);
        }
    }
    if (id.empty() || text.empty() || id == announce_last_id || expires <= static_cast<long long>(std::time(nullptr))) {
        return;
    }
    announce_last_id = id;
    announce.text = text;
    announce.level = level == "urgent" ? 2 : level == "warn" ? 1 : 0;
    announce.until = now + std::chrono::milliseconds(static_cast<int>(kAnnounceSeconds * 1000));
    std::printf("Overlay: server announcement (%s): %s\n", level.c_str(), text.c_str());
}

bool AnnouncementActive() {
    PollAnnouncement();
    std::scoped_lock lock{announce_mutex};
    return std::chrono::steady_clock::now() < announce.until;
}

// The CTR title font (<BB_ART_DIR>/ctr-title.ttf, CCZoinks) for the members list by team; null without the file.
ImFont* banner_title_font = nullptr;

// The background Ranked search (src/runtime_ranked_queue.c): a slim bar at the bottom centre, always while it waits
// (menus, races, the port's menu open: the user, 27/11, "que aparezca siempre... abajo centro"), "Waiting for players
// 4/6", pulsing dots, and a green one when the match is ready. Above the game's button legend.
void RankedQueueBanner() {
    // The texts in the GAME's language (lang/*.json via runtime_text), not the port menu's (the user, 27/11: the game
    // in English, the banner in Spanish).
    char title[96], detail[128];
    const int state = runtime_ranked_queue_banner_text(title, sizeof title, detail, sizeof detail);
    if (!state) return;
    const float s = base_scale;
    const ImGuiViewport* viewport = ImGui::GetMainViewport();
    ImDrawList* dl = ImGui::GetForegroundDrawList();
    ImFont* title_font = banner_title_font ? banner_title_font : ImGui::GetFont();
    ImFont* text_font = ImGui::GetFont();
    const bool ready = state == 2;
    if (!ready) {
        const int dots = int(ImGui::GetTime() * 2.0) % 4;
        const size_t used = std::strlen(detail);
        std::snprintf(detail + used, sizeof detail - used, "%.*s", dots, "...");
    }
    const float title_size = 24.0f * s, text_size = 18.0f * s, pad = 12.0f * s;
    const ImVec2 t = title_font->CalcTextSizeA(title_size, FLT_MAX, 0.0f, title);
    const ImVec2 d = text_font->CalcTextSizeA(text_size, FLT_MAX, 0.0f, detail);
    const float width = std::max(t.x, d.x) + pad * 3.0f, height = t.y + d.y + pad * 1.3f;
    const float cx = viewport->WorkPos.x + viewport->WorkSize.x * 0.5f;
    // In a race, near the bottom edge, out of the way (the user, 27/11: "bajaría un poco más para no molestar"); in
    // the menus above the main menu's news ticker (84-90% of the height) and the button legend under it.
    const float bottom = runtime_replay_race_active() ? 0.975f : 0.82f;
    const float top = viewport->WorkPos.y + viewport->WorkSize.y * bottom - height;
    const ImVec2 a(cx - width * 0.5f, top), b(cx + width * 0.5f, top + height);
    const float pulse = ready ? 0.75f + 0.25f * std::sin(float(ImGui::GetTime()) * 6.0f) : 1.0f;
    const ImU32 panel = ready ? IM_COL32(20, 140, 60, int(235 * pulse)) : IM_COL32(18, 70, 150, 215);
    dl->AddRectFilled(ImVec2(a.x + 3 * s, a.y + 4 * s), ImVec2(b.x + 3 * s, b.y + 4 * s), IM_COL32(0, 0, 0, 90), 10.0f * s);
    dl->AddRectFilled(a, b, panel, 10.0f * s);
    dl->AddRect(a, b, ready ? IM_COL32(150, 255, 170, 230) : IM_COL32(110, 180, 255, 200), 10.0f * s, 0, 2.0f * s);
    dl->AddText(title_font, title_size, ImVec2(cx - t.x * 0.5f + 1.5f * s, a.y + pad * 0.5f + 1.5f * s), IM_COL32(0, 0, 0, 200), title);
    dl->AddText(title_font, title_size, ImVec2(cx - t.x * 0.5f, a.y + pad * 0.5f), IM_COL32(255, 160, 30, 255), title);
    dl->AddText(text_font, text_size, ImVec2(cx - d.x * 0.5f, a.y + pad * 0.5f + t.y + 2.0f * s), IM_COL32(255, 255, 255, 240), detail);
}

/// Elimination mode: "<name> ELIMINADO" / "<name> GANÓ" in the middle near the top, as the game's own result banners
/// look: a blue panel, an orange title with a dark edge, a white line under it, an icon on the left.
void EliminationBanner() {
    char title[96], detail[128];
    float age = 0.0f;
    int won = 0;
    if (!runtime_elimination_banner(title, sizeof title, detail, sizeof detail, &age, &won)) return;
    const float total = won ? 8.0f : 4.5f;
    const float in = std::min(age / 0.25f, 1.0f), out = std::clamp((total - age) / 0.5f, 0.0f, 1.0f);
    const float alpha = std::min(in, out);
    const float s = base_scale;
    const ImGuiViewport* viewport = ImGui::GetMainViewport();
    ImDrawList* dl = ImGui::GetForegroundDrawList();
    ImFont* title_font = banner_title_font ? banner_title_font : ImGui::GetFont();
    ImFont* text_font = ImGui::GetFont();
    const float title_size = 46.0f * s, text_size = 24.0f * s, icon = 64.0f * s, pad = 22.0f * s;
    const ImVec2 t = title_font->CalcTextSizeA(title_size, FLT_MAX, 0.0f, title);
    const ImVec2 d = text_font->CalcTextSizeA(text_size, FLT_MAX, 0.0f, detail);
    const float body = std::max(t.x, d.x);
    const float width = pad + icon + pad + body + pad * 1.5f, height = std::max(icon, t.y + d.y + 6.0f * s) + pad * 1.4f;
    const float cx = viewport->WorkPos.x + viewport->WorkSize.x * 0.5f;
    const float top = viewport->WorkPos.y + viewport->WorkSize.y * 0.07f - (1.0f - in) * 30.0f * s;
    const ImVec2 a(cx - width * 0.5f, top), b(cx + width * 0.5f, top + height);
    const auto col = [&](int r, int g, int bl, float o) { return IM_COL32(r, g, bl, int(255 * o * alpha)); };
    // panel: a slanted blue box with a darker band below and a light top edge
    const float slant = 18.0f * s;
    const ImVec2 shadow[4] = {{a.x + slant + 6 * s, a.y + 8 * s}, {b.x + 6 * s, a.y + 8 * s}, {b.x - slant + 6 * s, b.y + 8 * s},
                              {a.x + 6 * s, b.y + 8 * s}};
    dl->AddConvexPolyFilled(shadow, 4, col(4, 22, 60, 0.45f));
    const ImVec2 panel[4] = {{a.x + slant, a.y}, {b.x, a.y}, {b.x - slant, b.y}, {a.x, b.y}};
    dl->AddConvexPolyFilled(panel, 4, col(22, 104, 196, 0.97f));
    const ImVec2 lower[4] = {{a.x + slant * 0.35f, a.y + height * 0.65f}, {b.x - slant * 0.65f, a.y + height * 0.65f},
                             {b.x - slant, b.y}, {a.x, b.y}};
    dl->AddConvexPolyFilled(lower, 4, col(14, 78, 160, 0.97f));
    dl->AddLine(ImVec2(a.x + slant, a.y + 1.5f * s), ImVec2(b.x, a.y + 1.5f * s), col(120, 200, 255, 0.9f), 3.0f * s);
    dl->AddPolyline(panel, 4, col(90, 170, 245, 0.8f), ImDrawFlags_Closed, 2.0f * s);
    // icon: a white racer out (a cross) or the winner's star
    const ImVec2 c(a.x + pad + icon * 0.5f + slant * 0.4f, (a.y + b.y) * 0.5f);
    dl->AddCircleFilled(c, icon * 0.5f, col(10, 60, 130, 0.9f));
    if (won) {
        ImVec2 star[10];
        for (int i = 0; i < 10; ++i) {
            const float r = (i % 2 ? 0.20f : 0.42f) * icon, ang = -1.5708f + i * 0.6283f;
            star[i] = ImVec2(c.x + std::cos(ang) * r, c.y + std::sin(ang) * r);
        }
        for (int i = 0; i < 10; i += 2)   // five triangles from the centre: a filled star
            dl->AddTriangleFilled(c, star[i], star[(i + 1) % 10], col(255, 205, 60, 1.0f)),
            dl->AddTriangleFilled(c, star[(i + 9) % 10], star[i], col(255, 205, 60, 1.0f));
    } else {
        const float r = icon * 0.24f, w = 7.0f * s;
        dl->AddLine(ImVec2(c.x - r, c.y - r), ImVec2(c.x + r, c.y + r), col(255, 255, 255, 1.0f), w);
        dl->AddLine(ImVec2(c.x + r, c.y - r), ImVec2(c.x - r, c.y + r), col(255, 255, 255, 1.0f), w);
    }
    // the texts: the title in orange with a dark edge, the line under it in white
    const float tx = a.x + pad + icon + pad + slant * 0.4f + (body - t.x) * 0.5f;
    const float ty = a.y + (height - (t.y + d.y + 6.0f * s)) * 0.5f;
    for (int ox = -2; ox <= 2; ox += 2)
        for (int oy = -2; oy <= 3; oy += 2)
            dl->AddText(title_font, title_size, ImVec2(tx + ox * s, ty + oy * s), col(40, 14, 0, 0.9f), title);
    dl->AddText(title_font, title_size, ImVec2(tx, ty), col(255, 150, 28, 1.0f), title);
    const float dx = a.x + pad + icon + pad + slant * 0.4f + (body - d.x) * 0.5f;
    dl->AddText(text_font, text_size, ImVec2(dx + 1.5f * s, ty + t.y + 6.0f * s + 1.5f * s), col(4, 22, 60, 0.8f), detail);
    dl->AddText(text_font, text_size, ImVec2(dx, ty + t.y + 6.0f * s), col(255, 255, 255, 1.0f), detail);
}

/// Elimination mode's spectator: who you are watching (name, place, lap) and the buttons, at the bottom of the screen,
/// in the notices' style: the d-pad left / right changes racer, L3 the wide view.
void SpectatorLegend() {
    char name[48];
    int place = 0, lap = 0, wide_on = 0;
    if (runtime_free_camera_on()) return;   // L3 is the free camera's then, and the picture stays clean
    if (!runtime_elimination_spectator(name, sizeof name, &place, &lap, &wide_on)) return;
    const char* lang = std::getenv("BB_LANGUAGE");
    const int id = lang ? std::atoi(lang) : 1;
    // 0 English, 1 Spanish (3, 20), 2 French (2, 22), 3 German (4), 4 Italian (5), 5 Portuguese (7, 17)
    const int ln = id == 3 || id == 20 ? 1 : id == 2 || id == 22 ? 2 : id == 4 ? 3 : id == 5 ? 4 : id == 7 || id == 17 ? 5 : 0;
    static const char* const tops[] = {"WATCHING %s   |   PLACE %d   |   LAP %d", "VIENDO A %s   |   LUGAR %d   |   VUELTA %d",
                                       "VOUS REGARDEZ %s   |   PLACE %d   |   TOUR %d", "DU SIEHST %s   |   PLATZ %d   |   RUNDE %d",
                                       "GUARDI %s   |   POSIZIONE %d   |   GIRO %d", "ASSISTINDO %s   |   LUGAR %d   |   VOLTA %d"};
    static const char* const changes[] = {"Change racer", "Cambiar corredor", "Changer de pilote", "Fahrer wechseln",
                                          "Cambia pilota", "Trocar piloto"};
    static const char* const wides[] = {"Wide view", "Vista panor\xc3\xa1mica", "Vue panoramique", "Panoramaansicht",
                                        "Vista panoramica", "Vista panor\xc3\xa2mica"};
    static const char* const normals[] = {"Normal view", "Vista normal", "Vue normale", "Normale Ansicht", "Vista normale",
                                          "Vista normal"};
    static const char* const frees[] = {"Free camera", "C\xc3\xa1mara libre", "Cam\xc3\xa9ra libre", "Freie Kamera", "Telecamera libera",
                                        "C\xc3\xa2mera livre"};
    char top[160], change[48], view[64];
    std::snprintf(top, sizeof top, tops[ln], name, place, lap);
    std::snprintf(change, sizeof change, "%s", changes[ln]);
    std::snprintf(view, sizeof view, "%s", wide_on ? normals[ln] : wides[ln]);
    const float s = base_scale;
    const ImGuiViewport* viewport = ImGui::GetMainViewport();
    ImDrawList* dl = ImGui::GetForegroundDrawList();
    ImFont* title_font = banner_title_font ? banner_title_font : ImGui::GetFont();
    ImFont* text_font = ImGui::GetFont();
    const float text_size = 22.0f * s, pad = 16.0f * s, key = 34.0f * s, gap = 28.0f * s;
    // a long name: the top line gets smaller so the box stays within 62% of the screen's width
    float title_size = 30.0f * s;
    ImVec2 t = title_font->CalcTextSizeA(title_size, FLT_MAX, 0.0f, top);
    const float room = viewport->WorkSize.x * 0.62f - pad * 3.0f;
    if (t.x > room && t.x > 0.0f) {
        title_size = std::max(title_size * room / t.x, 16.0f * s);
        t = title_font->CalcTextSizeA(title_size, FLT_MAX, 0.0f, top);
    }
    const ImVec2 c1 = text_font->CalcTextSizeA(text_size, FLT_MAX, 0.0f, change);
    const ImVec2 c2 = text_font->CalcTextSizeA(text_size, FLT_MAX, 0.0f, view);
    const ImVec2 c3 = text_font->CalcTextSizeA(text_size, FLT_MAX, 0.0f, frees[ln]);
    const float keys_w = key * 2 + 6.0f * s + 10.0f * s + c1.x + gap + key * 1.3f + 10.0f * s + c2.x +
                         gap + key * 1.3f + 10.0f * s + c3.x;
    const float width = std::max(t.x, keys_w) + pad * 3.0f, height = t.y + key + pad * 2.4f;
    const float cx = viewport->WorkPos.x + viewport->WorkSize.x * 0.5f;
    const float bottom = viewport->WorkPos.y + viewport->WorkSize.y * 0.965f;
    const ImVec2 a(cx - width * 0.5f, bottom - height), b(cx + width * 0.5f, bottom);
    const auto col = [&](int r, int g, int bl, float o) { return IM_COL32(r, g, bl, int(255 * o)); };
    const float slant = 14.0f * s;
    const ImVec2 panel[4] = {{a.x + slant, a.y}, {b.x, a.y}, {b.x - slant, b.y}, {a.x, b.y}};
    dl->AddConvexPolyFilled(panel, 4, col(22, 104, 196, 0.88f));
    dl->AddPolyline(panel, 4, col(90, 170, 245, 0.8f), ImDrawFlags_Closed, 2.0f * s);
    // the line on top: who, place, lap (orange title font with a dark edge)
    const float tx = cx - t.x * 0.5f, ty = a.y + pad * 0.7f;
    for (int ox = -2; ox <= 2; ox += 2)
        for (int oy = -2; oy <= 2; oy += 2) dl->AddText(title_font, title_size, ImVec2(tx + ox * s * 0.6f, ty + oy * s * 0.6f), col(40, 14, 0, 0.9f), top);
    dl->AddText(title_font, title_size, ImVec2(tx, ty), col(255, 150, 28, 1.0f), top);
    // the buttons: two d-pad arrows, then the L3 stick
    float x = cx - keys_w * 0.5f;
    const float ky = ty + t.y + pad * 0.5f, mid = ky + key * 0.5f;
    for (int dir = -1; dir <= 1; dir += 2) {
        const ImVec2 k0(x, ky), k1(x + key, ky + key);
        dl->AddRectFilled(k0, k1, col(10, 60, 130, 0.95f), 6.0f * s);
        dl->AddRect(k0, k1, col(255, 255, 255, 0.9f), 6.0f * s, 0, 2.0f * s);
        const float h = key * 0.22f, ccx = x + key * 0.5f;
        dl->AddTriangleFilled(ImVec2(ccx + dir * h, mid), ImVec2(ccx - dir * h, mid - h), ImVec2(ccx - dir * h, mid + h), col(255, 255, 255, 1.0f));
        x += key + 6.0f * s;
    }
    x += 4.0f * s;
    dl->AddText(text_font, text_size, ImVec2(x, mid - c1.y * 0.5f), col(255, 255, 255, 1.0f), change);
    x += c1.x + gap;
    const float r = key * 0.62f;
    const auto stick = [&](const char* name, const char* text, float width) {
        dl->AddCircleFilled(ImVec2(x + r, mid), r, col(10, 60, 130, 0.95f));
        dl->AddCircle(ImVec2(x + r, mid), r, col(255, 255, 255, 0.9f), 0, 2.0f * s);
        const ImVec2 n = text_font->CalcTextSizeA(text_size * 0.9f, FLT_MAX, 0.0f, name);
        dl->AddText(text_font, text_size * 0.9f, ImVec2(x + r - n.x * 0.5f, mid - n.y * 0.5f), col(255, 255, 255, 1.0f), name);
        x += r * 2 + 10.0f * s;
        dl->AddText(text_font, text_size, ImVec2(x, mid - c2.y * 0.5f), col(255, 255, 255, 1.0f), text);
        x += width + gap;
    };
    stick("L3", view, c2.x);
    stick("R3", frees[ln], c3.x);
}

/// Tacho: the free camera (src/runtime_free_camera.c): how to turn it on, then its buttons, for a few seconds at the top.
void FreeCameraLegend() {
    float take_seconds = 0.0f;
    if (runtime_free_camera_recording(&take_seconds)) {   // a flyby take: a red REC with its seconds, top left
        char rec[48];
        std::snprintf(rec, sizeof rec, "\xe2\x97\x8f REC %.1f s", take_seconds);
        const ImGuiViewport* vp = ImGui::GetMainViewport();
        const float sz = 30.0f * base_scale;
        ImFont* f = ImGui::GetFont();
        const ImVec2 at(vp->WorkPos.x + vp->WorkSize.x * 0.02f, vp->WorkPos.y + vp->WorkSize.y * 0.03f);
        const ImVec2 r = f->CalcTextSizeA(sz, FLT_MAX, 0.0f, rec);
        ImDrawList* d = ImGui::GetForegroundDrawList();
        d->AddRectFilled(ImVec2(at.x - 8.0f * base_scale, at.y - 4.0f * base_scale),
                         ImVec2(at.x + r.x + 8.0f * base_scale, at.y + r.y + 4.0f * base_scale), IM_COL32(0, 0, 0, 160), 6.0f * base_scale);
        d->AddText(f, sz, at, IM_COL32(255, 60, 50, 255), rec);
    }
    int follow = 0;
    if (!runtime_free_camera_legend(&follow) || runtime_elimination_banner(nullptr, 0, nullptr, 0, nullptr, nullptr)) return;   // its notice is there
    const char* lang = std::getenv("BB_LANGUAGE");
    const int id = lang ? std::atoi(lang) : 1;
    const int ln = id == 3 || id == 20 ? 1 : id == 2 || id == 22 ? 2 : id == 4 ? 3 : id == 5 ? 4 : id == 7 || id == 17 ? 5 : 0;
    static const char* const titles[] = {"FREE CAMERA", "C\xc3\x81MARA LIBRE", "CAM\xc3\x89RA LIBRE", "FREIE KAMERA", "TELECAMERA LIBERA",
                                         "C\xc3\x82MERA LIVRE"};
    static const char* const keys[] = {
        "Left stick: move    Right stick: look    R2 / L2: up / down\nX: fast    Circle: slow    L3: %s    R3: exit\nTouchpad / Back / Tab: record a flyby take",
        "Stick izquierdo: mover    Stick derecho: mirar    R2 / L2: subir / bajar\nX: r\xc3\xa1pido    C\xc3\xadrculo: lento    L3: %s    R3: salir\nTouchpad / Back / Tab: grabar toma de flyby",
        "Stick gauche : bouger    Stick droit : regarder    R2 / L2 : monter / descendre\nX : vite    Rond : lent    L3 : %s    R3 : quitter\nPav\xc3\xa9 tactile / Back / Tab : enregistrer une prise de flyby",
        "Linker Stick: bewegen    Rechter Stick: umsehen    R2 / L2: hoch / runter\nX: schnell    Kreis: langsam    L3: %s    R3: beenden\nTouchpad / Back / Tab: Flyby-Aufnahme",
        "Levetta sinistra: muovi    Levetta destra: guarda    R2 / L2: su / gi\xc3\xb9\nX: veloce    Cerchio: lento    L3: %s    R3: esci\nTouchpad / Back / Tab: registra una ripresa flyby",
        "Anal\xc3\xb3gico esquerdo: mover    Direito: olhar    R2 / L2: subir / descer\nX: r\xc3\xa1pido    C\xc3\xadrculo: lento    L3: %s    R3: sair\nTouchpad / Back / Tab: gravar tomada de flyby"};
    static const char* const go[] = {"go along with the racer", "seguir al corredor", "suivre le pilote", "Fahrer folgen", "segui il pilota", "seguir o piloto"};
    static const char* const stay[] = {"stay in place", "quedarse fija", "rester sur place", "stehen bleiben", "resta ferma", "ficar parada"};
    char text[320];
    std::snprintf(text, sizeof text, keys[ln], follow ? stay[ln] : go[ln]);
    const ImGuiViewport* viewport = ImGui::GetMainViewport();
    ImDrawList* dl = ImGui::GetForegroundDrawList();
    ImFont* title_font = banner_title_font ? banner_title_font : ImGui::GetFont();
    ImFont* font = ImGui::GetFont();
    const float s = base_scale, pad = 12.0f * s, title_size = 26.0f * s;
    float size = 19.0f * s;
    ImVec2 t = font->CalcTextSizeA(size, FLT_MAX, 0.0f, text);
    const float room = viewport->WorkSize.x * 0.94f;
    if (t.x > room) size *= room / t.x, t = font->CalcTextSizeA(size, FLT_MAX, 0.0f, text);
    const ImVec2 h = title_font->CalcTextSizeA(title_size, FLT_MAX, 0.0f, titles[ln]);
    const float cx = viewport->WorkPos.x + viewport->WorkSize.x * 0.5f, y = viewport->WorkPos.y + viewport->WorkSize.y * 0.03f;
    const float w = std::max(t.x, h.x) * 0.5f + pad;
    dl->AddRectFilled(ImVec2(cx - w, y), ImVec2(cx + w, y + t.y + h.y + pad * 1.4f), IM_COL32(10, 30, 66, 205), 8.0f * s);
    dl->AddText(title_font, title_size, ImVec2(cx - h.x * 0.5f, y + pad * 0.5f), IM_COL32(255, 150, 28, 255), titles[ln]);
    float line_y = y + h.y + pad * 0.7f;
    for (const char* line = text; line;) {   // each line centred
        const char* end = std::strchr(line, '\n');
        const ImVec2 l = font->CalcTextSizeA(size, FLT_MAX, 0.0f, line, end);
        dl->AddText(font, size, ImVec2(cx - l.x * 0.5f, line_y), IM_COL32_WHITE, line, end);
        line_y += l.y;
        line = end ? end + 1 : nullptr;
    }
}

/// The Ranked screen's rules notice (contributor's design, 26/11): a purple panel as the Competitive Hub's, next to
/// the room's members, above the character, with up to 6 rules in cards (not allowed, penalty, allowed). The texts
/// come from RyuNET in the game's language (admin panel > Avisos > Reglas de Ranked); until the server answers, or
/// without it, the Polswid notice built in here, in the game's language.
void RankedRulesNotice() {
    if (!runtime_online_mode_select_screen()) return;
    static char server_title[128], server_subtitle[128], server_texts[6][1280];
    static int server_kinds[6];
    const int server = runtime_ranked_rules(server_title, sizeof server_title, server_subtitle, sizeof server_subtitle,
                                            server_kinds, server_texts, 6);
    if (server == 0) return;   // switched off in the panel
    const char* lang = std::getenv("BB_LANGUAGE");
    const int id = lang ? std::atoi(lang) : 1;
    // 0 English, 1 Spanish (3, 20), 2 French (2, 22), 3 German (4), 4 Italian (5), 5 Portuguese (7, 17)
    const int ln = id == 3 || id == 20 ? 1 : id == 2 || id == 22 ? 2 : id == 4 ? 3 : id == 5 ? 4 : id == 7 || id == 17 ? 5 : 0;
    static const char* const titles[6] = {"NOTICE", "AVISO", "ATTENTION", "HINWEIS", "AVVISO", "AVISO"};
    static const char* const subtitles[6] = {"RANKED RACES", "PARTIDAS CLASIFICATORIAS", "PARTIES CLASSÉES", "RANGLISTE",
                                             "PARTITE CLASSIFICATE", "PARTIDAS RANQUEADAS"};
    static const char* const texts[6][3] = {
        {"The \"Polswid\" technique is not allowed on the track's walls (Electron Avenue, Roo's Tubes, etc.), nor Polswid "
         "with items downhill (Megamix Mania, Prehistoric Playground, etc.).",
         "Anyone who uses it will be reported and suspended from ranked races. Repeat offenses can lead to a permanent ban.",
         "Exception: only the Super Engine Polswid and Polswid on grass are allowed."},
        {"Está prohibido realizar la técnica \"Polswid\" en los muros de la pista (Avenida Electrón, Tubos de Roo, etc.), "
         "así como el Polswid con ítems cuesta abajo (Megamix Manía, Parque Prehistórico, etc.).",
         "Quien la utilice será reportado y suspendido de las partidas clasificatorias. En caso de reincidencia, la sanción "
         "puede escalar hasta el baneo permanente.",
         "Excepción: únicamente se permite el Polswid de super motor y en las zonas de césped."},
        {"La technique \"Polswid\" est interdite sur les murs de la piste (Électrons, Tubes Roo, etc.), ainsi que le Polswid "
         "avec des objets en descente (Megamix Mania, Parc préhistorique, etc.).",
         "Quiconque l'utilise sera signalé et suspendu des parties classées. En cas de récidive, la sanction peut aller "
         "jusqu'au bannissement définitif.",
         "Exception : seuls le Polswid du Super Moteur et celui sur les zones d'herbe sont autorisés."},
        {"Die \"Polswid\"-Technik an den Streckenwänden ist verboten (Electron Avenue, Roo's Tubes usw.), ebenso Polswid "
         "mit Items bergab (Megamix Mania, Prehistoric Playground usw.).",
         "Wer sie nutzt, wird gemeldet und von Ranglistenspielen gesperrt. Im Wiederholungsfall kann die Strafe bis zur "
         "dauerhaften Sperre reichen.",
         "Ausnahme: Erlaubt sind nur das Polswid mit dem Supermotor und auf Grasflächen."},
        {"È vietato usare la tecnica \"Polswid\" sui muri della pista (Electron Avenue, Roo's Tubes, ecc.), così come il "
         "Polswid con gli oggetti in discesa (Megamix Mania, Prehistoric Playground, ecc.).",
         "Chi la utilizza verrà segnalato e sospeso dalle partite classificate. In caso di recidiva, la sanzione può arrivare "
         "al ban permanente.",
         "Eccezione: è consentito solo il Polswid del Super Motore e nelle zone d'erba."},
        {"É proibido usar a técnica \"Polswid\" nas paredes da pista (Avenida Elétron, Dutos do Roo, etc.), assim como o "
         "Polswid com itens em descidas (Megamix Mania, Parque Pré-Histórico, etc.).",
         "Quem a utilizar será denunciado e suspenso das partidas ranqueadas. Em caso de reincidência, a punição pode chegar "
         "ao banimento permanente.",
         "Exceção: só é permitido o Polswid do Super Motor e nas áreas de grama."}};
    static const int builtin_kinds[3] = {0, 1, 2};
    const bool from_server = server > 0;
    const int count = from_server ? server : 3;
    const char* paras[6];
    const int* kinds = from_server ? server_kinds : builtin_kinds;
    for (int i = 0; i < count; ++i) paras[i] = from_server ? server_texts[i] : texts[ln][i];
    const char* title = from_server && server_title[0] ? server_title : from_server ? "" : titles[ln];
    const char* subtitle = from_server ? server_subtitle : subtitles[ln];
    const float s = base_scale;
    const ImGuiViewport* viewport = ImGui::GetMainViewport();
    ImDrawList* dl = ImGui::GetForegroundDrawList();
    ImFont* title_font = banner_title_font ? banner_title_font : ImGui::GetFont();
    ImFont* text_font = ImGui::GetFont();
    // above the character's head, not over it; a little smaller with more rules
    const float title_size = 42.0f * s, sub_size = 19.0f * s, text_size = (count > 3 ? 14.0f : 15.5f) * s;
    const float pad = 12.0f * s, icon = 28.0f * s, card_pad = 7.0f * s, card_gap = 5.0f * s, head = 48.0f * s;
    const float x0 = viewport->WorkPos.x + viewport->WorkSize.x * 0.232f, y0 = viewport->WorkPos.y + viewport->WorkSize.y * 0.022f;
    const float width = viewport->WorkSize.x * 0.40f;
    const float text_x = pad + card_pad + icon + 12.0f * s, wrap = width - text_x - pad - card_pad;
    float card_h[6], height = head + pad - 2.0f * s;
    for (int i = 0; i < count; ++i) {
        card_h[i] = std::max(text_font->CalcTextSizeA(text_size, FLT_MAX, wrap, paras[i]).y, icon) + card_pad * 2.0f;
        height += card_h[i] + card_gap;
    }
    const ImVec2 a(x0, y0), b(x0 + width, y0 + height);
    const float r = 18.0f * s;
    // a soft violet glow and a shadow
    for (int k = 6; k >= 1; --k)
        dl->AddRect(ImVec2(a.x - k * 1.6f * s, a.y - k * 1.6f * s), ImVec2(b.x + k * 1.6f * s, b.y + k * 1.6f * s),
                    IM_COL32(150, 110, 255, 14 + (6 - k) * 6), r + k * 1.6f * s, 0, 2.0f * s);
    dl->AddRectFilled(ImVec2(a.x + 8 * s, a.y + 12 * s), ImVec2(b.x + 8 * s, b.y + 12 * s), IM_COL32(8, 2, 30, 120), r);
    // the body: a vertical gradient (light violet to deep purple) with rounded corners
    const ImU32 top = IM_COL32(92, 64, 200, 245), bottom = IM_COL32(44, 26, 118, 245);
    dl->AddRectFilled(a, ImVec2(b.x, a.y + r * 2.0f), top, r, ImDrawFlags_RoundCornersTop);
    dl->AddRectFilled(ImVec2(a.x, b.y - r * 2.0f), b, bottom, r, ImDrawFlags_RoundCornersBottom);
    const float t0 = r / height, t1 = 1.0f - r / height;
    auto mix = [&](float t) {
        return IM_COL32(int(92 + (44 - 92) * t), int(64 + (26 - 64) * t), int(200 + (118 - 200) * t), 245);
    };
    dl->AddRectFilledMultiColor(ImVec2(a.x, a.y + r), ImVec2(b.x, b.y - r), mix(t0), mix(t0), mix(t1), mix(t1));
    // diagonal stripes in the header, as the Competitive Hub's pattern
    dl->PushClipRect(ImVec2(a.x + 3 * s, a.y + 3 * s), ImVec2(b.x - 3 * s, a.y + head), true);
    for (float k = -head; k < width; k += 26.0f * s)
        dl->AddQuadFilled(ImVec2(a.x + k, a.y + head), ImVec2(a.x + k + 10 * s, a.y + head),
                          ImVec2(a.x + k + 10 * s + head, a.y), ImVec2(a.x + k + head, a.y), IM_COL32(255, 255, 255, 14));
    dl->PopClipRect();
    dl->AddRect(a, b, IM_COL32(190, 170, 255, 255), r, 0, 3.0f * s);
    dl->AddLine(ImVec2(a.x + 16 * s, a.y + head - 2 * s), ImVec2(b.x - 16 * s, a.y + head - 2 * s), IM_COL32(255, 170, 60, 200), 2.0f * s);
    // the warning badge
    const float br = 19.0f * s;
    const ImVec2 c(a.x + pad + 20.0f * s, a.y + head * 0.5f);
    dl->AddCircleFilled(c, br + 3 * s, IM_COL32(60, 20, 0, 255), 40);
    dl->AddCircleFilled(c, br, IM_COL32(255, 190, 40, 255), 40);
    dl->AddCircleFilled(ImVec2(c.x, c.y - br * 0.35f), br * 0.62f, IM_COL32(255, 225, 120, 120), 32);
    dl->AddRectFilled(ImVec2(c.x - 2.8f * s, c.y - 11.5f * s), ImVec2(c.x + 2.8f * s, c.y + 3 * s), IM_COL32(70, 25, 0, 255), 3 * s);
    dl->AddCircleFilled(ImVec2(c.x, c.y + 9.5f * s), 3.1f * s, IM_COL32(70, 25, 0, 255));
    // the title: orange with a thick dark edge; the subtitle on the right
    const ImVec2 t = title_font->CalcTextSizeA(title_size, FLT_MAX, 0.0f, title);
    const float tx = c.x + br + 14.0f * s, ty = c.y - t.y * 0.5f;
    for (int k = 0; k < 12; ++k) {
        const float ang = k * 0.5235988f;
        dl->AddText(title_font, title_size, ImVec2(tx + std::cos(ang) * 4 * s, ty + std::sin(ang) * 4 * s + 2 * s),
                    IM_COL32(45, 12, 0, 255), title);
    }
    dl->AddText(title_font, title_size, ImVec2(tx, ty - 2 * s), IM_COL32(255, 205, 70, 255), title);
    dl->AddText(title_font, title_size, ImVec2(tx, ty), IM_COL32(255, 160, 30, 255), title);
    const ImVec2 st = title_font->CalcTextSizeA(sub_size, FLT_MAX, 0.0f, subtitle);
    dl->AddText(title_font, sub_size, ImVec2(b.x - pad - st.x, c.y - st.y * 0.5f), IM_COL32(215, 200, 255, 230), subtitle);
    // the rules, each in its card with its icon: not allowed, the penalty, allowed
    float y = a.y + head + card_gap;
    for (int i = 0; i < count; ++i) {
        const float h = card_h[i];
        dl->AddRectFilled(ImVec2(a.x + pad, y), ImVec2(b.x - pad, y + h), IM_COL32(28, 14, 80, 200), 12 * s);
        dl->AddRect(ImVec2(a.x + pad, y), ImVec2(b.x - pad, y + h), IM_COL32(120, 95, 210, 160), 12 * s, 0, 2 * s);
        const float ir = icon * 0.5f;
        const ImVec2 ic(a.x + pad + card_pad + ir, y + h * 0.5f);
        if (kinds[i] == 0) {   // a "no" sign
            dl->AddCircleFilled(ic, ir, IM_COL32(255, 255, 255, 255), 36);
            dl->AddCircleFilled(ic, ir - 2 * s, IM_COL32(225, 30, 40, 255), 36);
            dl->AddCircleFilled(ic, ir - 6 * s, IM_COL32(255, 255, 255, 255), 36);
            dl->AddLine(ImVec2(ic.x - ir * 0.55f, ic.y + ir * 0.55f), ImVec2(ic.x + ir * 0.55f, ic.y - ir * 0.55f),
                        IM_COL32(225, 30, 40, 255), 4.5f * s);
        } else if (kinds[i] == 1) {   // the penalty: an orange "!"
            dl->AddCircleFilled(ic, ir, IM_COL32(255, 140, 20, 255), 36);
            dl->AddCircleFilled(ImVec2(ic.x, ic.y - ir * 0.35f), ir * 0.6f, IM_COL32(255, 190, 90, 110), 28);
            dl->AddRectFilled(ImVec2(ic.x - 2.2f * s, ic.y - 8.5f * s), ImVec2(ic.x + 2.2f * s, ic.y + 2.5f * s), IM_COL32(255, 255, 255, 255), 2 * s);
            dl->AddCircleFilled(ImVec2(ic.x, ic.y + 7.5f * s), 2.6f * s, IM_COL32(255, 255, 255, 255));
        } else {   // allowed: a green check
            dl->AddCircleFilled(ic, ir, IM_COL32(40, 190, 80, 255), 36);
            dl->AddCircleFilled(ImVec2(ic.x, ic.y - ir * 0.35f), ir * 0.6f, IM_COL32(120, 235, 150, 110), 28);
            const ImVec2 check[3] = {ImVec2(ic.x - 6.5f * s, ic.y), ImVec2(ic.x - 1.5f * s, ic.y + 6 * s), ImVec2(ic.x + 7.5f * s, ic.y - 6 * s)};
            dl->AddPolyline(check, 3, IM_COL32(255, 255, 255, 255), 0, 4.0f * s);
        }
        const float th = text_font->CalcTextSizeA(text_size, FLT_MAX, wrap, paras[i]).y;
        const ImVec2 at(a.x + text_x, y + (h - th) * 0.5f);
        dl->AddText(text_font, text_size, ImVec2(at.x + 1.5f * s, at.y + 1.5f * s), IM_COL32(8, 2, 30, 200), paras[i], nullptr, wrap);
        dl->AddText(text_font, text_size, at, IM_COL32(255, 255, 255, 255), paras[i], nullptr, wrap);
        // an allowed rule's lead word ("Exception:") in green, over the white one, when it starts with one
        if (kinds[i] == 2) {
            const char* colon = std::strchr(paras[i], ':');
            size_t lead = colon ? size_t(colon - paras[i]) : 0;
            if (lead && paras[i][lead - 1] == ' ') --lead;   // "Exception :" (French)
            if (colon && lead && lead < 24 && !std::memchr(paras[i], ' ', lead))
                dl->AddText(text_font, text_size, at, IM_COL32(120, 240, 140, 255), paras[i], colon + 1);
        }
        y += h + card_gap;
    }
}

/// Tacho: where the game's 1920x1080 UI canvas is on the screen. The picture is fitted in the window with black bars
/// (BB_PICTURE=WxH, scripts/aspect_ratio.py and widescreen.py; without it 16:9): 21:9 and 32:9 keep the UI at 16:9 in
/// its middle, 16:10 stretches it over the whole picture. s: the size of texts.
struct UiCanvas { ImVec2 origin; float sx, sy, s; };
float PictureAspect() {
    static const float aspect = [] {
        int w = 0, h = 0;
        const char* picture = std::getenv("BB_PICTURE");
        return picture && std::sscanf(picture, "%dx%d", &w, &h) == 2 && w > 0 && h > 0 ? (float)w / (float)h : 16.0f / 9.0f;
    }();
    return aspect;
}
UiCanvas GameCanvas() {
    const ImGuiViewport* viewport = ImGui::GetMainViewport();
    const ImVec2 size = viewport->WorkSize;
    const float aspect = PictureAspect();
    float w = std::min(size.x, size.y * aspect);
    const float h = w / aspect;
    w = std::min(w, h * 16.0f / 9.0f);
    UiCanvas ui;
    ui.origin = ImVec2(viewport->WorkPos.x + (size.x - w) * 0.5f, viewport->WorkPos.y + (size.y - h) * 0.5f);
    ui.sx = w / 1920.0f;
    ui.sy = h / 1080.0f;
    ui.s = std::min(ui.sx, ui.sy);
    return ui;
}

/// Tacho: the invite list (ui/Octane_Online_FriendList) with each friend's Discord picture in a circle at the left
/// of the row. The rows' rectangles come from the game (runtime_friend_rows: the game's 1920x1080 UI canvas, y down;
/// with a negative corner they are taken as from the screen's centre).
void FriendPictures() {
    FriendPictureRow rows[16];
    const int count = runtime_friend_rows(rows, 16);
    if (count <= 0) return;
    const UiCanvas ui = GameCanvas();
    const float s = ui.s;
    const ImVec2 origin = ui.origin;
    ImDrawList* dl = ImGui::GetForegroundDrawList();
    // only inside the list's area: a row going under the button legend (from y 905) or above the list is cut there
    dl->PushClipRect(ImVec2(origin.x, origin.y + 150.0f * ui.sy), ImVec2(origin.x + 1920.0f * ui.sx, origin.y + 905.0f * ui.sy), true);
    for (int i = 0; i < count; ++i) {
        const FriendPictureRow& r = rows[i];
        float x0 = std::min(r.x0, r.x1), x1 = std::max(r.x0, r.x1), y0 = std::min(r.y0, r.y1), y1 = std::max(r.y0, r.y1);
        if (x0 < 0.0f || y0 < 0.0f) { x0 += 960.0f; x1 += 960.0f; y0 += 540.0f; y1 += 540.0f; }
        const float h = (y1 - y0) * s;
        const float size = std::min(h * 0.62f, 60.0f * s);
        if (size < 8.0f) continue;
        // left of the name: the row is 616 wide in its own units (the name starts at -24, the box at -108);
        // the picture's centre at -40 of them (lobby_card.py moves the name 50 to the right)
        const float unit = (x1 - x0) / 616.0f;
        const ImVec2 mid(origin.x + (x0 - 40.0f * unit) * ui.sx, origin.y + (y0 + y1) * 0.5f * ui.sy);
        std::string key(r.name);
        for (char& c : key) c = (char)std::tolower((unsigned char)c);
        auto it = avatar_pictures.find(key);
        if (it == avatar_pictures.end()) runtime_avatar_want(r.name);
        const ImVec2 p(mid.x - size * 0.5f, mid.y - size * 0.5f), q(mid.x + size * 0.5f, mid.y + size * 0.5f);
        dl->AddCircleFilled(mid, size * 0.5f + 2.5f * s, IM_COL32(90, 205, 255, 255));   // cyan ring, as the rows' border
        if (it != avatar_pictures.end() && it->second.texture) {
            dl->AddImageRounded(ImTextureRef(it->second.texture->GetTexRef()), p, q, ImVec2(0, 0), ImVec2(1, 1),
                                IM_COL32_WHITE, size * 0.5f);
        } else {
            unsigned hash = 2166136261u;
            for (char c : key) hash = (hash ^ (unsigned char)c) * 16777619u;
            static const ImU32 colors[] = {IM_COL32(88, 101, 242, 255), IM_COL32(117, 126, 138, 255), IM_COL32(59, 165, 93, 255),
                                           IM_COL32(250, 166, 26, 255), IM_COL32(237, 66, 69, 255), IM_COL32(235, 69, 158, 255)};
            dl->AddCircleFilled(mid, size * 0.5f, colors[hash % 6]);
            char initial[2] = {(char)std::toupper((unsigned char)r.name[0]), 0};
            const ImVec2 t = ImGui::CalcTextSize(initial);
            dl->AddText(ImVec2(mid.x - t.x * 0.5f, mid.y - t.y * 0.5f), IM_COL32_WHITE, initial);
        }
    }
    dl->PopClipRect();
}

/// Tacho: pictures for the online menus' panels (scripts/<path>.png, under the launcher's scripts folder), drawn by the
/// overlay: the Mode Select panel's mode icons (tacho_card/modos) and the player card's rank badge (assets/normal_N).
std::map<std::string, std::unique_ptr<ImTextureData>> panel_pictures;  // by path; null: could not be read

ImTextureData* PanelPicture(const std::string& name) {
    auto it = panel_pictures.find(name);
    if (it != panel_pictures.end()) return it->second.get();
    std::unique_ptr<ImTextureData> texture;
    const char* base = SDL_GetBasePath();   // bin/
    const std::string path = std::string(base ? base : "") + "../scripts/" + name + ".png";
    std::ifstream file(path, std::ios::binary);
    std::vector<unsigned char> png((std::istreambuf_iterator<char>(file)), std::istreambuf_iterator<char>());
    std::vector<unsigned char> rgba;
    constexpr int kSide = 192;
    if (!png.empty() && DecodePngTo(png.data(), png.size(), rgba, kSide, kSide)) {
        texture = std::make_unique<ImTextureData>();
        texture->Create(ImTextureFormat_RGBA32, kSide, kSide);
        std::memcpy(texture->GetPixels(), rgba.data(), rgba.size());
        texture->UsedRect = {0, 0, (unsigned short)kSide, (unsigned short)kSide};
        ImGui::RegisterUserTexture(texture.get());
    }
    ImTextureData* out = texture.get();
    panel_pictures[name] = std::move(texture);
    return out;
}

/// Tacho: the main online menu's player card (bottom left): the tier's badge, the nickname, the tier (Normal ranked)
/// and MMR / leaderboard place, in the game's 1920x1080 UI canvas.
void PlayerCard() {
    OnlinePlayerCard c{};
    if (!runtime_online_player_card(&c)) return;
    const UiCanvas ui = GameCanvas();
    const float s = ui.s;
    const ImVec2 origin = ui.origin;
    const auto at = [&](float x, float y) { return ImVec2(origin.x + x * ui.sx, origin.y + y * ui.sy); };
    ImDrawList* dl = ImGui::GetForegroundDrawList();
    ImFont* title = banner_title_font ? banner_title_font : ImGui::GetFont();
    ImFont* body = ImGui::GetFont();
    const float x = 1190.0f, y = 800.0f, w = 440.0f, h = 140.0f;   // v3: right, under Private Match
    // v2: no box; the texts outlined in black with a hard shadow (as the Mode Select panel)
    const auto inked = [&](ImFont* font, float size, ImVec2 p, ImU32 color, const char* str) {
        const float o = 2.0f * s;
        dl->AddText(font, size, ImVec2(p.x + 4.0f * s, p.y + 6.0f * s), IM_COL32(0, 0, 0, 230), str);
        for (int dx = -1; dx <= 1; ++dx)
            for (int dy = -1; dy <= 1; ++dy)
                if (dx || dy) dl->AddText(font, size, ImVec2(p.x + dx * o, p.y + dy * o), IM_COL32(0, 0, 0, 255), str);
        dl->AddText(font, size, p, color, str);
    };
    (void)w;
    static const ImU32 tiers[] = {IM_COL32(110, 120, 140, 255), IM_COL32(205, 127, 50, 255), IM_COL32(190, 195, 205, 255),
                                  IM_COL32(255, 200, 60, 255), IM_COL32(150, 70, 200, 255), IM_COL32(40, 200, 180, 255),
                                  IM_COL32(210, 50, 50, 255), IM_COL32(255, 235, 170, 255)};
    const int t = c.tier_index >= 0 && c.tier_index <= 7 ? c.tier_index : 0;
    const std::string badge_name = t ? "assets/normal_" + std::to_string(t) : std::string("assets/unranked");
    if (ImTextureData* badge = PanelPicture(badge_name)) {
        dl->AddImage(ImTextureRef(badge->GetTexRef()), at(x + 10.0f, y + 10.0f), at(x + 130.0f, y + 130.0f));
    } else {
        const ImVec2 mid = at(x + 70.0f, y + h * 0.5f);
        dl->AddCircleFilled(mid, 48.0f * s, tiers[t]);
        dl->AddCircle(mid, 48.0f * s, IM_COL32(255, 200, 60, 255), 0, 4.0f * s);
    }
    const float tx = x + 135.0f;
    inked(title, 36.0f * s, at(tx, y + 12.0f), IM_COL32_WHITE, c.name);
    inked(title, 28.0f * s, at(tx, y + 56.0f), IM_COL32(255, 140, 30, 255), c.ready ? c.tier : "...");
    char line[96];
    if (c.ready && c.position > 0) snprintf(line, sizeof line, "MMR %d   \xC2\xB7   %s %d", c.mmr, c.rank_word, c.position);
    else snprintf(line, sizeof line, "MMR %d", c.ready ? c.mmr : 0);
    inked(body, 25.0f * s, at(tx, y + 96.0f), IM_COL32(255, 255, 255, 255), line);
}

void ModeChoicePanel() {
    char icon[32], title_text[96], text[256];
    if (!runtime_online_mode_choice(icon, sizeof icon, title_text, sizeof title_text, text, sizeof text)) return;
    const UiCanvas ui = GameCanvas();
    const float s = ui.s;
    const ImVec2 origin = ui.origin;
    const auto at = [&](float x, float y) { return ImVec2(origin.x + x * ui.sx, origin.y + y * ui.sy); };
    ImDrawList* dl = ImGui::GetForegroundDrawList();
    ImFont* title = banner_title_font ? banner_title_font : ImGui::GetFont();
    ImFont* body = ImGui::GetFont();
    // v2: no box; the texts outlined in black with a hard shadow, as the game's track / mode names
    const float x = 1150.0f, y = 150.0f, w = 600.0f;
    const auto inked = [&](ImFont* font, float size, ImVec2 p, ImU32 color, const char* str, float wrap) {
        const float o = 2.0f * s;
        dl->AddText(font, size, ImVec2(p.x + 4.0f * s, p.y + 6.0f * s), IM_COL32(0, 0, 0, 230), str, nullptr, wrap);
        for (int dx = -1; dx <= 1; ++dx)
            for (int dy = -1; dy <= 1; ++dy)
                if (dx || dy) dl->AddText(font, size, ImVec2(p.x + dx * o, p.y + dy * o), IM_COL32(0, 0, 0, 255), str, nullptr, wrap);
        dl->AddText(font, size, p, color, str, nullptr, wrap);
    };
    if (ImTextureData* picture = PanelPicture(std::string("tacho_card/modos/") + icon))
        dl->AddImage(ImTextureRef(picture->GetTexRef()), at(x, y + 10.0f), at(x + 180.0f, y + 190.0f));
    const float tx = x + 195.0f, tw = (w - 195.0f) * s;
    inked(title, 38.0f * s, at(tx, y + 22.0f), IM_COL32(255, 150, 30, 255), title_text, tw);
    inked(body, 27.0f * s, at(tx, y + 80.0f), IM_COL32(255, 255, 255, 255), text, tw);
}

/// A private room with teams: the game's "Lobby members" list grouped by team, where the game's flat list was
/// (ui/Octane_LobbyMembers, 1920x1080 canvas: header at y 112, rows from x 80 / y 160). Each team a slanted bar in
/// its color with its name, its members under it with the ready tick; the local player in orange, as the game does.
void TeamLobbyList() {
    TeamLobbyMember rows[8];
    int teams = 0;
    const int count = runtime_online_team_lobby(rows, 8, &teams);
    if (count < 0 || teams < 2 || teams > 4) return;
    const UiCanvas ui = GameCanvas();
    const float s = ui.s;
    const ImVec2 origin = ui.origin;
    const auto at = [&](float x, float y) { return ImVec2(origin.x + x * ui.sx, origin.y + y * ui.sy); };
    ImDrawList* dl = ImGui::GetForegroundDrawList();
    ImFont* font = banner_title_font ? banner_title_font : ImGui::GetFont();
    // the teams' colors and names, in the game's language (picked on the team screen; blue, red, green, yellow by default)
    ImU32 colors[4];
    char titles[4][48];
    for (int t = 0; t < 4; ++t) {
        unsigned char rgb[3];
        char color_name[24];
        runtime_online_team_color(t, rgb, color_name, sizeof color_name);
        colors[t] = IM_COL32(rgb[0], rgb[1], rgb[2], 255);
        runtime_online_team_text(0, t, titles[t], sizeof titles[t]);
    }
    // two columns; four teams: two rows of two
    const float column_w = 330.0f, header_h = 34.0f, row_h = 34.0f;
    float column_bottom[2] = {160.0f, 160.0f};
    for (int team = 0; team < teams; ++team) {
        const int column = team % 2;
        const float x = 80.0f + column * (column_w + 20.0f);
        float y = team < 2 ? 160.0f : column_bottom[column] + 14.0f;
        // the team's bar
        const float slant = 12.0f;
        const ImVec2 bar[4] = {at(x + slant, y), at(x + column_w - 30.0f, y), at(x + column_w - 30.0f - slant, y + header_h),
                               at(x, y + header_h)};
        const ImVec2 bar_shadow[4] = {at(x + slant + 4, y + 5), at(x + column_w - 26.0f, y + 5),
                                      at(x + column_w - 26.0f - slant, y + header_h + 5), at(x + 4, y + header_h + 5)};
        dl->AddConvexPolyFilled(bar_shadow, 4, IM_COL32(0, 0, 0, 90));
        dl->AddConvexPolyFilled(bar, 4, colors[team]);
        const char* title = titles[team];
        const float title_size = 26.0f * s;
        const ImVec2 tp = at(x + slant + 10.0f, y + 4.0f);
        for (int ox = -1; ox <= 1; ++ox)
            for (int oy = -1; oy <= 2; ++oy)
                dl->AddText(font, title_size, ImVec2(tp.x + ox * 1.5f * s, tp.y + oy * 1.5f * s), IM_COL32(10, 20, 45, 230), title);
        dl->AddText(font, title_size, tp, IM_COL32(255, 255, 255, 255), title);
        // the room's points so far (race after race), at the bar's right end, once any team has some
        bool any_points = false;
        for (int t = 0; t < teams; ++t) any_points |= runtime_online_team_points(t) > 0;
        if (any_points) {
            char points[16];
            std::snprintf(points, sizeof points, "%d", std::max(runtime_online_team_points(team), 0));
            const float points_size = 28.0f * s;
            const ImVec2 size = font->CalcTextSizeA(points_size, FLT_MAX, 0.0f, points);
            const ImVec2 pp(origin.x + (x + column_w - 30.0f - slant - 10.0f) * ui.sx - size.x, origin.y + (y + 2.0f) * ui.sy);
            for (int ox = -1; ox <= 1; ++ox)
                for (int oy = -1; oy <= 2; ++oy)
                    dl->AddText(font, points_size, ImVec2(pp.x + ox * 1.5f * s, pp.y + oy * 1.5f * s), IM_COL32(40, 14, 0, 230),
                                points);
            dl->AddText(font, points_size, pp, IM_COL32(255, 200, 40, 255), points);
        }
        y += header_h + 6.0f;
        // its members
        for (int i = 0; i < count; ++i) {
            if (rows[i].team != team) continue;
            const ImVec2 c = at(x + 18.0f, y + row_h * 0.5f);
            const float r = 11.0f * s;
            if (rows[i].ready) {   // the game's ready tick: a check mark in the team's color
                dl->AddLine(ImVec2(c.x - r * 0.8f, c.y), ImVec2(c.x - r * 0.15f, c.y + r * 0.7f), IM_COL32(0, 0, 0, 160), 6.0f * s);
                dl->AddLine(ImVec2(c.x - r * 0.15f, c.y + r * 0.7f), ImVec2(c.x + r, c.y - r * 0.8f), IM_COL32(0, 0, 0, 160), 6.0f * s);
                dl->AddLine(ImVec2(c.x - r * 0.8f, c.y), ImVec2(c.x - r * 0.15f, c.y + r * 0.7f), colors[team], 4.0f * s);
                dl->AddLine(ImVec2(c.x - r * 0.15f, c.y + r * 0.7f), ImVec2(c.x + r, c.y - r * 0.8f), colors[team], 4.0f * s);
            }
            // its own points (src/room_player_points.h): those made for this team, which add up to the team's, and to their
            // left the ones made for another team before changing, in that team's color
            struct { char text[16]; ImU32 color; float size, width; } made[4];
            int made_count = 0;
            float made_width = 0.0f;
            if (int own[4]; runtime_online_player_points(rows[i].name, own)) {
                for (int k = 0; k < teams; ++k) {
                    const int t = k == 0 ? team : k <= team ? k - 1 : k;   // this team first
                    if (t != team && !own[t]) continue;
                    auto& m = made[made_count++];
                    std::snprintf(m.text, sizeof m.text, t == team ? "%d" : "+%d", own[t]);
                    const auto light = [&](int shift) { return int((colors[t] >> shift & 0xff) * 6 + 255 * 4) / 10; };
                    m.color = t == team ? IM_COL32(255, 225, 140, 255)
                                        : IM_COL32(light(IM_COL32_R_SHIFT), light(IM_COL32_G_SHIFT), light(IM_COL32_B_SHIFT), 255);
                    m.size = (t == team ? 24.0f : 21.0f) * s;
                    m.width = font->CalcTextSizeA(m.size, FLT_MAX, 0.0f, m.text).x;
                    made_width += m.width + 10.0f * s;
                }
            }
            float name_size = 28.0f * s;
            const float name_room = (column_w - 30.0f - slant - 10.0f - 40.0f) * ui.sx - made_width;
            if (const float w = font->CalcTextSizeA(name_size, FLT_MAX, 0.0f, rows[i].name).x; w > name_room)
                name_size *= std::max(name_room / w, 0.6f);   // a long nickname gives the numbers their place
            const ImVec2 np = at(x + 40.0f, y + 2.0f);
            const ImU32 name_color = rows[i].local ? IM_COL32(255, 150, 28, 255) : IM_COL32(255, 255, 255, 255);
            for (int ox = -1; ox <= 1; ++ox)
                for (int oy = -1; oy <= 2; ++oy)
                    dl->AddText(font, name_size, ImVec2(np.x + ox * 1.5f * s, np.y + oy * 1.5f * s), IM_COL32(10, 20, 45, 230),
                                rows[i].name);
            dl->AddText(font, name_size, np, name_color, rows[i].name);
            float right = origin.x + (x + column_w - 30.0f - slant - 10.0f) * ui.sx;
            for (int k = 0; k < made_count; ++k) {
                const auto& m = made[k];
                const ImVec2 pp(right - m.width, origin.y + (y + 5.0f) * ui.sy + (24.0f * s - m.size) * 0.7f);
                for (int ox = -1; ox <= 1; ++ox)
                    for (int oy = -1; oy <= 2; ++oy)
                        dl->AddText(font, m.size, ImVec2(pp.x + ox * 1.5f * s, pp.y + oy * 1.5f * s), IM_COL32(10, 20, 45, 230), m.text);
                dl->AddText(font, m.size, pp, m.color, m.text);
                right = pp.x - 10.0f * s;
            }
            y += row_h;
        }
        column_bottom[column] = y;
    }
    // how to pick: R1 opens the game's team screen
    const float hint_y = std::max(column_bottom[0], column_bottom[1]) + 12.0f;
    char hint[48];
    runtime_online_team_text(1, 0, hint, sizeof hint);
    const ImVec2 hp = at(84.0f, hint_y);
    const float hint_size = 24.0f * s;
    for (int ox = -1; ox <= 1; ++ox)
        for (int oy = -1; oy <= 2; ++oy)
            dl->AddText(font, hint_size, ImVec2(hp.x + ox * 1.5f * s, hp.y + oy * 1.5f * s), IM_COL32(10, 20, 45, 230), hint);
    dl->AddText(font, hint_size, hp, IM_COL32(255, 220, 120, 255), hint);
    // Tacho: the track draw. The host's hint (R2: 3 / 6 / 8 / 10 tracks, off), then the drawn tracks: the one up next
    // marked, the ones raced dimmed.
    float y = hint_y + 30.0f;
    const auto outlined = [&](const ImVec2& p, float size, ImU32 color, const char* text) {
        for (int ox = -1; ox <= 1; ++ox)
            for (int oy = -1; oy <= 2; ++oy)
                dl->AddText(font, size, ImVec2(p.x + ox * 1.5f * s, p.y + oy * 1.5f * s), IM_COL32(10, 20, 45, 230), text);
        dl->AddText(font, size, p, color, text);
    };
    char people[160];
    runtime_online_team_text(5, 0, people, sizeof people);   // who left with points: they are kept
    if (people[0]) {
        outlined(at(84.0f, y), 22.0f * s, IM_COL32(170, 180, 195, 255), people);
        y += 28.0f;
    }
    runtime_online_team_text(4, 0, people, sizeof people);   // the last draw's best player
    if (people[0]) {
        outlined(at(84.0f, y), 26.0f * s, IM_COL32(255, 200, 40, 255), people);
        y += 34.0f;
    }
    char draw_hint[64];
    runtime_online_team_text(3, 0, draw_hint, sizeof draw_hint);
    if (draw_hint[0]) {
        outlined(at(84.0f, y), hint_size, IM_COL32(255, 220, 120, 255), draw_hint);
        y += 30.0f;
    }
    char tracks[10][48];   // src/runtime_online_mode.c DRAW_MAX
    int next = 0;
    const int drawn = std::min(runtime_online_team_draw(tracks, 10, &next), 10);
    if (drawn <= 0) return;
    y += 8.0f;
    char title[64];
    runtime_online_team_text(2, 0, title, sizeof title);
    const float slant = 12.0f, bar_w = 520.0f, bar_h = 34.0f;
    const ImVec2 bar[4] = {at(80.0f + slant, y), at(80.0f + bar_w, y), at(80.0f + bar_w - slant, y + bar_h), at(80.0f, y + bar_h)};
    const ImVec2 shadow[4] = {at(84.0f + slant, y + 5), at(84.0f + bar_w, y + 5), at(84.0f + bar_w - slant, y + bar_h + 5),
                              at(84.0f, y + bar_h + 5)};
    dl->AddConvexPolyFilled(shadow, 4, IM_COL32(0, 0, 0, 90));
    dl->AddConvexPolyFilled(bar, 4, IM_COL32(255, 140, 20, 255));
    outlined(at(80.0f + slant + 10.0f, y + 4.0f), 26.0f * s, IM_COL32(255, 255, 255, 255), title);
    y += bar_h + 6.0f;
    const bool tight = drawn > 8;   // ten tracks in about the height of eight
    for (int i = 0; i < drawn; ++i) {
        char line[64];
        std::snprintf(line, sizeof line, "%s %d. %s", i == next ? ">" : " ", i + 1, tracks[i]);
        const ImU32 color = i == next ? IM_COL32(255, 150, 28, 255) : i < next ? IM_COL32(150, 160, 175, 255)
                                                                              : IM_COL32(255, 255, 255, 255);
        outlined(at(96.0f, y), (tight ? 22.0f : 26.0f) * s, color, line);
        y += tight ? 25.0f : 30.0f;
    }
}

// Tacho: the CTR title font (<BB_ART_DIR>/ctr-title.ttf) for the members list by team, DejaVu merged under it for
// what it lacks (accents). Called after MakeContext(), before the backend builds the font atlas.
static void AddTeamFont() {
    ImGuiIO& io = ImGui::GetIO();
    banner_title_font = nullptr;
    // BB_TEAM_FONT (run.py/run.sh: art/ctr-title.ttf) names the file; BB_ART_DIR (Tacho's launcher) its folder.
    std::filesystem::path file;
    if (const char* font = std::getenv("BB_TEAM_FONT"); font && *font)
        file = std::filesystem::path(std::u8string(reinterpret_cast<const char8_t*>(font)));
    else if (const char* dir = std::getenv("BB_ART_DIR"); dir && *dir)
        file = std::filesystem::path(std::u8string(reinterpret_cast<const char8_t*>(dir))) / "ctr-title.ttf";
    if (!file.empty()) {
        std::error_code ec;
        if (std::filesystem::is_regular_file(file, ec)) {
            const std::u8string utf8 = file.u8string();
            banner_title_font = io.Fonts->AddFontFromFileTTF(reinterpret_cast<const char*>(utf8.c_str()), 40.0f);
            if (banner_title_font) {
                ImFontConfig merge;
                merge.FontDataOwnedByAtlas = false;
                merge.MergeMode = true;
                io.Fonts->AddFontFromMemoryTTF(const_cast<unsigned char*>(bb_font_ttf),
                                               int(bb_font_ttf_end - bb_font_ttf), 40.0f, &merge);
            }
        }
    }
}

void AnnouncementBanner() {
    Announcement a;
    {
        std::scoped_lock lock{announce_mutex};
        a = announce;
    }
    const auto now = std::chrono::steady_clock::now();
    if (now >= a.until) {
        return;
    }
    const float left = std::chrono::duration<float>(a.until - now).count();
    const float alpha = std::clamp(std::min((kAnnounceSeconds - left) / 0.3f, left / 1.0f), 0.0f, 1.0f);
    static const ImVec4 colors[3] = {ImVec4(0.12f, 0.33f, 0.62f, 1.0f), ImVec4(0.72f, 0.47f, 0.05f, 1.0f),
                                     ImVec4(0.68f, 0.12f, 0.12f, 1.0f)};
    const ImVec4 bg = colors[std::clamp(a.level, 0, 2)];
    const ImGuiViewport* viewport = ImGui::GetMainViewport();
    const float width = std::min(viewport->WorkSize.x * 0.7f, 900.0f * base_scale);
    ImGui::SetNextWindowPos(ImVec2(viewport->WorkPos.x + viewport->WorkSize.x * 0.5f, viewport->WorkPos.y + 24.0f * base_scale),
                            ImGuiCond_Always, ImVec2(0.5f, 0.0f));
    ImGui::SetNextWindowSize(ImVec2(width, 0.0f), ImGuiCond_Always);
    ImGui::PushStyleVar(ImGuiStyleVar_Alpha, alpha);
    ImGui::PushStyleVar(ImGuiStyleVar_WindowRounding, 8.0f * base_scale);
    ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(16.0f * base_scale, 10.0f * base_scale));
    ImGui::PushStyleColor(ImGuiCol_WindowBg, ImVec4(bg.x, bg.y, bg.z, 0.9f));
    ImGui::PushStyleColor(ImGuiCol_Border, ImVec4(1.0f, 1.0f, 1.0f, 0.35f));
    ImGui::Begin("##announcement", nullptr,
                 ImGuiWindowFlags_NoDecoration | ImGuiWindowFlags_NoInputs | ImGuiWindowFlags_NoNav |
                     ImGuiWindowFlags_NoFocusOnAppearing | ImGuiWindowFlags_NoSavedSettings);
    ImGui::TextDisabled("RyuNET");
    ImGui::PushTextWrapPos(0.0f);
    ImGui::TextUnformatted(a.text.c_str());
    ImGui::PopTextWrapPos();
    ImGui::End();
    ImGui::PopStyleColor(2);
    ImGui::PopStyleVar(3);
}

void NoticeBox(const Notice& n, float age) {
    // Slides in from the top, stays, fades out.
    const float in = std::min(age / 0.35f, 1.0f), out = std::clamp((kNoticeSeconds - age) / 0.6f, 0.0f, 1.0f);
    const float alpha = std::min(in, out);
    static const ImVec4 grades[] = {
        ImVec4(1.0f, 0.54f, 0.12f, 1.0f),  // unknown: the port's orange
        ImVec4(0.82f, 0.54f, 0.32f, 1.0f), // bronze
        ImVec4(0.80f, 0.83f, 0.88f, 1.0f), // silver
        ImVec4(1.0f, 0.80f, 0.29f, 1.0f),  // gold
        ImVec4(0.55f, 0.83f, 1.0f, 1.0f),  // platinum
        ImVec4(0.36f, 0.85f, 0.47f, 1.0f), // a friend (PollFriends)
        ImVec4(0.45f, 0.70f, 1.0f, 1.0f),  // an update (PollFriends)
        ImVec4(1.0f, 0.54f, 0.12f, 1.0f),  // a message from the server (PollFriends)
    };
    static const char* const grade_es[] = {"", "Bronce", "Plata", "Oro", "Platino"};
    static const char* const grade_en[] = {"", "Bronze", "Silver", "Gold", "Platinum"};
    const int kind = std::clamp(n.kind, 0, 7);
    const ImVec4 color = grades[kind];
    const bool spanish = BbSettings::Get().menu_language == BbSettings::MenuLanguage::Spanish ||
                         n.title.rfind("Logro", 0) == 0;
    const float s = base_scale;
    const ImGuiViewport* viewport = ImGui::GetMainViewport();
    // Where (the menu's Notifications position): a corner, or the top centre. It slides in from the
    // nearest edge; at the top right it goes under the FPS counter when that shows.
    const auto& settings = BbSettings::Get();
    const int where = std::clamp(settings.notice_position.load(), 0, int(BbSettings::NoticeCount) - 1);
    const bool centre = where == BbSettings::NoticeTopCentre || where == BbSettings::NoticeBottomCentre;
    const bool right = where == BbSettings::NoticeTopRight || where == BbSettings::NoticeBottomRight;
    const bool bottom = where == BbSettings::NoticeBottomRight || where == BbSettings::NoticeBottomLeft ||
                        where == BbSettings::NoticeBottomCentre;
    const float width = (centre ? 520.0f : 440.0f) * s, icon = 84.0f * s, pad = 14.0f * s;
    const float margin = 22.0f * s, slide = (1.0f - in) * 80.0f * s;
    const float under_fps = where == BbSettings::NoticeTopRight
                                ? (settings.show_fps ? 34.0f * s : 0.0f) + corner_ping_height
                                : 0.0f;
    const float x = centre  ? viewport->WorkPos.x + viewport->WorkSize.x * 0.5f
                    : right ? viewport->WorkPos.x + viewport->WorkSize.x - margin
                            : viewport->WorkPos.x + margin;
    const float y = bottom ? viewport->WorkPos.y + viewport->WorkSize.y - margin + slide
                           : viewport->WorkPos.y + margin + under_fps - slide;
    ImGui::SetNextWindowPos(ImVec2(x, y), ImGuiCond_Always,
                            ImVec2(centre ? 0.5f : right ? 1.0f : 0.0f, bottom ? 1.0f : 0.0f));
    ImGui::SetNextWindowSize(ImVec2(width, 0.0f));
    ImGui::PushStyleVar(ImGuiStyleVar_Alpha, alpha);
    ImGui::PushStyleVar(ImGuiStyleVar_WindowRounding, 14.0f * s);
    ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(pad, pad));
    ImGui::PushStyleVar(ImGuiStyleVar_WindowBorderSize, 1.0f);
    ImGui::PushStyleColor(ImGuiCol_WindowBg, ImVec4(0.118f, 0.133f, 0.188f, 0.95f));
    ImGui::PushStyleColor(ImGuiCol_Border, ImVec4(color.x, color.y, color.z, 0.55f));
    ImGui::Begin("##notice", nullptr,
                 ImGuiWindowFlags_NoDecoration | ImGuiWindowFlags_AlwaysAutoResize |
                     ImGuiWindowFlags_NoInputs | ImGuiWindowFlags_NoNav |
                     ImGuiWindowFlags_NoFocusOnAppearing | ImGuiWindowFlags_NoSavedSettings);
    ImDrawList* dl = ImGui::GetWindowDrawList();
    const ImVec2 p = ImGui::GetCursorScreenPos();
    const ImU32 c = ImGui::GetColorU32(color);
    // The picture (or a cup in the grade's colour), with a ring in that colour.
    std::string friend_key = kind == 5 ? n.name : std::string();
    for (char& c : friend_key) c = (char)std::tolower((unsigned char)c);
    const auto friend_picture = friend_key.empty() ? avatar_pictures.end() : avatar_pictures.find(friend_key);
    if (n.texture) {
        dl->AddImageRounded(ImTextureRef(n.texture->GetTexRef()), p, ImVec2(p.x + icon, p.y + icon), ImVec2(0, 0),
                            ImVec2(1, 1), ImGui::GetColorU32(ImVec4(1, 1, 1, 1)), 10.0f * s);
    } else if (friend_picture != avatar_pictures.end() && friend_picture->second.texture) {
        // a friend's notice: their picture from the friends list (src/runtime_avatars.c)
        dl->AddImageRounded(ImTextureRef(friend_picture->second.texture->GetTexRef()), p,
                            ImVec2(p.x + icon, p.y + icon), ImVec2(0, 0), ImVec2(1, 1),
                            ImGui::GetColorU32(ImVec4(1, 1, 1, 1)), 10.0f * s);
    } else if (kind == 7) {
        // A message: a speech bubble with three dots.
        dl->AddRectFilled(p, ImVec2(p.x + icon, p.y + icon), ImGui::GetColorU32(ImVec4(0.149f, 0.169f, 0.231f, 1.0f)), 10.0f * s);
        const ImVec2 a(p.x + icon * 0.18f, p.y + icon * 0.22f), b(p.x + icon * 0.82f, p.y + icon * 0.66f);
        dl->AddRectFilled(a, b, c, icon * 0.12f);
        dl->AddTriangleFilled(ImVec2(p.x + icon * 0.30f, b.y - 1.0f), ImVec2(p.x + icon * 0.46f, b.y - 1.0f),
                              ImVec2(p.x + icon * 0.28f, p.y + icon * 0.82f), c);
        const ImU32 dot = ImGui::GetColorU32(ImVec4(0.149f, 0.169f, 0.231f, 1.0f));
        for (int i = 0; i < 3; ++i) {
            dl->AddCircleFilled(ImVec2(p.x + icon * (0.36f + 0.14f * i), p.y + icon * 0.44f), icon * 0.045f, dot);
        }
    } else if (kind == 6) {
        // An update: a download arrow over a tray, in the update colour.
        dl->AddRectFilled(p, ImVec2(p.x + icon, p.y + icon), ImGui::GetColorU32(ImVec4(0.149f, 0.169f, 0.231f, 1.0f)), 10.0f * s);
        const float cx = p.x + icon * 0.5f, w = icon * 0.09f;
        dl->AddRectFilled(ImVec2(cx - w, p.y + icon * 0.20f), ImVec2(cx + w, p.y + icon * 0.52f), c);
        dl->AddTriangleFilled(ImVec2(cx - icon * 0.22f, p.y + icon * 0.48f), ImVec2(cx + icon * 0.22f, p.y + icon * 0.48f),
                              ImVec2(cx, p.y + icon * 0.70f), c);
        dl->AddRectFilled(ImVec2(p.x + icon * 0.24f, p.y + icon * 0.76f), ImVec2(p.x + icon * 0.76f, p.y + icon * 0.82f), c,
                          2.0f * s);
    } else if (kind == 5) {
        // A friend: head and shoulders in the friend colour.
        dl->AddRectFilled(p, ImVec2(p.x + icon, p.y + icon), ImGui::GetColorU32(ImVec4(0.149f, 0.169f, 0.231f, 1.0f)), 10.0f * s);
        const float cx = p.x + icon * 0.5f;
        dl->AddCircleFilled(ImVec2(cx, p.y + icon * 0.38f), icon * 0.15f, c);
        dl->PathArcTo(ImVec2(cx, p.y + icon * 0.86f), icon * 0.27f, 3.14159265f, 6.28318531f);
        dl->PathFillConvex(c);
    } else {
        dl->AddRectFilled(p, ImVec2(p.x + icon, p.y + icon), ImGui::GetColorU32(ImVec4(0.149f, 0.169f, 0.231f, 1.0f)), 10.0f * s);
        const float w = icon * 0.5f, x = p.x + icon * 0.25f, top = p.y + icon * 0.2f;
        dl->AddRectFilled(ImVec2(x + w * 0.15f, top), ImVec2(x + w * 0.85f, top + w * 0.55f), c, w * 0.3f,
                          ImDrawFlags_RoundCornersBottom);
        dl->AddRectFilled(ImVec2(x + w * 0.44f, top + w * 0.55f), ImVec2(x + w * 0.56f, top + w * 0.85f), c);
        dl->AddRectFilled(ImVec2(x + w * 0.22f, top + w * 0.85f), ImVec2(x + w * 0.78f, top + w), c, 2.0f * s);
    }
    dl->AddRect(p, ImVec2(p.x + icon, p.y + icon), c, 10.0f * s, 0, 2.0f * s);
    ImGui::Dummy(ImVec2(icon, icon));
    ImGui::SameLine(0.0f, 14.0f * s);
    ImGui::BeginGroup();
    ImGui::PushTextWrapPos(ImGui::GetCursorPosX() + width - icon - pad * 2.0f - 14.0f * s);
    ImGui::PushFont(nullptr, ImGui::GetStyle().FontSizeBase * 0.85f);
    std::string header = n.title;
    if (kind >= 1 && kind <= 4) {
        // Trophy grades in the menu's language (Logro: an OCTR trophy, named in Spanish)
        static const char* const grade_more[4][5] = {{"", "Bronze", "Argent", "Or", "Platine"},
                                                     {"", "Bronze", "Prata", "Ouro", "Platina"},
                                                     {"", "Bronze", "Silber", "Gold", "Platin"},
                                                     {"", "Bronzo", "Argento", "Oro", "Platino"}};
        const int more = int(BbSettings::Get().menu_language.load()) - int(BbSettings::MenuLanguage::French);
        header += std::string("  ·  ") + (spanish ? grade_es[kind] : more >= 0 && more < 4 ? grade_more[more][kind]
                                                                                           : grade_en[kind]);
    }
    ImGui::TextColored(color, "%s", header.c_str());
    ImGui::PopFont();
    ImGui::PushFont(nullptr, ImGui::GetStyle().FontSizeBase * 1.3f);
    ImGui::TextUnformatted(n.name.c_str());
    ImGui::PopFont();
    if (!n.detail.empty()) {
        ImGui::PushStyleColor(ImGuiCol_Text, kMenuGrey);
        ImGui::TextUnformatted(n.detail.c_str());
        ImGui::PopStyleColor();
    }
    ImGui::PopTextWrapPos();
    ImGui::EndGroup();
    ImGui::End();
    ImGui::PopStyleColor(2);
    ImGui::PopStyleVar(4);
}

void TextPrompt() {
    std::string title, text;
    {
        std::scoped_lock lock{prompt_mutex};
        title = prompt_title;
        text = prompt_text;
    }
    const ImGuiViewport* viewport = ImGui::GetMainViewport();
    ImGui::SetNextWindowPos(ImVec2(viewport->WorkPos.x + viewport->WorkSize.x * 0.5f,
                                   viewport->WorkPos.y + viewport->WorkSize.y * 0.5f),
                            ImGuiCond_Always, ImVec2(0.5f, 0.5f));
    ImGui::SetNextWindowBgAlpha(0.9f);
    ImGui::Begin("##textprompt", nullptr,
                 ImGuiWindowFlags_NoDecoration | ImGuiWindowFlags_AlwaysAutoResize |
                     ImGuiWindowFlags_NoInputs | ImGuiWindowFlags_NoNav |
                     ImGuiWindowFlags_NoFocusOnAppearing);
    ImGui::TextUnformatted(title.c_str());
    ImGui::Separator();
    ImGui::Text("%s_", text.c_str());
    ImGui::Separator();
    ImGui::TextUnformatted("Keyboard: type, Backspace = delete, Enter = OK, Esc = cancel");
    ImGui::End();
}

// SacredFire: "Ultrawide?" with Yes / No and "Ask me every time". A choice that differs from the
// one the game started with restarts it (the size is patched into the executable at start).
void UltrawidePrompt() {
    auto& s = BbSettings::Get();
    const ImGuiViewport* viewport = ImGui::GetMainViewport();
    ImGui::SetNextWindowPos(ImVec2(viewport->WorkPos.x + viewport->WorkSize.x * 0.5f,
                                   viewport->WorkPos.y + viewport->WorkSize.y * 0.5f),
                            ImGuiCond_Always, ImVec2(0.5f, 0.5f));
    ImGui::SetNextWindowBgAlpha(0.95f);
    ImGui::SetNextWindowFocus();
    ImGui::Begin("##ultrawide", nullptr,
                 ImGuiWindowFlags_NoDecoration | ImGuiWindowFlags_AlwaysAutoResize |
                     ImGuiWindowFlags_NoSavedSettings);
    ImGui::Text("Ultrawide %dx%d?", s.display_w.load(), s.display_h.load());
    ImGui::Separator();
    ImGui::TextUnformatted("Yes: the game fills the whole monitor (gameplay is drawn wider).");
    ImGui::TextUnformatted("No: 16:9 with black bars, as on the PS4.");
    ImGui::Spacing();
    int choice = -1;
    if (ImGui::Button("Yes, ultrawide")) choice = 1;
    ImGui::SetItemDefaultFocus();
    ImGui::SameLine();
    if (ImGui::Button("No, 16:9")) choice = 0;
    ImGui::Spacing();
    bool ask = s.ultrawide_ask;
    if (ImGui::Checkbox("Ask me every time the game starts", &ask)) {
        s.ultrawide_ask = ask;
    }
    ImGui::TextDisabled("Cross / Enter: choose   Insert or L3+R3: settings menu later");
    ImGui::End();
    if (choice >= 0) {
        BbSettings::SetUltrawide(choice == 1);
        BbSettings::Save();
        ultrawide_prompt = false;
        std::printf("Ultrawide: %s (ask every time: %d)\n", choice ? "on" : "off", int(s.ultrawide_ask));
        if (BbSettings::RenderSizeNeedsRestart()) {
            runtime_restart();
        }
    }
}

} // namespace

void SetTextPrompt(bool active, const std::string& prompt, const std::string& text) {
    {
        std::scoped_lock lock{prompt_mutex};
        prompt_title = prompt;
        prompt_text = text;
    }
    prompt_active = active;
}

/// The system's Chinese, Japanese and Korean fonts, which the CTR font and DejaVu lack (12/12: chat lines in
/// Japanese or Chinese were boxes), merged after them as the launcher does (launcher.cpp SetupFonts): ImGui 1.92
/// loads a glyph from them only when a text uses it. Missing files are skipped.
static std::vector<std::filesystem::path> CjkFonts() {
    std::vector<std::filesystem::path> files;
#ifdef _WIN32
    const char* windir = std::getenv("WINDIR");
    const std::filesystem::path dir = std::filesystem::path(windir && *windir ? windir : "C:\\Windows") / "Fonts";
    for (const char* name : {"msyh.ttc", "YuGothM.ttc", "malgun.ttf"}) files.push_back(dir / name);
#else
    for (const char* lang : {"zh", "ja", "ko"}) {
        const std::string command = std::string("fc-match --format=%{file} 'sans:lang=") + lang + "' 2>/dev/null";
        if (FILE* pipe = popen(command.c_str(), "r")) {
            char path[1024] = "";
            const size_t got = std::fread(path, 1, sizeof path - 1, pipe);
            pclose(pipe);
            path[got] = 0;
            const std::filesystem::path file(path);
            if (got && std::find(files.begin(), files.end(), file) == files.end()) files.push_back(file);
        }
    }
#endif
    return files;
}

static void AddCjkFallbacks(float size) {
    ImGuiIO& io = ImGui::GetIO();
    std::error_code ec;
    for (const auto& file : CjkFonts()) {
        if (!std::filesystem::is_regular_file(file, ec)) continue;
        ImFontConfig merge;
        merge.MergeMode = true;
        const std::u8string utf8 = file.u8string();
        io.Fonts->AddFontFromFileTTF(reinterpret_cast<const char*>(utf8.c_str()), size, &merge);
    }
}

/// The ImGui context, whichever backend draws it (holds imgui_mutex).
static void MakeContext() {
    IMGUI_CHECKVERSION();
    ImGui::CreateContext();
    ImGuiIO& io = ImGui::GetIO();
    io.IniFilename = nullptr; // window positions are not kept
    io.ConfigFlags |= ImGuiConfigFlags_NavEnableKeyboard | ImGuiConfigFlags_NavEnableGamepad;
    io.BackendFlags |= ImGuiBackendFlags_HasGamepad;
    io.BackendPlatformName = "bbport";

    ImGui::StyleColorsDark();
    ApplyMenuTheme();

    // Tacho: la letra del CTR (<BB_ART_DIR>/ctr-text.ttf, CCGeekSpeak) primero; la DejaVu de siempre queda debajo
    // para lo que esa no trae (cirilico del menu en ruso, simbolos). Sin el archivo, solo DejaVu como antes.
    bool ctr_text = false;
    if (const char* dir = std::getenv("BB_ART_DIR"); dir && *dir) {
        std::error_code ec;
        const std::filesystem::path file =
            std::filesystem::path(std::u8string(reinterpret_cast<const char8_t*>(dir))) / "ctr-text.ttf";
        if (std::filesystem::is_regular_file(file, ec)) {
            const std::u8string utf8 = file.u8string();
            ctr_text = io.Fonts->AddFontFromFileTTF(reinterpret_cast<const char*>(utf8.c_str()), 18.0f) != nullptr;
        }
    }
    ImFontConfig font_config;
    font_config.FontDataOwnedByAtlas = false;
    font_config.MergeMode = ctr_text;
    io.Fonts->AddFontFromMemoryTTF(const_cast<unsigned char*>(bb_font_ttf),
                                   int(bb_font_ttf_end - bb_font_ttf), 18.0f, &font_config);
    AddCjkFallbacks(18.0f);
}

void Init(const Vulkan::Instance& instance, vk::Format format, u32 image_count) {
    std::scoped_lock lock{imgui_mutex};
    if (initialized) {
        return;
    }
    MakeContext();
    AddTeamFont();

    const vk::Instance vk_instance = instance.GetInstance();
    ImGui_ImplVulkan_LoadFunctions(
        instance.ApiVersion(),
        [](const char* name, void* user) {
            return VULKAN_HPP_DEFAULT_DISPATCHER.vkGetInstanceProcAddr(
                *static_cast<const vk::Instance*>(user), name);
        },
        const_cast<vk::Instance*>(&vk_instance));

    const VkFormat color_format = static_cast<VkFormat>(format);
    ImGui_ImplVulkan_InitInfo info{};
    info.ApiVersion = instance.ApiVersion();
    info.Instance = vk_instance;
    info.PhysicalDevice = instance.GetPhysicalDevice();
    info.Device = instance.GetDevice();
    info.QueueFamily = instance.GetGraphicsQueueFamilyIndex();
    info.Queue = instance.GetGraphicsQueue();
    info.DescriptorPoolSize = 96; // the font atlas and the trophy pictures
    info.MinImageCount = std::max(image_count, 2u);
    info.ImageCount = std::max(image_count, 2u);
    info.UseDynamicRendering = true;
    info.PipelineInfoMain.PipelineRenderingCreateInfo = {
        .sType = VK_STRUCTURE_TYPE_PIPELINE_RENDERING_CREATE_INFO_KHR,
        .colorAttachmentCount = 1,
        .pColorAttachmentFormats = &color_format,
    };
    if (!ImGui_ImplVulkan_Init(&info)) {
        std::printf("Overlay: ImGui Vulkan backend init failed\n");
        ImGui::DestroyContext();
        return;
    }
    initialized = true;
    std::printf("Overlay: menu ready (Insert or L3+R3)\n");
}

#ifdef _WIN32
void InitD3d11(void* device, void* context) {
    std::scoped_lock lock{imgui_mutex};
    if (initialized) {
        return;
    }
    MakeContext();
    AddTeamFont();
    if (!ImGui_ImplDX11_Init(static_cast<ID3D11Device*>(device), static_cast<ID3D11DeviceContext*>(context))) {
        std::printf("Overlay: ImGui Direct3D 11 backend init failed\n");
        ImGui::DestroyContext();
        return;
    }
    initialized = true;
    std::printf("Overlay: menu ready (Insert or L3+R3)\n");
}
#endif

void UpdateTextInput(SDL_Window* window) {
    if (open_request.exchange(false)) {
        std::scoped_lock lock{imgui_mutex};
        if (initialized) {
            SetOpen(true);
        }
    }
    bool want = false;
    {
        std::scoped_lock lock{imgui_mutex};
        want = initialized && (menu_open || chat_typing) && ImGui::GetIO().WantTextInput;
    }
    if (want != SDL_TextInputActive(window)) {
        if (want) {
            SDL_StartTextInput(window);
        } else {
            SDL_StopTextInput(window);
        }
    }
}

bool HandleEvent(const SDL_Event& event) {
    std::scoped_lock lock{imgui_mutex};
    if (!initialized) {
        return false;
    }
    ImGuiIO& io = ImGui::GetIO();
    const bool is_open = menu_open || ultrawide_prompt;
    const bool typing = chat_typing;
    switch (event.type) {
    case SDL_EVENT_KEY_DOWN:
    case SDL_EVENT_KEY_UP: {
        const bool down = event.type == SDL_EVENT_KEY_DOWN;
        if (down && !event.key.repeat && !quit_dialog_open &&
            (event.key.key == SDLK_INSERT || (menu_open && !dm_dialog_open && event.key.key == SDLK_ESCAPE))) {
            SetOpen(event.key.key == SDLK_INSERT ? !is_open : false);
            return true;
        }
        if (down && !event.key.repeat && !typing && event.key.key == SDLK_M && (event.key.mod & SDL_KMOD_CTRL)) {
            auto& s = BbSettings::Get();
            const bool muted = !s.muted.load();
            s.muted = muted;
            std::printf("Sound: %s (Ctrl+M)\n", muted ? "muted" : "on");
            std::fflush(stdout);
            return true;
        }
        if (down && !event.key.repeat && !is_open && !typing && event.key.key == SDLK_T && ChatShowing()) {
            chat_typing = true;
            chat_focus = true;
            return true;
        }
        if (!is_open && !typing) {
            // The Enter or Esc that closed the chat comes up after it: ImGui must see that, or it
            // keeps the key down and its repeat closes the chat the next time it opens.
            if (const ImGuiKey key = KeyFromSdl(event.key.key); !down && key != ImGuiKey_None) {
                io.AddKeyEvent(key, false);
            }
            return false;
        }
        io.AddKeyEvent(ImGuiMod_Ctrl, (event.key.mod & SDL_KMOD_CTRL) != 0);
        io.AddKeyEvent(ImGuiMod_Shift, (event.key.mod & SDL_KMOD_SHIFT) != 0);
        io.AddKeyEvent(ImGuiMod_Alt, (event.key.mod & SDL_KMOD_ALT) != 0);
        if (const ImGuiKey key = KeyFromSdl(event.key.key); key != ImGuiKey_None) {
            io.AddKeyEvent(key, down);
        }
        return true;
    }
    case SDL_EVENT_GAMEPAD_BUTTON_DOWN:
    case SDL_EVENT_GAMEPAD_BUTTON_UP: {
        const bool down = event.type == SDL_EVENT_GAMEPAD_BUTTON_DOWN;
        const u8 button = event.gbutton.button;
        if (button == SDL_GAMEPAD_BUTTON_LEFT_STICK) {
            l3_down = down;
        } else if (button == SDL_GAMEPAD_BUTTON_RIGHT_STICK) {
            r3_down = down;
        }
        if (down && l3_down && r3_down && !quit_dialog_open) {
            SetOpen(!is_open);
            return true;
        }
        if (!is_open) {
            return false;
        }
        if (const ImGuiKey key = KeyFromGamepad(button); key != ImGuiKey_None) {
            io.AddKeyEvent(key, down);
        }
        return true;
    }
    case SDL_EVENT_TEXT_INPUT: {
        // Typed characters (Ctrl+click on a slider, a text field): key events alone erase but
        // do not type. SDL sends them while text input is on (UpdateTextInput).
        if (!is_open && !typing) {
            return false;
        }
        io.AddInputCharactersUTF8(event.text.text);
        return true;
    }
    case SDL_EVENT_MOUSE_MOTION: {
        if (!is_open) {
            return false;
        }
        const float density = PixelDensity(event.motion.windowID);
        io.AddMousePosEvent(event.motion.x * density, event.motion.y * density);
        return true;
    }
    case SDL_EVENT_MOUSE_BUTTON_DOWN:
    case SDL_EVENT_MOUSE_BUTTON_UP: {
        if (!is_open) {
            return false;
        }
        const int button = event.button.button == SDL_BUTTON_LEFT    ? 0
                           : event.button.button == SDL_BUTTON_RIGHT  ? 1
                           : event.button.button == SDL_BUTTON_MIDDLE ? 2
                                                                      : -1;
        if (button >= 0) {
            io.AddMouseButtonEvent(button, event.type == SDL_EVENT_MOUSE_BUTTON_DOWN);
        }
        return true;
    }
    case SDL_EVENT_MOUSE_WHEEL:
        if (!is_open) {
            return false;
        }
        io.AddMouseWheelEvent(event.wheel.x, event.wheel.y);
        return true;
    default:
        return false;
    }
}

bool Visible() {
    PollFriends();
    BbVoice::Start(); // once: the voice thread (it waits while voice is off)
    if (initialized && !ultrawide_prompt_checked) {
        // Once, at the first presented frame: the first start, or every start with ultrawide_ask.
        ultrawide_prompt_checked = true;
        const auto& s = BbSettings::Get();
        if (BbSettings::UltrawideAvailable() && (s.ultrawide < 0 || s.ultrawide_ask)) {
            ultrawide_prompt = true;
        }
    }
    bool notice = false;
    {
        std::scoped_lock lock{notice_mutex};
        notice = !notices.empty();
    }
    return initialized && (menu_open || prompt_active || ultrawide_prompt || BbSettings::Get().show_fps ||
                           BbSettings::Get().muted ||
                           (BbSettings::Get().show_ping && InOnlineRoom()) || AnnouncementActive() || notice ||
                           runtime_spectate_viewers() > 0 || ReplayResultsShowing() || ChatShowing() ||
                           !BbVoice::Speaking().empty() ||
                           runtime_online_team_lobby(nullptr, 0, nullptr) >= 0 || runtime_online_mode_select_screen() ||
                           runtime_elimination_banner(nullptr, 0, nullptr, 0, nullptr, nullptr) ||
                           runtime_ranked_queue_banner(nullptr, nullptr, nullptr, nullptr, nullptr) ||
                           runtime_elimination_spectator(nullptr, 0, nullptr, nullptr, nullptr) ||
                           runtime_free_camera_legend(nullptr) || runtime_friend_rows(nullptr, 0) > 0 || runtime_online_player_card(nullptr) ||
                           runtime_online_mode_choice(nullptr, 0, nullptr, 0, nullptr, 0));
}

void Notify(const std::string& title, const std::string& name, const std::string& detail, int kind,
            const void* png, size_t png_size) {
    Notice n;
    n.title = title;
    n.name = name;
    n.detail = detail;
    n.kind = kind;
    if (png && png_size) {
        auto rgba = std::make_shared<std::vector<unsigned char>>();
        if (DecodePng(static_cast<const unsigned char*>(png), png_size, *rgba)) n.rgba = rgba;
    }
    std::scoped_lock lock{notice_mutex};
    if (notices.size() < 16) {
        notices.push_back(std::move(n));
    }
}

void OpenMenu() {
    open_request = true;
}

void QuitGame() {
    SDL_Event quit{};
    quit.type = SDL_EVENT_QUIT;
    SDL_PushEvent(&quit);
}

bool MenuOpen() {
    return menu_open;
}

bool TakePadRescan() {
    return pad_rescan_requested.exchange(false, std::memory_order_relaxed);
}

void SetPadStatus(int port, const std::string& name, bool pressing) {
    if (port < 0 || port >= int(std::size(pad_status))) return;
    std::lock_guard lk{pad_status_mutex};
    pad_status[port].name = name;
    pad_status[port].pressing = pressing;
}

/// The game reads the keyboard's state itself (runtime_pad.c): what is typed in the chat must not
/// move its menus, nor the Enter or Esc that closed it, still down, accept or leave the room.
bool ChatHoldsKeyboard() {
    if (chat_typing) {
        chat_closing = true;
        return true;
    }
    if (!chat_closing) {
        return false;
    }
    const bool* keys = SDL_GetKeyboardState(nullptr);
    if (keys && (keys[SDL_SCANCODE_RETURN] || keys[SDL_SCANCODE_KP_ENTER] || keys[SDL_SCANCODE_ESCAPE])) {
        return true;
    }
    chat_closing = false;
    return false;
}

bool CapturesInput() {
    // The text dialog too: keys typed into it (Backspace is the touchpad) stay out of the game.
    return menu_open || prompt_active || ultrawide_prompt || ChatHoldsKeyboard();
}

/// The time since the last picture, for the FPS readout and the performance diagnostic
/// (measured also while nothing is drawn), in ms.
static float NotePresent() {
    const auto now = std::chrono::steady_clock::now();
    const float ms = std::chrono::duration<float, std::milli>(now - last_present).count();
    last_present = now;
    if (ms > 0.0f && ms < 1000.0f) {
        frame_ms_avg = frame_ms_avg == 0.0f ? ms : frame_ms_avg * 0.95f + ms * 0.05f;
    }
    BbPerf::Frame(ms); // the performance diagnostic (bbport_perf.h)
    return ms;
}

/// What the menu draws in this picture, whichever backend draws it (holds imgui_mutex).
static void BuildFrame(u32 width, u32 height, float ms, void (*backend_new_frame)()) {
    ImGuiIO& io = ImGui::GetIO();
    io.DisplaySize = ImVec2(float(width), float(height));
    io.DeltaTime = ms > 0.0f && ms < 1000.0f ? ms / 1000.0f : 1.0f / 60.0f;
    // UI scale follows the display height (1080p = 1).
    const float scale = std::max(float(height) / 1080.0f, 0.75f);
    if (std::abs(scale - base_scale) > 0.01f) {
        ImGuiStyle& style = ImGui::GetStyle();
        style.ScaleAllSizes(scale / base_scale);
        style.FontScaleMain = scale;
        base_scale = scale;
    }

    backend_new_frame();
    ImGui::NewFrame();
    if (menu_open) {
        Menu();
    }
    if (BbSettings::Get().show_fps && !menu_open) {
        FpsCounter();
    }
    if (BbSettings::Get().muted && !menu_open) {
        MutedBadge();
    }
    corner_ping_height = 0.0f;
    if (BbSettings::Get().show_ping && !menu_open && InOnlineRoom()) {
        PingCounter();
    }
    if (const int viewers = runtime_spectate_viewers(); viewers > 0 && !menu_open) {
        SpectatorBadge(viewers);
    }
    if (const auto speaking = BbVoice::Speaking(); !speaking.empty()) {
        // in a race, a loudspeaker by the nickname over the kart: the game's own text ends with it
        // when its fonts have it (runtime_voice_glyph), else drawn here; in the room list the game's
        // row shows its own (runtime_voice_speaking), so nothing else on screen
        if (!menu_open && !runtime_voice_glyph()) VoiceOverKarts(speaking);
    }
    if (!menu_open) TakeAvatars(); // pictures that arrived: friend notices show them too
    if (RrView replay; !menu_open && runtime_replay_view(&replay) && replay.results) {
        ReplayResults(replay);
    }
    if (menu_open || !ChatShowing()) {
        chat_typing = false; // the race started, or the menu took the keyboard
    }
    if (!menu_open && ChatShowing()) {
        ChatBox();
    }
    if (prompt_active && !menu_open) {
        TextPrompt();
    }
    {
        float age = 0.0f;
        if (Notice* notice = CurrentNotice(age)) {
            const Notice copy = *notice;
            NoticeBox(copy, age);
        }
    }
    AnnouncementBanner();
    if (!menu_open) TeamLobbyList();
    if (!menu_open) RankedRulesNotice();
    if (!menu_open) EliminationBanner();
    RankedQueueBanner();   // always while searching, the port's menu open too (the user, 27/11)
    if (!menu_open) SpectatorLegend();
    if (!menu_open) FreeCameraLegend();
    if (!menu_open) FriendPictures();   // Tacho: the invite list's Discord pictures
    if (!menu_open) PlayerCard();       // Tacho: the main online menu's player card
    if (!menu_open) ModeChoicePanel();  // Tacho: the Mode Select screen's mode picture and description
    if (ultrawide_prompt && !menu_open) {
        UltrawidePrompt();
    }
    static auto saved_at = std::chrono::steady_clock::time_point{};
    const auto now = std::chrono::steady_clock::now();
    if (dirty && (!ImGui::IsAnyItemActive() || now - saved_at >= std::chrono::milliseconds(150))) {
        BbSettings::Save();
        BbGraphicsTab::RequestRefresh();
        dirty = false;
        saved_at = now;
    }
    ImGui::Render();
}

void NotePlainPresent() {
    NotePresent();
}

void Render(vk::CommandBuffer cmdbuf, vk::ImageView view, vk::Extent2D extent) {
    const float ms = NotePresent();
    if (!Visible()) {
        return;
    }
    std::scoped_lock lock{imgui_mutex};
    BuildFrame(extent.width, extent.height, ms, ImGui_ImplVulkan_NewFrame);

    const vk::RenderingAttachmentInfo attachment{
        .imageView = view,
        .imageLayout = vk::ImageLayout::eColorAttachmentOptimal,
        .loadOp = vk::AttachmentLoadOp::eLoad,
        .storeOp = vk::AttachmentStoreOp::eStore,
    };
    cmdbuf.beginRendering(vk::RenderingInfo{
        .renderArea = {{0, 0}, extent},
        .layerCount = 1,
        .colorAttachmentCount = 1,
        .pColorAttachments = &attachment,
    });
    {
        // Font atlas uploads submit to the graphics queue themselves.
        std::scoped_lock submit_lock{Vulkan::Scheduler::submit_mutex};
        ImGui_ImplVulkan_RenderDrawData(ImGui::GetDrawData(), cmdbuf);
    }
    cmdbuf.endRendering();
}

#ifdef _WIN32
void RenderD3d11(std::uint32_t width, std::uint32_t height) {
    const float ms = NotePresent();
    if (!Visible() || !initialized) {
        return;
    }
    std::scoped_lock lock{imgui_mutex};
    BuildFrame(width, height, ms, ImGui_ImplDX11_NewFrame);
    ImGui_ImplDX11_RenderDrawData(ImGui::GetDrawData());
}
#endif

} // namespace BbOverlay
