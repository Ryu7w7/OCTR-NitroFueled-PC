/* CTR's independent 32 KiB archive blocks. No disk cache or modified PAKs.
 * Loading screens are CPU-bound in the game's own LZMA decoder (its four job workers at ~90% for
 * the whole ~18 s load); liblzma decodes the same blocks about twice as fast. Linux and Windows
 * (there liblzma is linked statically from MSYS2's xz). */
#define _GNU_SOURCE
#include "runtime.h"
#ifdef _WIN32
#ifndef LZMA_API_STATIC
#define LZMA_API_STATIC
#endif
#include <windows.h>
#else
#include <sys/mman.h>
#include <sys/resource.h>
#include <sys/syscall.h>
#include <unistd.h>
#endif
#include <lzma.h>
#include <pthread.h>
#include <stdatomic.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

typedef int (ABI *Decode)(void *, void *, size_t *, const void *, size_t *, int *);
static Decode original_decode;
static const void *archive_return;
static atomic_ulong decoded_blocks, fallback_blocks, cached_blocks;

/* ---- decoded blocks kept in RAM -------------------------------------------------------------
 * A load decodes the same blocks again and again (the title screen between races, characters,
 * karts and the HUD of every race, a restarted track). Each decoded block is kept under a 128-bit
 * hash of its compressed bytes, its properties and its size; a later identical block is copied
 * (hashing 32 KiB costs a few microseconds, decoding it a few hundred). Oldest blocks go first
 * when the budget is full. BB_LZMA_CACHE_MB sets the budget (0: off); by default 256 MiB below 12 GB
 * of RAM, 768 MiB below 24 GB, else 1 GiB. */
typedef struct {
    uint64_t a, b;
    uint32_t size;
    int next;            /* next entry in the bucket, -1 */
    unsigned char *data; /* NULL: a free entry */
} CacheEntry;
static pthread_mutex_t cache_lock = PTHREAD_MUTEX_INITIALIZER;
static CacheEntry *cache_entries;
static int *cache_buckets, *cache_ring; /* ring: entries in the order they were added */
static int *cache_free, cache_free_count; /* entries not in use */
static int cache_capacity, cache_bucket_mask, cache_ring_head, cache_ring_count;
static uint64_t cache_budget, cache_bytes;
static atomic_ulong cache_evicted;

static uint64_t mix64(uint64_t x) {
    x ^= x >> 33; x *= 0xff51afd7ed558ccdull;
    x ^= x >> 33; x *= 0xc4ceb9fe1a85ec53ull;
    return x ^ (x >> 33);
}

/* Two independent 64-bit lanes over the bytes (8 at a time), seeded with the properties. */
static void block_hash(const unsigned char *p, size_t n, uint64_t seed, uint64_t *a, uint64_t *b) {
    uint64_t h1 = 0x9e3779b97f4a7c15ull ^ seed ^ n, h2 = 0xd6e8feb86659fd93ull ^ mix64(seed + n);
    size_t i = 0;
    for (; i + 8 <= n; i += 8) {
        uint64_t w;
        memcpy(&w, p + i, 8);
        h1 = (h1 ^ mix64(w)) * 0x9fb21c651e98df25ull;
        h2 = (h2 + w) * 0xbf58476d1ce4e5b9ull;
        h2 ^= h2 >> 31;
    }
    uint64_t tail = 0;
    memcpy(&tail, p + i, n - i);
    *a = mix64(h1 ^ tail ^ 0x2545f4914f6cdd1dull);
    *b = mix64(h2 + tail * 0x94d049bb133111ebull);
}

static uint64_t ram_bytes(void) {
#ifdef _WIN32
    MEMORYSTATUSEX m = {.dwLength = sizeof m};
    return GlobalMemoryStatusEx(&m) ? m.ullTotalPhys : 0;
#else
    const long pages = sysconf(_SC_PHYS_PAGES), page = sysconf(_SC_PAGESIZE);
    return pages > 0 && page > 0 ? (uint64_t)pages * (uint64_t)page : 0;
#endif
}

