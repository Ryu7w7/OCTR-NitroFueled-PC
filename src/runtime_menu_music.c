/* Tacho: the Sound page's "Menu music" selector (above "Original music"): Remake / CTR original / Nitro Kart.
 * USA 1.21 addresses.
 * - The selector: a copy of "Favourite boost gauge" (CGuiBehaviorOctaneGlobalOptionSelector, vtable 0x27746d0) with
 *   its option id (+0x1c8) = MENU_MUSIC_ID and three labels (tools/build_opcion14.py). The game only keeps ids 7 and 9;
 *   for ours: on display (0x125da80, the selector base's "show the current value", +0x190 = index) the index comes
 *   from the byte TACHO_OPTIONS + 4 (runtime_tacho_options.c keeps it in tacho_options.txt), on change
 *   (0x127f5e0, vtable +0x100: self, new index) the byte gets it.
 * - The music: in the game's stream path builder (0x296e60), at 0x296fe2 (`mov rcx, r14; mov r8, r15` before the
 *   sprintf: r14 = ".\wavs\Music\<name>.wav", r15 = the bank), the menu themes mus_frontscreen_menu_lp and
 *   mus_onlinelobby_menu_lp become <name>_ctr / <name>_cnk (streams added by the internal CNK package), as the radio mod did. A change sounds the next time the
 *   game starts the menu theme.
 * SPDX-License-Identifier: GPL-2.0-or-later */
#include "runtime_replay_internal.h"
#include <stdio.h>
#include <string.h>
#include <unistd.h>

enum { TACHO_OPTIONS = 0x2beeff8, MENU_MUSIC_BYTE = 4, MENU_MUSIC_ID = 0x7a, SELECTOR_VTABLE = 0x27746d0 };
enum { F_SELECTOR_SHOW = 0x125da80, F_SELECTOR_CHANGE = 0x127f5e0, STREAM_SITE = 0x296fe2 };
/* The music system (global as 0xae15ee loads it) and its restart: resets the music and plays the screen's music
 * again, so the path builder is asked for the menu theme anew (the musica-boton mod's R3 live switch, v0.4). */
enum { MUSIC_SYSTEM = 0x2abb750, F_MUSIC_RESTART = 0xae2a50 };
typedef void ABI music_restart_fn(void *system);

void *menu_music_show_cont, *menu_music_change_cont, *menu_music_stream_back;

/* The object's vtable pointer need not be the table's start (Alchemy objects): ours if the table holds the
 * selector's change function (USA 0x127f5e0, EU 0x127f5d0: the one hooked, its slot +0x100) and the option id is ours. */
static int is_global(const unsigned char *self);
static int ours(const unsigned char *self) {
    return is_global(self) && RR_AT(self, 0x1c8, int32_t) == MENU_MUSIC_ID;
}
static int is_global(const unsigned char *self) {
    if (!self) return 0;
    void *const *vt = *(void *const *const *)self;
    if (!vt) return 0;
    if (!menu_music_change_cont) return 0;
    const void *change = (const unsigned char *)menu_music_change_cont - 6;   /* the hooked entry, either edition */
    int found = 0;
    for (int i = 0; i < 48 && !found; i++) found = vt[i] == change;
    return found;
}

void ABI menu_music_show(unsigned char *self);
void ABI menu_music_show(unsigned char *self) {
    if (!ours(self)) return;
    const int value = *rr_game(TACHO_OPTIONS + MENU_MUSIC_BYTE);
    RR_AT(self, 0x190, int32_t) = value <= 2 ? value : 0;
}

void ABI menu_music_change(unsigned char *self, int index);
void ABI menu_music_change(unsigned char *self, int index) {
    if (!ours(self) || index < 0 || index > 2) return;
    if (*rr_game(TACHO_OPTIONS + MENU_MUSIC_BYTE) == (unsigned char)index) return;
    *rr_game(TACHO_OPTIONS + MENU_MUSIC_BYTE) = (unsigned char)index;
    void *system = *(void **)rr_game(MUSIC_SYSTEM);
    if (system) ((music_restart_fn *)rr_game(F_MUSIC_RESTART))(system);
    printf("Menu music: %s\n", index == 1 ? "CTR original" : index == 2 ? "Nitro Kart" : "Remake");
    fflush(stdout);
}

/* The stream is there (the launcher serves it: scripts/tacho_cnk.py menu_music); without it the game's own song stays. */
static int served(int theme, int value) {
    static signed char known[2][3];
    static const char *const names[2] = {"frontscreen", "onlinelobby"};
    if (!known[theme][value]) {
        char guest[200], host[1200];
        snprintf(guest, sizeof guest, "/app0/sound_streams/wavs/Music/mus_%s_menu_lp_%s,music_bank,NoLoc,48000,40,0,1.snd",
                 names[theme], value == 1 ? "ctr" : "cnk");
        known[theme][value] = !runtime_file_translate(guest, host, sizeof host) && !access(host, 0) ? 1 : -1;
        if (known[theme][value] < 0) { printf("Menu music: %s is not served\n", guest); fflush(stdout); }
    }
    return known[theme][value] > 0;
}

