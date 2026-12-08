/* SPDX-License-Identifier: GPL-2.0-or-later
 * Custom Cups: saved Cups and their encoding in the private settings message (see
 * runtime_custom_cups.h; the game side is in runtime_online_mode.c). */
#include "runtime_custom_cups.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#ifdef _WIN32
#include <windows.h>
#endif

static int track_char(char c) {
    return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') ||
           c == '_' || c == '-' || c == '.' || c == '/';
}

int custom_cup_track_path(const char *track, char out[CUSTOM_CUP_PATH]) {
    if (!track || !*track) return 0;
    size_t length = strlen(track);
    for (size_t i = 0; i < length; ++i)
        if (!track_char(track[i])) return 0;
    if (track[0] == '/' || track[length - 1] == '/' || strstr(track, "..") || strstr(track, "//")) return 0;
    const int written = strchr(track, '/') ? snprintf(out, CUSTOM_CUP_PATH, "%s", track)
                                           : snprintf(out, CUSTOM_CUP_PATH, "octane/%s/%s", track, track);
    return written > 0 && written < CUSTOM_CUP_PATH;
}

/* octane/<id>/<id> as <id>; any other path as it is. */
static const char *short_track(const char *path, char *buffer, size_t size) {
    const char *id = !strncmp(path, "octane/", 7) ? path + 7 : NULL;
    const char *slash = id ? strchr(id, '/') : NULL;
    if (slash && !strchr(slash + 1, '/') && (size_t)(slash - id) == strlen(slash + 1) &&
        !strncmp(id, slash + 1, (size_t)(slash - id)) && (size_t)(slash - id) < size) {
        memcpy(buffer, id, (size_t)(slash - id));
        buffer[slash - id] = 0;
        return buffer;
    }
    return path;
}

void custom_cup_clean_name(const char *name, char out[CUSTOM_CUP_NAME + 1]) {
    size_t n = 0;
    for (const char *p = name ? name : ""; *p && n < CUSTOM_CUP_NAME; ++p) {
        const unsigned char c = (unsigned char)*p;
        if (c < 32 || c > 126 || c == '|') continue;
        if (c == ' ' && (n == 0 || out[n - 1] == ' ')) continue;
        out[n++] = (char)c;
    }
    while (n && out[n - 1] == ' ') --n;
    out[n] = 0;
}

/* Splits text at '|' into at most max fields (in place); the number of fields. */
static int split(char *text, char **fields, int max) {
    int count = 0;
    for (char *p = text;;) {
        if (count == max) return max + 1;
        fields[count++] = p;
        char *bar = strchr(p, '|');
        if (!bar) return count;
        *bar = 0;
        p = bar + 1;
    }
}

static char *trim(char *s) {
    while (*s == ' ' || *s == '\t') ++s;
    size_t n = strlen(s);
    while (n && (s[n - 1] == ' ' || s[n - 1] == '\t' || s[n - 1] == '\r' || s[n - 1] == '\n')) s[--n] = 0;
    return s;
}

static int fill(CustomCup *cup, char **fields) {
    CustomCup result;
    custom_cup_clean_name(fields[0], result.name);
    if (!result.name[0]) return 0;
    for (int i = 0; i < 4; ++i) {
        if (!custom_cup_track_path(trim(fields[i + 1]), result.tracks[i])) return 0;
        for (int j = 0; j < i; ++j)
            if (!strcmp(result.tracks[i], result.tracks[j])) return 0;
    }
    *cup = result;
    return 1;
}

int custom_cup_parse_line(const char *line, CustomCup *cup) {
    char text[CUSTOM_CUP_WIRE_MAX * 2];
    if (!line || strlen(line) >= sizeof text) return 0;
    strcpy(text, line);
    char *fields[5];
    if (split(trim(text), fields, 5) != 5) return 0;
    return fill(cup, fields);
}