static void cache_init(void) {
    const char *setting = getenv("BB_LZMA_CACHE_MB");
    /* the game itself needs most of an 8 GB PC: less RAM, a smaller budget */
    const uint64_t ram_gb = ram_bytes() >> 30;
    uint64_t mb = setting && *setting ? strtoull(setting, NULL, 10)
                  : ram_gb >= 24 ? 1024 : ram_gb >= 12 ? 768 : ram_gb >= 6 ? 256 : 0;
    if (mb > 4096) mb = 4096;
    if (mb < 32) return; /* off (or too little RAM to spare) */
    cache_budget = mb << 20;
    /* blocks decode to at most 32 KiB; small ones are rare: room for 2 entries per 32 KiB */
    cache_capacity = (int)(cache_budget / (16u << 10));
    int buckets = 1;
    while (buckets < cache_capacity) buckets <<= 1;
    cache_entries = calloc((size_t)cache_capacity, sizeof *cache_entries);
    cache_buckets = malloc((size_t)buckets * sizeof *cache_buckets);
    cache_ring = malloc((size_t)cache_capacity * sizeof *cache_ring);
    cache_free = malloc((size_t)cache_capacity * sizeof *cache_free);
    if (!cache_entries || !cache_buckets || !cache_ring || !cache_free) {
        free(cache_entries); free(cache_buckets); free(cache_ring); free(cache_free);
        cache_entries = NULL; cache_budget = 0;
        return;
    }
    for (int i = 0; i < buckets; ++i) cache_buckets[i] = -1;
    for (int i = 0; i < cache_capacity; ++i) cache_free[i] = cache_capacity - 1 - i;
    cache_free_count = cache_capacity;
    cache_bucket_mask = buckets - 1;
    printf("Archive decoder: %llu MiB of RAM keep decoded blocks for the next loads (BB_LZMA_CACHE_MB)\n",
           (unsigned long long)mb);
}

/* Removes the oldest entry (cache_lock held). */
static void cache_evict_oldest(void) {
    const int e = cache_ring[cache_ring_head];
    cache_ring_head = (cache_ring_head + 1) % cache_capacity;
    --cache_ring_count;
    CacheEntry *entry = &cache_entries[e];
    int *link = &cache_buckets[entry->a & (uint64_t)cache_bucket_mask];
    while (*link != -1 && *link != e) link = &cache_entries[*link].next;
    if (*link == e) *link = entry->next;
    cache_bytes -= entry->size;
    free(entry->data);
    entry->data = NULL;
    cache_free[cache_free_count++] = e;
    atomic_fetch_add_explicit(&cache_evicted, 1, memory_order_relaxed);
}

/* The hash's seed: the decoder's properties (lc, lp, pb, dictionary) and the size that comes out. */
static uint64_t block_seed(const unsigned *properties, size_t size) {
    return ((uint64_t)properties[0] << 56) ^ ((uint64_t)properties[1] << 48) ^ ((uint64_t)properties[2] << 40) ^
           ((uint64_t)properties[3] << 8) ^ (uint64_t)size;
}

/* Copies a kept block into `out` (NULL: only whether it is there); 1 when it was there. */
static int cache_get(uint64_t a, uint64_t b, size_t size, void *out) {
    int found = 0;
    pthread_mutex_lock(&cache_lock);
    for (int e = cache_buckets[a & (uint64_t)cache_bucket_mask]; e != -1; e = cache_entries[e].next) {
        const CacheEntry *entry = &cache_entries[e];
        if (entry->a == a && entry->b == b && entry->size == size) {
            if (out) memcpy(out, entry->data, size);
            found = 1;
            break;
        }
    }
    pthread_mutex_unlock(&cache_lock);
    return found;
}

static void cache_put(uint64_t a, uint64_t b, const void *data, size_t size) {
    unsigned char *copy = malloc(size);
    if (!copy) return;
    memcpy(copy, data, size);
    pthread_mutex_lock(&cache_lock);
    for (int e = cache_buckets[a & (uint64_t)cache_bucket_mask]; e != -1; e = cache_entries[e].next) {
        if (cache_entries[e].a == a && cache_entries[e].b == b && cache_entries[e].size == size) {
            pthread_mutex_unlock(&cache_lock); /* another worker kept it meanwhile */
            free(copy);
            return;
        }
    }
    while (cache_ring_count > 0 && (cache_ring_count == cache_capacity || cache_bytes + size > cache_budget))
        cache_evict_oldest();
    if (!cache_free_count) {
        pthread_mutex_unlock(&cache_lock);
        free(copy);
        return;
    }
    const int e = cache_free[--cache_free_count];
    CacheEntry *entry = &cache_entries[e];
    entry->a = a; entry->b = b; entry->size = (uint32_t)size; entry->data = copy;
    int *bucket = &cache_buckets[a & (uint64_t)cache_bucket_mask];
    entry->next = *bucket;
    *bucket = e;
    cache_ring[(cache_ring_head + cache_ring_count) % cache_capacity] = e;
    ++cache_ring_count;
    cache_bytes += size;
    pthread_mutex_unlock(&cache_lock);
}

