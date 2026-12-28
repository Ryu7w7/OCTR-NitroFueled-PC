/* cc -D_GNU_SOURCE -std=c11 -O2 -Wall -Wextra -Werror -Isrc tests/test_ranked_speed.c -o /tmp/test-ranked-speed
 * The Ranked speed rules (src/runtime_ranked_speed.c) run from the three places of the kart code, in an image with
 * both editions' layouts: off they do what the game did, on they give what their rules say. */
#include "../src/runtime_ranked_speed.c"
#include <assert.h>
#include <stdlib.h>

enum { IMAGE = 0xe94000, KART = 0x300 };

/* Runs the code at `at` as the game would reach it: the kart in r12 and r14, its archetype in r15 and rcx, the frame
 * in rbp, the speeds in xmm0-2. Returns xmm0 (of the speed place) or xmm6 (of the limit one), and the zero flag. */
typedef struct {
    void *at, *kart, *archetype, *frame, *rdi;
    float x0, x1, x2;
    unsigned char cl;
    float out0, out6;
    unsigned char zero;
} Call;

static void run(Call *c) {
    __asm__ volatile(
        "pushq %%rbp\n\tpushq %%rbx\n\tmovq %%rax, %%rbx\n\tsubq $0x108, %%rsp\n\t"
        "vmovss 40(%%rbx), %%xmm0\n\tvmovss 44(%%rbx), %%xmm1\n\tvmovss 48(%%rbx), %%xmm2\n\t"
        "movq 8(%%rbx), %%r12\n\tmovq %%r12, %%r14\n\tmovq 16(%%rbx), %%r15\n\tmovq 32(%%rbx), %%rdi\n\t"
        "movq 16(%%rbx), %%rcx\n\tcmpb $2, 52(%%rbx)\n\tje 1f\n\tmovzbl 52(%%rbx), %%ecx\n\t1:\n\t"
        "movq 24(%%rbx), %%rbp\n\tmovq (%%rbx), %%rax\n\tcall *%%rax\n\t"
        "sete 64(%%rbx)\n\tvmovss %%xmm0, 56(%%rbx)\n\tvmovss %%xmm6, 60(%%rbx)\n\t"
        "addq $0x108, %%rsp\n\tpopq %%rbx\n\tpopq %%rbp"
        : : "a"(c) : "rcx", "rdx", "rsi", "rdi", "r8", "r9", "r10", "r11", "r12", "r14", "r15", "memory", "cc",
          "xmm0", "xmm1", "xmm2", "xmm3", "xmm4", "xmm5", "xmm6");
}
_Static_assert(__builtin_offsetof(Call, x0) == 40 && __builtin_offsetof(Call, cl) == 52 &&
               __builtin_offsetof(Call, out0) == 56 && __builtin_offsetof(Call, zero) == 64, "the assembly's offsets");

static unsigned char kart[KART];
static float archetype[8], frame[64];
#define F(offset) (*(float *)(void *)(kart + (offset)))

static float speed_at(unsigned char *image, float speed, float top, int boosting) {
    frame[32 - 0x44 / 4] = speed, frame[32 - 0x40 / 4] = top;
    Call c = {image + SPEED_SITE, kart, archetype, frame + 32, NULL, speed, 0, top, (unsigned char)boosting, 0, 0, 0};
    run(&c);
    return c.out0;
}

static float limit_at(unsigned char *image, float speed, float boost, int *air) {
    Call c = {image + LIMIT_SITE, kart, archetype, frame + 32, NULL, speed, boost, 0, 2, 0, 0, 0};
    run(&c);
    *air = c.zero;
    return c.out6;
}

static void wall_at(unsigned char *image, unsigned char *wall, void *effect) {
    Call c = {wall, kart, archetype, frame + 32, effect, 0, 0, 0, 0, 0, 0, 0};
    (void)image;
    run(&c);
}

/* the rules, written again from what they say (no list of grounds: the kart is on a normal one) */
static float expected(float speed, float top, int boosting, unsigned char *marks) {
    const float slowed = F(0x190), boost = F(0x174), base = archetype[3] > 1000.0f ? archetype[3] : 3.4e38f;
    const int ground = kart[0x214] != 0;
    float most = slowed > 1.0f ? slowed : 1.0f;
    if (most > 1.04f && most < 1.2814f) most = 1.2814f;
    most *= base;
    if (slowed < 1.0f) *marks |= 4;
    if (ground) *marks &= (unsigned char)~2;
    if (!boosting && boost > 0) {
        const float lowest = speed < top ? speed : top;
        speed = lowest > speed - boost ? lowest : speed - boost;
    } else {
        if (!boosting && ground && speed <= most) *marks &= (unsigned char)~1;
        if (ground && slowed >= 1.0f && (boosting || speed <= most)) *marks &= (unsigned char)~4;
    }
    if ((!boosting && (*marks & 1)) || (*marks & 6)) speed = speed < most ? speed : most;
    return speed;
}

static float any(float low, float high) { return low + (high - low) * (float)rand() / (float)RAND_MAX; }
static int close_to(float a, float b) { return a == b || (a - b < 0.01f && b - a < 0.01f); }