static char swapped[2][64];
void ABI menu_music_stream(char **wav, char **bank);
void ABI menu_music_stream(char **wav, char **bank) {
    (void)bank;
    const int value = *rr_game(TACHO_OPTIONS + MENU_MUSIC_BYTE);
    if (!wav || !*wav || value < 1 || value > 2) return;
    static const char *const themes[2] = {"mus_frontscreen_menu_lp", "mus_onlinelobby_menu_lp"};
    for (int i = 0; i < 2; i++) {
        char want[64];
        snprintf(want, sizeof want, ".\\wavs\\Music\\%s.wav", themes[i]);
        if (strcmp(*wav, want)) continue;
        if (!served(i, value)) return;
        snprintf(swapped[i], sizeof swapped[i], ".\\wavs\\Music\\%s_%s.wav", themes[i], value == 1 ? "ctr" : "cnk");
        *wav = swapped[i];
        return;
    }
}

/* The selector hooks: arguments kept (rdi self, rsi index, rdx, rcx), the 6 bytes of the prologue, then on.
 * The stream hook: every register a C call may change is kept (vector ones too), as the radio mod's. */
__asm__(".globl menu_music_show_stub\n menu_music_show_stub:\n"
        "push %rdi\n push %rsi\n push %rdx\n push %rcx\n push %r8\n push %r9\n push %rax\n"
        "call menu_music_show\n"
        "pop %rax\n pop %r9\n pop %r8\n pop %rcx\n pop %rdx\n pop %rsi\n pop %rdi\n"
        "push %rbp\n mov %rsp, %rbp\n push %r15\n jmp *menu_music_show_cont(%rip)\n"
        ".globl menu_music_change_stub\n menu_music_change_stub:\n"
        "push %rdi\n push %rsi\n push %rdx\n push %rcx\n push %r8\n push %r9\n push %rax\n"
        "call menu_music_change\n"
        "pop %rax\n pop %r9\n pop %r8\n pop %rcx\n pop %rdx\n pop %rsi\n pop %rdi\n"
        "push %rbp\n mov %rsp, %rbp\n push %r15\n jmp *menu_music_change_cont(%rip)\n"
        ".globl menu_music_stream_stub\n menu_music_stream_stub:\n"
        "push %rax\n push %rcx\n push %rdx\n push %rsi\n push %rdi\n push %r8\n push %r9\n push %r10\n push %r11\n push %rbx\n"
        "mov %rsp, %rbx\n and $-16, %rsp\n sub $256, %rsp\n"
        "movdqu %xmm0, 0(%rsp)\n movdqu %xmm1, 16(%rsp)\n movdqu %xmm2, 32(%rsp)\n movdqu %xmm3, 48(%rsp)\n"
        "movdqu %xmm4, 64(%rsp)\n movdqu %xmm5, 80(%rsp)\n movdqu %xmm6, 96(%rsp)\n movdqu %xmm7, 112(%rsp)\n"
        "movdqu %xmm8, 128(%rsp)\n movdqu %xmm9, 144(%rsp)\n movdqu %xmm10, 160(%rsp)\n movdqu %xmm11, 176(%rsp)\n"
        "movdqu %xmm12, 192(%rsp)\n movdqu %xmm13, 208(%rsp)\n movdqu %xmm14, 224(%rsp)\n movdqu %xmm15, 240(%rsp)\n"
        "push %r15\n push %r14\n mov %rsp, %rdi\n lea 8(%rsp), %rsi\n call menu_music_stream\n pop %r14\n pop %r15\n"
        "movdqu 0(%rsp), %xmm0\n movdqu 16(%rsp), %xmm1\n movdqu 32(%rsp), %xmm2\n movdqu 48(%rsp), %xmm3\n"
        "movdqu 64(%rsp), %xmm4\n movdqu 80(%rsp), %xmm5\n movdqu 96(%rsp), %xmm6\n movdqu 112(%rsp), %xmm7\n"
        "movdqu 128(%rsp), %xmm8\n movdqu 144(%rsp), %xmm9\n movdqu 160(%rsp), %xmm10\n movdqu 176(%rsp), %xmm11\n"
        "movdqu 192(%rsp), %xmm12\n movdqu 208(%rsp), %xmm13\n movdqu 224(%rsp), %xmm14\n movdqu 240(%rsp), %xmm15\n"
        "mov %rbx, %rsp\n pop %rbx\n pop %r11\n pop %r10\n pop %r9\n pop %r8\n pop %rdi\n pop %rsi\n pop %rdx\n pop %rcx\n pop %rax\n"
        "mov %r14, %rcx\n mov %r15, %r8\n jmp *menu_music_stream_back(%rip)\n");
extern void menu_music_show_stub(void), menu_music_change_stub(void), menu_music_stream_stub(void);

void runtime_menu_music_install(int eu) {
    (void)eu;   /* EU 1.21: the selector functions 0x10 lower (found by rr_hook_entry), the stream site and data the same */
    static const unsigned char stream_code[6] = {0x4c, 0x89, 0xf1, 0x4d, 0x89, 0xf8};
    const int show = rr_hook_entry(F_SELECTOR_SHOW, menu_music_show_stub, &menu_music_show_cont);
    const int change = rr_hook_entry(F_SELECTOR_CHANGE, menu_music_change_stub, &menu_music_change_cont);
    const int stream = rr_hook_bytes(STREAM_SITE, stream_code, menu_music_stream_stub, &menu_music_stream_back);
    printf("Menu music: selector %s, stream %s\n", show && change ? "on" : "FAILED", stream ? "on" : "FAILED");
    fflush(stdout);
}