/* Exposed to the byte-for-byte decoder test; also rejects unsupported properties. */
int runtime_lzma_block(unsigned lc, unsigned lp, unsigned pb, unsigned dictionary,
                       const void *input, size_t input_size, void *output, size_t output_size) {
    if (lc > 8 || lp > 4 || pb > 4 || lc + lp > 4 || !input_size || input_size > 65536 ||
        !output_size || output_size > 32768) return 0;
    lzma_options_lzma options = {0};
    options.lc = lc; options.lp = lp; options.pb = pb;
    /* No previous block is referenced: a dictionary larger than the output is unnecessary. */
    if (dictionary > output_size) dictionary = (unsigned)output_size;
    options.dict_size = dictionary < 4096 ? 4096 : dictionary;
    options.ext_flags = LZMA_LZMA1EXT_ALLOW_EOPM;
    options.ext_size_low = (uint32_t)output_size;
    lzma_filter filters[] = {{LZMA_FILTER_LZMA1EXT, &options}, {LZMA_VLI_UNKNOWN, NULL}};
    size_t in_pos = 0, out_pos = 0;
    lzma_ret result = lzma_raw_buffer_decode(filters, NULL, input, &in_pos, input_size,
                                            output, &out_pos, output_size);
    return result == LZMA_OK && in_pos == input_size && out_pos == output_size;
}

static ABI __attribute__((noinline)) int decode_block(void *state, void *output, size_t *output_size,
                                       const void *input, size_t *input_size, int *status) {
    unsigned properties[4];
    memcpy(properties, state, sizeof(properties));
    /* Only this verified one-shot caller discards the decoder state immediately afterwards.
     * Streaming callers must retain the original stateful decoder. */
    if (__builtin_return_address(0) == archive_return) {
        uint64_t a = 0, b = 0;
        const int cached = cache_entries && *input_size <= 65536 && *output_size <= 32768;
        if (cached) {
            block_hash(input, *input_size, block_seed(properties, *output_size), &a, &b);
            if (cache_get(a, b, *output_size, output)) {
                *status = 4;
                atomic_fetch_add_explicit(&cached_blocks, 1, memory_order_relaxed);
                return 0;
            }
        }
        if (runtime_lzma_block(properties[0], properties[1], properties[2], properties[3],
                               input, *input_size, output, *output_size)) {
            *status = 4; /* MAYBE_FINISHED_WITHOUT_MARK; the archive caller checks sizes, not status. */
            if (atomic_fetch_add_explicit(&decoded_blocks, 1, memory_order_relaxed) == 0)
                puts("Archive decoder: first LZMA block decoded by liblzma (original PAK, no disk cache)");
            if (cached) cache_put(a, b, output, *output_size);
            return 0;
        }
    }
    atomic_fetch_add_explicit(&fallback_blocks, 1, memory_order_relaxed);
    return original_decode(state, output, output_size, input, input_size, status);
}

/* ---- decoding ahead -------------------------------------------------------------------------
 * A Warped race loads up to seven tracks one after another (runtime_crossworld.c), and the game's four job workers
 * decode for the whole load. The processor's other threads decode the next tracks' archives meanwhile, into the cache above:
 * the game finds those blocks done. Never more of them than the cache keeps, below normal priority, one read at a
 * time in big pieces (a hard disk). An archive that is not a plain one is left to the game. BB_LZMA_AHEAD=0: off. */