size_t custom_cup_encode(const CustomCup *cup, char *out, size_t size) {
    char ids[4][CUSTOM_CUP_PATH];
    const char *tracks[4];
    for (int i = 0; i < 4; ++i) tracks[i] = short_track(cup->tracks[i], ids[i], sizeof ids[i]);
    const int written = snprintf(out, size, CUSTOM_CUP_WIRE_TAG "%s|%s|%s|%s|%s", cup->name,
                                 tracks[0], tracks[1], tracks[2], tracks[3]);
    return written > 0 && (size_t)written < size && (size_t)written < CUSTOM_CUP_WIRE_MAX ? (size_t)written : 0;
}

int custom_cup_decode(const char *wire, CustomCup *cup) {
    const size_t tag = sizeof CUSTOM_CUP_WIRE_TAG - 1;
    if (!wire || strncmp(wire, CUSTOM_CUP_WIRE_TAG, tag)) return 0;
    char text[CUSTOM_CUP_WIRE_MAX];
    if (strlen(wire + tag) >= sizeof text) return -1;
    strcpy(text, wire + tag);
    char *fields[5];
    if (split(text, fields, 5) != 5) return -1;
    return fill(cup, fields) ? 1 : -1;
}

int custom_cup_equal(const CustomCup *a, const CustomCup *b) {
    if (strcmp(a->name, b->name)) return 0;
    for (int i = 0; i < 4; ++i)
        if (strcmp(a->tracks[i], b->tracks[i])) return 0;
    return 1;
}

const char *runtime_custom_cups_path(void) {
    static char path[600];
    const char *config = getenv("BB_CONFIG");
    const char *slash = config ? strrchr(config, '/') : NULL, *backslash = config ? strrchr(config, '\\') : NULL;
    if (backslash > slash) slash = backslash;
    if (slash) snprintf(path, sizeof path, "%.*s/custom_cups.txt", (int)(slash - config), config);
    else snprintf(path, sizeof path, "custom_cups.txt");
    return path;
}

int runtime_custom_cups_load(CustomCup *cups, int max) {
    FILE *file = fopen(runtime_custom_cups_path(), "r");
    if (!file) return 0;
    char line[CUSTOM_CUP_WIRE_MAX * 2];
    int count = 0, skipped = 0;
    while (count < max && fgets(line, sizeof line, file)) {
        char *text = trim(line);
        if (!*text || *text == '#') continue;
        CustomCup cup;
        if (custom_cup_parse_line(text, &cup)) cups[count++] = cup;
        else ++skipped;
    }
    fclose(file);
    if (skipped)
        fprintf(stderr, "Custom Cups: %d line(s) of %s are not a name and four different tracks\n",
                skipped, runtime_custom_cups_path());
    return count;
}

static unsigned saved_generation = 1;
unsigned runtime_custom_cups_generation(void) { return __atomic_load_n(&saved_generation, __ATOMIC_ACQUIRE); }

int runtime_custom_cups_save(const CustomCup *cups, int count) {
    const char *path = runtime_custom_cups_path();
    char temporary[620];
    snprintf(temporary, sizeof temporary, "%s.tmp", path);
    FILE *file = fopen(temporary, "w");
    if (!file) return 0;
    fputs("# Custom Cups: name|track|track|track|track (SacredFire)\n", file);
    for (int i = 0; i < count; ++i)
        fprintf(file, "%s|%s|%s|%s|%s\n", cups[i].name, cups[i].tracks[0], cups[i].tracks[1],
                cups[i].tracks[2], cups[i].tracks[3]);
    if (fclose(file)) { remove(temporary); return 0; }
#ifdef _WIN32
    if (!MoveFileExA(temporary, path, MOVEFILE_REPLACE_EXISTING)) { remove(temporary); return 0; }
#else
    if (rename(temporary, path)) { remove(temporary); return 0; }
#endif
    __atomic_add_fetch(&saved_generation, 1, __ATOMIC_ACQ_REL);
    return 1;
}