static unsigned char *image_of(int wall_site) {
#ifdef _WIN32
    unsigned char *image = VirtualAlloc((void *)(uintptr_t)0x30000000000, IMAGE, MEM_RESERVE | MEM_COMMIT,
                                        PAGE_EXECUTE_READWRITE);
    assert(image);
#else
    unsigned char *image = mmap((void *)(uintptr_t)0x30000000000, IMAGE, PROT_READ | PROT_WRITE | PROT_EXEC,
                                MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
    assert(image != MAP_FAILED);
#endif
    memcpy(image + SPEED_SITE, speed_code, sizeof speed_code);
    image[SPEED_SITE + sizeof speed_code] = 0xc3;                  /* the game goes on: here, back to the test */
    memcpy(image + LIMIT_SITE, limit_code, sizeof limit_code);
    image[LIMIT_SITE + sizeof limit_code] = 0xc3;
    memcpy(image + wall_site, wall_code, sizeof wall_code);
    image[wall_site + sizeof wall_code] = 0xc3;
    memcpy(image + wall_site + WALL_CALLED, "\xff\x47\x10\xc3", 4);   /* inc dword [rdi+0x10]: it was called */
    return image;
}

static void edition(int wall_site) {
    unsigned char *image = image_of(wall_site);
    runtime_ranked_speed_set(1);                                   /* before it is ready: nothing */
    assert(runtime_ranked_speed_start(image, IMAGE));
    for (int i = 0; i < 400000; ++i) {
        const int on = i & 1;
        runtime_ranked_speed_set(on);
        memset(kart, 0, sizeof kart);
        archetype[3] = rand() % 10 ? any(2200, 2450) : 900.0f;
        F(0x190) = (float[]){1.0f, 1.0f, 0.65f, 0.7f, 1.02f, 1.2814f, 1.5f}[rand() % 7];
        F(0x174) = rand() % 2 ? any(0, 900) : 0.0f;
        kart[0x214] = (unsigned char)(rand() % 2);
        kart[0x28e] = (unsigned char)(rand() % 8);
        const unsigned char before = kart[0x28e];
        unsigned char marks = before;
        const float speed = any(0, 6000), top = any(2200, 3200);
        const int boosting = rand() % 2;
        const float want = on ? expected(speed, top, boosting, &marks) : speed;
        const float got = speed_at(image, speed, top, boosting);
        if (!close_to(got, want) || kart[0x28e] != marks) {
            printf("speed %f top %f boosting %d on %d: %f, wanted %f; marks %d -> %d, wanted %d\n", speed, top, boosting,
                   on, got, want, before, kart[0x28e], marks);
            abort();
        }
        int air;
        const float boost = any(0, 900);
        float most = F(0x190) > 1.0f ? F(0x190) : 1.0f, own = speed - boost;
        if (most > 1.04f && most < 1.2814f) most = 1.2814f;
        if (on && (kart[0x28e] & 7) && own > most * archetype[3]) own = most * archetype[3];
        assert(close_to(limit_at(image, speed, boost, &air), own));
        assert(air == !kart[0x214]);                               /* the test the game does next */
    }
    /* the wall: the kart whose boost it took is marked, only in Ranked, and the game's function still runs */
    unsigned char effect[0x80], owner[0x40];
    for (int on = 0; on < 2; ++on) {
        memset(effect, 0, sizeof effect), memset(owner, 0, sizeof owner), memset(kart, 0, sizeof kart);
        void *o = owner, *k = kart;
        memcpy(effect + 0x60, &o, 8), memcpy(owner + 0x28, &k, 8);
        runtime_ranked_speed_set(on);
        wall_at(image, image + wall_site, effect);
        assert(effect[0x10] == 1 && kart[0x28e] == on);
    }
    /* four Super Engine starts cut short: the speed they leave adds up off Ranked, and not in it */
    runtime_ranked_speed_set(1);
    memset(kart, 0, sizeof kart);
    archetype[3] = 2425.0f, F(0x190) = 1.0f, F(0x174) = 465.0f, kart[0x214] = 1;
    assert(close_to(speed_at(image, 2890.0f, 2425.0f, 0), 2425.0f));
    runtime_ranked_speed_set(0);
    assert(close_to(speed_at(image, 2890.0f, 2425.0f, 0), 2890.0f));
#ifdef _WIN32
    VirtualFree(image, 0, MEM_RELEASE);
#else
    munmap(image, IMAGE);
#endif
}

int main(void) {
    edition(WALL_SITE);
    edition(WALL_SITE_EU);
    unsigned char *image = image_of(WALL_SITE);                    /* a mod already changed one of the places */
    image[LIMIT_SITE] = 0xe9;
    unsigned char before[16];
    memcpy(before, image + SPEED_SITE, sizeof before);
    assert(!runtime_ranked_speed_start(image, IMAGE) && !memcmp(before, image + SPEED_SITE, sizeof before));
    runtime_ranked_speed_set(1);
    assert(!runtime_ranked_speed_start(image, 0x1000));
    puts("Ranked speed rules: OK");
    return 0;
}