enum { AHEAD_FILES = 8, AHEAD_WORKERS = 6, AHEAD_READ = 4 << 20, AHEAD_SPARE = 65536 + 16 };
typedef struct { uint64_t at; uint32_t size; } AheadBlock;
static struct {
    pthread_mutex_t lock;
    pthread_cond_t wake;
    char *paths[AHEAD_FILES];
    int files, workers, current;             /* the file that the game is loading */
    unsigned race;                           /* another list of files: what is left of the one before is forgotten */
    int file, open_file;                     /* being decoded; the one that `blocks` is of, -1 */
    AheadBlock *blocks;
    int block_count, next_block;
    uint64_t sizes[AHEAD_FILES];             /* decoded */
    int version;
    FILE *in;
    unsigned long begun_decoded, begun_cached;
    struct timespec begun;
} ahead = {.lock = PTHREAD_MUTEX_INITIALIZER, .wake = PTHREAD_COND_INITIALIZER, .open_file = -1};
static atomic_ulong ahead_blocks;

static int ahead_seek(FILE *f, uint64_t at) {
#ifdef _WIN32
    return _fseeki64(f, (long long)at, SEEK_SET);
#else
    return fseeko(f, (off_t)at, SEEK_SET);
#endif
}

static uint32_t le32(const unsigned char *p) { uint32_t v; memcpy(&v, p, 4); return v; }

static int by_place(const void *a, const void *b) {
    const uint64_t x = ((const AheadBlock *)a)->at, y = ((const AheadBlock *)b)->at;
    return (x > y) - (x < y);
}

/* An archive's LZMA blocks in the order they are in it (the layout of scripts/archive_reader.py). 0: none to decode */
static int ahead_index(FILE *f, AheadBlock **blocks, int *count, int *version, uint64_t *decoded) {
    unsigned char head[56], *index = NULL;
    *blocks = NULL, *count = 0, *decoded = 0;
    if (fread(head, 1, sizeof head, f) != sizeof head || le32(head) != 0x1a414749) return 0;
    const uint64_t files = le32(head + 12), sector = le32(head + 16);
    const uint64_t tables[3] = {le32(head + 28), le32(head + 32), le32(head + 36)};        /* 4, 2 and 1 bytes each */
    const uint64_t length = files * 20 + tables[0] * 4 + tables[1] * 2 + tables[2];
    *version = (int)le32(head + 4);
    if (!files || files > 200000 || !sector || length > (64u << 20) || !(index = malloc((size_t)length)) ||
        fread(index, 1, (size_t)length, f) != length) { free(index); return 0; }
    const unsigned char *four = index + files * 20, *two = four + tables[0] * 4, *one = two + tables[1] * 2;
    size_t room = 0;
    for (int pass = 0; pass < 2; pass++) {
        size_t n = 0;
        for (uint64_t i = 0; i < files; i++) {
            const unsigned char *entry = index + files * 4 + i * 16;
            const uint64_t offset = le32(entry) | (uint64_t)(entry[4]) << 32;
            const uint32_t size = le32(entry + 8), how = le32(entry + 12), first = how & 0xfffffff;
            if (how == 0xffffffff || how >> 28 != 2 || !size) continue;
            const uint32_t many = (uint32_t)(((uint64_t)size + 32767) / 32768);
            const int kind = size <= 127 * sector ? 2 : size <= 32767 * sector ? 1 : 0;
            if ((uint64_t)first + many > tables[kind]) continue;
            for (uint32_t k = 0; k < many; k++) {
                uint32_t e;
                if (kind == 2) e = one[first + k];
                else if (kind == 1) { uint16_t v; memcpy(&v, two + 2 * (size_t)(first + k), 2); e = v; }
                else e = le32(four + 4 * (size_t)(first + k));
                const int shift = kind == 2 ? 7 : kind == 1 ? 15 : 31;
                if (!(e >> shift)) continue;                         /* kept as it is */
                if (pass) {
                    (*blocks)[n].at = offset + (uint64_t)(e & ((1u << shift) - 1)) * sector;
                    (*blocks)[n].size = k + 1 < many ? 32768 : size - k * 32768;
                    *decoded += (*blocks)[n].size;
                }
                n++;
            }
        }
        room = n;
        if (!room || (!pass && !(*blocks = malloc(room * sizeof **blocks)))) break;
    }
    free(index);
    if (!room || !*blocks) return 0;
    qsort(*blocks, room, sizeof **blocks, by_place);
    *count = (int)room;
    return 1;
}

/* One block as it is in an archive: its length, 5 bytes of properties, the data. 1: decoded now, and kept */
static int ahead_block(const unsigned char *p, size_t there, int version, uint32_t size, unsigned char *out) {
    const size_t prefix = version >= 13 ? 4 : 2;
    if (there < prefix + 5) return 0;
    size_t length = 0;
    memcpy(&length, p, prefix);
    p += prefix;
    if (!length || length > 65536 || there < prefix + 5 + length || p[0] >= 225) return 0;
    unsigned dictionary = le32(p + 1);
    if (dictionary < 4096) dictionary = 4096;                        /* what the game's decoder keeps in its state */
    const unsigned properties[4] = {p[0] % 9u, p[0] / 9u % 5u, p[0] / 45u, dictionary};
    uint64_t a, b;
    block_hash(p + 5, length, block_seed(properties, size), &a, &b);
    if (cache_get(a, b, size, NULL)) return 0;
    if (!runtime_lzma_block(properties[0], properties[1], properties[2], properties[3], p + 5, length, out, size)) return 0;
    cache_put(a, b, out, size);
    atomic_fetch_add_explicit(&ahead_blocks, 1, memory_order_relaxed);
    return 1;
}

/* The next blocks to decode (ahead.lock held): 0 when there is nothing for now */
static int ahead_take(int *first, int *last) {
    for (; ahead.file < ahead.files; ahead.file++) {
        const int f = ahead.file;
        if (f < ahead.current || !f) continue;                       /* the game is past it, or began with it */
        if (ahead.open_file != f) {
            if (ahead.in) fclose(ahead.in);
            free(ahead.blocks);
            ahead.blocks = NULL, ahead.block_count = ahead.next_block = 0, ahead.open_file = f;
            ahead.in = fopen(ahead.paths[f], "rb");
            if (!ahead.in || !ahead_index(ahead.in, &ahead.blocks, &ahead.block_count, &ahead.version, &ahead.sizes[f])) continue;
        }
        if (ahead.next_block >= ahead.block_count) continue;
        uint64_t kept = 0;
        for (int i = ahead.current; i <= f; i++) kept += ahead.sizes[i] ? ahead.sizes[i] : i < f ? 300u << 20 : 0;
        if (f > ahead.current + 1 && kept > cache_budget / 4 * 3) return 0;     /* they would push out what is still to be used */
        *first = *last = ahead.next_block;
        const uint64_t from = ahead.blocks[*first].at;
        while (*last < ahead.block_count && ahead.blocks[*last].at - from < AHEAD_READ) ++*last;
        ahead.next_block = *last;
        return 1;
    }
    return 0;
}

static void *ahead_work(void *unused) {
    (void)unused;
#ifdef _WIN32
    SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_BELOW_NORMAL);
#elif defined(__linux__)
    setpriority(PRIO_PROCESS, (id_t)syscall(SYS_gettid), 5);
#endif
    unsigned char *in = malloc(AHEAD_READ + AHEAD_SPARE), *out = malloc(32768);
    AheadBlock *mine = malloc((AHEAD_READ / 512) * sizeof *mine);
    pthread_mutex_lock(&ahead.lock);
    while (in && out && mine) {
        int first, last;
        if (!ahead_take(&first, &last)) { pthread_cond_wait(&ahead.wake, &ahead.lock); continue; }
        const unsigned race = ahead.race;
        const int file = ahead.file, version = ahead.version;
        int n = last - first;
        if (n > AHEAD_READ / 512) n = AHEAD_READ / 512;
        memcpy(mine, ahead.blocks + first, (size_t)n * sizeof *mine);
        /* read with the lock held: one at a time, and nobody closes the file meanwhile */
        const size_t got = ahead_seek(ahead.in, mine[0].at) ? 0 : fread(in, 1, AHEAD_READ + AHEAD_SPARE, ahead.in);
        pthread_mutex_unlock(&ahead.lock);
        for (int i = 0; i < n; i++) {
            const size_t at = (size_t)(mine[i].at - mine[0].at);
            if (at >= got) break;
            if (!(i & 15)) {
                pthread_mutex_lock(&ahead.lock);
                const int over = ahead.race != race || ahead.current > file;
                pthread_mutex_unlock(&ahead.lock);
                if (over) break;
            }
            ahead_block(in + at, got - at, version, mine[i].size, out);
        }
        pthread_mutex_lock(&ahead.lock);
    }
    pthread_mutex_unlock(&ahead.lock);
    free(in), free(out), free(mine);
    return NULL;
}

/* The archives that the game is about to load, in its order; the first one it loads by itself. `files` 0: forget them */
void runtime_lzma_ahead(const char *const *paths, int files) {
    const char *setting = getenv("BB_LZMA_AHEAD");
#ifdef _WIN32
    const long cpus = (long)GetActiveProcessorCount(ALL_PROCESSOR_GROUPS);
#else
    const long cpus = sysconf(_SC_NPROCESSORS_ONLN);
#endif
    /* the game's four workers and its main thread have theirs */
    const int wanted = cpus < 7 ? 0 : cpus - 5 > AHEAD_WORKERS ? AHEAD_WORKERS : (int)cpus - 5;
    if (!original_decode || !cache_entries || cache_budget < (512u << 20) || !wanted || (setting && setting[0] == '0')) return;
    pthread_mutex_lock(&ahead.lock);
    for (int i = 0; i < ahead.files; i++) free(ahead.paths[i]), ahead.paths[i] = NULL;
    if (ahead.in) fclose(ahead.in), ahead.in = NULL;
    free(ahead.blocks), ahead.blocks = NULL;
    memset(ahead.sizes, 0, sizeof ahead.sizes);
    ahead.block_count = ahead.next_block = ahead.file = ahead.current = ahead.files = 0, ahead.open_file = -1, ahead.race++;
    for (int i = 0; i < files && i < AHEAD_FILES; i++)
        if ((ahead.paths[ahead.files] = strdup(paths[i]))) ahead.files++;
    ahead.begun_decoded = atomic_load(&decoded_blocks), ahead.begun_cached = atomic_load(&cached_blocks);
    atomic_store(&ahead_blocks, 0);
    clock_gettime(CLOCK_MONOTONIC, &ahead.begun);
    while (ahead.files && ahead.workers < wanted) {
        pthread_t thread;
        if (pthread_create(&thread, NULL, ahead_work, NULL)) break;
        pthread_detach(thread);
        ahead.workers++;
    }
    pthread_cond_broadcast(&ahead.wake);
    pthread_mutex_unlock(&ahead.lock);
}

/* The game is loading number `file` of them now; past the last one: over */
void runtime_lzma_ahead_at(int file) {
    pthread_mutex_lock(&ahead.lock);
    const int over = ahead.files && file >= ahead.files && ahead.current < ahead.files;
    if (ahead.files && file > ahead.current) ahead.current = file, pthread_cond_broadcast(&ahead.wake);
    if (over) {
        struct timespec now;
        clock_gettime(CLOCK_MONOTONIC, &now);
        printf("Archive decoder: %d archives in %.1f s: %lu blocks decoded by the game's workers, %lu by %d more ahead of them, %lu found done\n",
               ahead.files, (double)(now.tv_sec - ahead.begun.tv_sec) + (double)(now.tv_nsec - ahead.begun.tv_nsec) * 1e-9,
               atomic_load(&decoded_blocks) - ahead.begun_decoded, atomic_load(&ahead_blocks), ahead.workers,
               atomic_load(&cached_blocks) - ahead.begun_cached);
        fflush(stdout);
    }
    pthread_mutex_unlock(&ahead.lock);
}

static void absolute_jump(unsigned char *where, const void *target) {
    /* RIP-indirect jump preserves every argument and general register. */
    memcpy(where, "\xff\x25\0\0\0\0", 6);
    memcpy(where + 6, &target, 8);
}

static void expand_decode_workers(unsigned char *image, size_t size, long cpus, size_t shift) {
    const size_t WORKERS = 0x14e6548 - shift;
    static const unsigned char signature[] = {
        0xbe,0xc0,0x03,0x00,0x00,0xba,0x64,0x00,0x00,0x00,
        0x48,0x89,0xdf,0xe8,0x56,0x0b,0x0a,0x00
    };
    /* Extra concurrent loads increase pressure on the game's fixed GlobalChunk pool (#155).
     * Keep four by default; six workers require an explicit experimental opt-in. */
    const char *workers = getenv("BB_LZMA_WORKERS");
    if (!workers || strcmp(workers, "6") || cpus < 8 || size < WORKERS + sizeof(signature) ||
        memcmp(image + WORKERS, signature, sizeof(signature))) return;
    uint32_t mask = 0xfc0; /* Worker bits 6..11; preserve the main/gameplay workers. */
    memcpy(image + WORKERS + 1, &mask, sizeof(mask));
    puts("Archive decoder: six existing streaming workers enabled (originally four)");
}

void runtime_lzma_patch(unsigned char *image, size_t size) {
    const char *setting = getenv("BB_NATIVE_LZMA");
    if (setting && !strcmp(setting, "0")) return;
    enum { PREFIX = 17 };
    static const unsigned char prefix[PREFIX] = {
        0x55,0x48,0x89,0xe5,0x41,0x57,0x41,0x56,0x41,0x55,0x41,0x54,0x53,0x48,0x83,0xec,0x78
    };
    static const unsigned char call[] = {0xe8,0x01,0x08,0x09,0x00,0x48,0x8b,0xb5,0x58,0xff,0xff,0xff};
    static const unsigned char setup[] = {0x83,0xf9,0x02,0x0f,0x85,0x4f,0x01,0x00,0x00};
    /* Fail closed on other games/builds. Verified CTR 01.21 LZMA call and ABI: USA (CUSA13795)
     * at these addresses, EU (CUSA14876) with the same code 0x10 earlier. */
    static const size_t shifts[] = {0, 0x10};
    size_t ENTRY = 0, CALL = 0, shift = 0;
    int found = 0;
    for (size_t i = 0; !found && i < sizeof(shifts) / sizeof(shifts[0]); i++) {
        shift = shifts[i];
        ENTRY = 0x1584ed0 - shift;
        CALL = 0x14f46ca - shift;
        found = size >= ENTRY + PREFIX && size >= CALL + sizeof(call) &&
                !memcmp(image + ENTRY, prefix, PREFIX) && !memcmp(image + CALL, call, sizeof(call)) &&
                !memcmp(image + 0x14f4630 - shift, setup, sizeof(setup));
    }
    if (original_decode || !found) return;
#ifdef _WIN32
    unsigned char *trampoline = VirtualAlloc(NULL, 4096, MEM_COMMIT | MEM_RESERVE, PAGE_READWRITE);
    if (!trampoline) return;
#else
    unsigned char *trampoline = mmap(NULL, 4096, PROT_READ | PROT_WRITE,
                                    MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
    if (trampoline == MAP_FAILED) return;
#endif
    /* The copied prologue contains no RIP-relative instructions. */
    memcpy(trampoline, prefix, PREFIX);
    absolute_jump(trampoline + PREFIX, image + ENTRY + PREFIX);
#ifdef _WIN32
    DWORD old;
    if (!VirtualProtect(trampoline, 4096, PAGE_EXECUTE_READ, &old)) {
        VirtualFree(trampoline, 0, MEM_RELEASE);
        return;
    }
    FlushInstructionCache(GetCurrentProcess(), trampoline, 4096);
#else
    if (mprotect(trampoline, 4096, PROT_READ | PROT_EXEC)) { munmap(trampoline, 4096); return; }
#endif
    original_decode = (Decode)trampoline;
    archive_return = image + CALL + 5;
    absolute_jump(image + ENTRY, (void *)decode_block);
    cache_init();
#ifdef _WIN32
    expand_decode_workers(image, size, (long)GetActiveProcessorCount(ALL_PROCESSOR_GROUPS), shift);
#else
    expand_decode_workers(image, size, sysconf(_SC_NPROCESSORS_ONLN), shift);
#endif
    printf("Archive decoder: native liblzma enabled for CTR %s 1.21 (BB_NATIVE_LZMA=0 disables)\n",
           shift ? "EU" : "USA");
}

void runtime_lzma_report(void) {
    if (original_decode) printf("Archive decoder: %lu native blocks, %lu from the RAM cache (%lu dropped, "
        "%llu MiB kept), %lu original fallbacks\n",
        (unsigned long)atomic_load_explicit(&decoded_blocks, memory_order_relaxed),
        (unsigned long)atomic_load_explicit(&cached_blocks, memory_order_relaxed),
        (unsigned long)atomic_load_explicit(&cache_evicted, memory_order_relaxed),
        (unsigned long long)(cache_bytes >> 20),
        (unsigned long)atomic_load_explicit(&fallback_blocks, memory_order_relaxed));
}
