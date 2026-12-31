// SPDX-License-Identifier: GPL-2.0-or-later
#include "bbport_native_vk.h"
#include "bbport_live_graphics.h"
#include "bbport_settings.h"

#include <algorithm>
#include <array>
#include <atomic>
#include <bit>
#include <chrono>
#include <condition_variable>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <deque>
#include <filesystem>
#include <functional>
#include <memory>
#include <fstream>
#include <mutex>
#include <sstream>
#include <string>
#include <thread>
#include <type_traits>
#include <unordered_map>
#include <unordered_set>
#include <utility>
#include <vector>
#include <x86intrin.h>

#include "video_core/renderer_vulkan/vk_instance.h" // first: sets up the Vulkan headers

#include <vk_mem_alloc.h>

#include "bbport_hook.h"
#include "bbport_native_vk_buffer.h"
#include "bbport_native_vk_blit.h"
#include "bbport_native_vk_geometry.h"
#include "bbport_pm4_census.h"
#include "bbport_thread_cpu.h"
#include "bbport_native_vk_dlss.h"
#include "bbport_native_vk_gpu.h"
#include "bbport_native_vk_spirv.h"
#include "bbport_native_vk_texture.h"
#include "video_core/renderer_vulkan/vk_frame_capture.h"

#include "video_core/renderer_vulkan/bb_hud_scale.h"
#include "video_core/renderer_vulkan/vk_rasterizer.h"

#ifdef _WIN32
#include <windows.h>
#include "renderdoc_app.h" // lab: in-app RenderDoc captures (F11)
#else
#include <sys/uio.h>
#include <unistd.h>
#endif

namespace BbNativeVk {
namespace {
using u8 = std::uint8_t;
using u32 = std::uint32_t;
using u64 = std::uint64_t;
using s32 = std::int32_t;
namespace fs = std::filesystem;

/// CUSA13795 1.21, from docs/d3d11_engine_hooks_1.21.md (struct offsets as in the D3D11 port's
/// port/src/gfx/engine.h: unchanged between 1.00 and 1.21).
constexpr u64 DeviceGlobal = 0x2aebce0; // igPS4GraphicsDevice*
constexpr u64 DevContext = 0x5b0;       // igPS4GraphicsDevice -> igPS4GraphicsDeviceContext
constexpr u64 DevMissingTexture = 0x580; // the device's own T# for unset texture slots

// igPS4GraphicsDeviceContext
constexpr u64 CtxViewport = 0x0c, CtxScissorEnabled = 0x29, CtxScissor = 0x2c,
              CtxAlphaToMask = 0x100, CtxBlendControl = 0x104,
              CtxClipControl = 0x108, CtxPrimSetup = 0x10c, CtxDepthStencilControl = 0x110,
              CtxStencilControl = 0x114, CtxStencilOpControl = 0x118, CtxColorTargets = 0x130,
              CtxDepthTarget = 0x170, CtxRasterState = 0x190, CtxRtMask = 0x198,
              CtxPsSamplers = 0x1a0, CtxPsTextures = 0x220, CtxVsSamplers = 0x2a0,
              CtxVsTextures = 0x320, CtxVs = 0x5a8, CtxGs = 0x5b0, CtxPs = 0x5b8,
              CtxPrimType = 0x5c0, CtxIndexSize = 0x5c4, CtxVertexBuffers = 0x4a0,
              CtxVertexFormats = 0x520, CtxIndexBuffer = 0x5a0, CtxVbOffsets = 0x5d0,
              CtxVbStrides = 0x610;
constexpr std::size_t CtxBytes = CtxVbStrides + 16 * 4; // every field read above
// the parts of the engine objects the context points to that a draw reads: Gnm::RenderTarget up
// to its size at +0x4c, Gnm::DepthRenderTarget up to its size at +0x80, buffer resources
// {u32 size; u64 address at +8}
constexpr std::size_t ColorTargetBytes = 0x50, DepthTargetBytes = 0x84, BufferBytes = 16;
// shader resource (pool object): igPS4ShaderHeader at +0x18, Gnm shader struct at +0x30 (common
// word, then PGM_LO/PGM_HI at +8)
constexpr u64 ShHeader = 0x18, ShGnm = 0x30;
// igPS4ShaderHeader vectors (count at +0, data at +0x10): the VS input elements {usage, usage
// index, semantic}, and the constant buffers (data pointers, sizes, slots)
constexpr u64 HdrInputElements = 0x30, HdrCbMemory = 0x48, HdrCbSize = 0x60, HdrCbIndex = 0x78;

struct ViewportI {
    s32 x, y, w, h;
    float zmin, zmax;
};

struct ShaderInfo {
    u64 hash = 0; // FNV-1a 64 of the GCN program (the key in `shaders`)
    std::string name;
    std::string kind; // vs, ps, es (a VS feeding a GS), gs
    std::vector<std::pair<int, int>> textures; // slot, dims
    std::vector<std::pair<int, bool>> samplers; // slot, compare
    std::vector<int> cbuffers;
    std::vector<std::pair<int, int>> inputs; // semantic, size
    // the SPIR-V with its descriptors in the stage's set, and what it declares
    std::vector<u32> code;
    std::vector<Spirv::Binding> bindings;
    std::vector<u32> ubo_slots; // b# of its uniform buffers, ascending (dynamic offset order)
    u32 input_locations = 0;
    VkShaderModule module = VK_NULL_HANDLE;
    VkShaderModule no_blur_module = VK_NULL_HANDLE;
    std::unordered_map<u64, VkShaderModule> variants; // integer inputs: uint mask | sint mask << 32
    VkDescriptorSetLayout set_layout = VK_NULL_HANDLE;
    bool load_tried = false;
    bool load_queued = false; // capture thread only; one job per module
    std::atomic<bool> load_done{false}; // publishes reflection, module and layout together
    bool native = false; // a shader written for the PC (native/) in place of the translation
    bool reads_own_pixel = false; // a pixel shader sampling its targets' copies at its own pixel
};

/// Pixel shaders that sample copies of their own targets only at their own pixel (the reflection
/// blends' screen passes): with VK_EXT_attachment_feedback_loop_layout they read the target in
/// place and the copy is not made (ReadInPlace).
constexpr const char* OwnPixelPasses[] = {"ReflectionBlend_1c2a0b3d_ps", "ReflectionBlend_d76f31c6_ps"};

/// A Vulkan image standing in for an engine render or depth target (or a texture copy's
/// destination), keyed by its GPU address. Same size as the engine's for now.
struct Target {
    Gpu::Image img; // image, attachment view, format, size, tracked layout
    VmaAllocation allocation = nullptr;
    VkImageView view = VK_NULL_HANDLE;       // sampled: color, or the depth aspect
    VkImageView view_array = VK_NULL_HANDLE; // sampled as a one-slice 2D array
    u32 comp_swap = 0; // CB_COLOR_INFO.COMP_SWAP: channel order the engine writes in
    u64 bytes = 0;
    u32 native_w = 0, native_h = 0;
    float scale = 1.0f;
    // the game wrote or freed the target's memory (a video decoded where a menu target was): the
    // texture there is read from memory until the GPU draws to the target again
    std::atomic<bool> written_over{false};
};

/// The target at `base` if its image holds what is there (not written over by the game).
Target* Current(u64 base);

/// What a draw binds at one texture slot.
struct Slot {
    Target* target = nullptr;
    const Tex::Texture* texture = nullptr;
};

/// One shader stage's textures, samplers and channel-order codes (the engine binds 16 slots of
/// each; kept small, as every draw packet holds three).
struct StageRes {
    Slot slots[16];
    VkSampler samplers[16]{};
    u16 view_swz[16]{}; // channel order each slot's view reads in (SwizzleCode; 0: the identity)
    u16 swz[16]{};      // ctr_swz: channel order left to gen 2 shaders (depth targets)
};

/// Buffer data of a draw: a fixed buffer (resident, imported), or bytes captured on the game's
/// thread (`data`, in the batch's arena) that go into the upload ring when the draw is recorded.
struct Ref {
    VkBuffer buffer = VK_NULL_HANDLE;
    u64 offset = 0;
    u8* data = nullptr;
    u64 size = 0, align = 16;
};

/// The vertex streams and attributes of a draw.
/// A non-owning callable reference (std::function allocated for the draw's capturing lambda).
template <typename R>
struct FnRef {
    void* obj;
    R (*call)(void*);
    template <typename F>
    FnRef(F&& f) : obj(const_cast<void*>(static_cast<const void*>(&f))),
                   call([](void* o) -> R { return (*static_cast<std::remove_reference_t<F>*>(o))(); }) {}
    R operator()() const {
        return call(obj);
    }
};

struct VertexInput {
    std::vector<vk::VertexInputBindingDescription2EXT> bindings;
    std::vector<vk::VertexInputAttributeDescription2EXT> attributes;
    Ref buffers[16]{}; // by stream slot
    u32 uint_mask = 0, sint_mask = 0;
    u32 vin[32]{}; // ctr_vin: per semantic, 1 = uscaled, 2 = sscaled (the shader converts)
    u64 key = 0;
    bool ok = true;
    bool copy = false; // streams that cannot be imported are copied (drawing)
    /// As constructed, keeping the vectors' memory (a draw used to allocate both every time)
    void Reset() {
        bindings.clear();
        attributes.clear();
        std::fill(std::begin(buffers), std::end(buffers), Ref{});
        uint_mask = sint_mask = 0;
        std::fill(std::begin(vin), std::end(vin), 0u);
        key = 0;
        ok = true;
        copy = false;
    }
};

/// b13 of every stage (the D3D11 port's InfoCB).
struct InfoCB {
    u32 swz[32];      // ctr_swz: texture channel order per slot
    u32 vin[32];      // ctr_vin: VS input conversion per semantic
    float scale[4];   // ctr_scale: x = 1 / scale of the bound render target, y = scale
    float tscale[32]; // ctr_tscale: scale of the texture bound per slot
    u32 pad[28];
};
static_assert(sizeof(InfoCB) == 512);

u64 image_base = 0;
bool enabled = false;
bool drawing = false; // stage 5 on (BB_VK_DRAW != 0) and the recorder is up
bool show = false;    // BB_VK_SHOW=1
bool live_patch_ready = false;
u32 live_height = 0, requested_height = 0;
u32 native_scene_w = 0, native_scene_h = 0;
bool native_gbuffer_open = false;
std::atomic<bool> alone{false}; // BB_VK_ALONE=1: shadPS4 draws nothing
// Vertex streams are copied at each draw (default): the game rewrites its vertex memory before
// our recorded frame runs on the GPU, so reading in place shows later data. BB_VK_VERTEX_COPY=0
// reads in place (imported) instead.
bool force_copy = true;
bool dynamic_vertex_input = false;
u64 ubo_align = 256;
u32 max_dynamic_ubos = 8; // maxDescriptorSetUniformBuffersDynamic
fs::path shader_root;
std::atomic<const Vulkan::Instance*> instance{nullptr};

std::mutex mutex; // draws can come from more than one game thread
std::unordered_map<u64, ShaderInfo> shaders;          // FNV-1a 64 of the GCN program
struct CachedProgram {
    ShaderInfo* info = nullptr; // nullptr: unknown
    u64 fingerprint = 0;        // ProgramFingerprint of the program when it was resolved
};
std::unordered_map<u64, CachedProgram> shader_by_code; // program address -> entry
std::unordered_set<u64> pipeline_keys;
std::unordered_map<u64, VkPipeline> pipelines;        // key -> pipeline (null: failed)
std::unordered_map<u64, VkPipelineLayout> pipeline_layouts;
VkDescriptorSetLayout empty_set_layout = VK_NULL_HANDLE;
std::unordered_map<u64, std::unique_ptr<Target>> targets; // GPU base address -> image

/// Lab BB_VK_LOG_COPIES=1: engine copies not done, and draws sampling their destinations.
bool LogCopies() {
    static const bool on = [] {
        const char* env = std::getenv("BB_VK_LOG_COPIES");
        return env && env[0] == '1';
    }();
    return on;
}
/// Seconds since the renderer started (log lines).
double Seconds() {
    static const auto start = std::chrono::steady_clock::now();
    return std::chrono::duration<double>(std::chrono::steady_clock::now() - start).count();
}
std::unordered_map<u64, u64> missed_copies; // destination base -> source base (LogCopies)

/// Display buffers the presenter asked for (BB_VK_SHOW): address -> our image, once submitted.
struct Shown {
    VkImage image = VK_NULL_HANDLE;
    vk::Format format = vk::Format::eUndefined;
    u32 width = 0, height = 0;
};
std::mutex display_mutex;
std::unordered_map<u64, Shown> shown;

std::atomic<u64> draws{0}, resolved{0}, missing_shader{0}, no_target{0}, no_context{0};
std::atomic<u64> wrong_stage{0}; // a program bound in a stage it is not for (stale context state)
std::atomic<u64> modules_made{0}, modules_failed{0}, unknown_programs{0};
std::atomic<u64> targets_made{0}, targets_remade{0}, targets_failed{0}, unusable_targets{0},
    targets_reclaimed{0}, targets_passed_over{0};
std::atomic<u64> target_bytes{0};
std::atomic<u64> texture_binds{0}, target_binds{0}, unset_textures{0}, texture_misses{0},
    bad_tsharps{0}, sampler_binds{0}, sampler_misses{0}, textures_not_ready{0};
std::atomic<u64> vb_binds{0}, vb_in_place{0}, vb_resident{0}, vb_copy_bytes{0}, ib_draws{0},
    ib_in_place{0}, ib_resident{0},
    ib_copy_bytes{0}, generated_index_draws{0}, missing_attributes{0}, unknown_vertex_formats{0},
    integer_attributes{0}, bad_vertex_buffers{0};
std::atomic<u64> drawn{0}, skipped_gs{0}, skipped_vertices{0}, skipped_pipeline{0},
    skipped_memory{0}, skipped_indices{0}, color_feedback{0}, depth_dropped{0}, depth_read_only{0},
    pipelines_failed{0}, variants_failed{0}, clears{0}, copies{0}, copies_skipped{0},
    submits_seen{0}, depth_copies{0}, draw_copies{0};
// copies not done, by reason
enum CopySkip { SkipMip, SkipSource, SkipSame, SkipDest, SkipFormat, SkipCount };
std::atomic<u64> copy_skips[SkipCount]{};
constexpr const char* CopySkipNames[SkipCount] = {"mip level", "source not ours", "same image",
                                                  "unknown destination", "format size"};
// CPU time in the hooks (ns), frames the presenter asked for
std::atomic<u64> draw_ns{0}, clear_ns{0}, copy_ns{0}, submit_ns{0}, frames_asked{0};
// the capture thread's time, and the game's waits for it (submissions, copies, a full queue)
std::atomic<u64> capture_ns{0}, capture_wait_ns{0};
std::atomic<u64> copies_replaced{0}; // engine copies not run (BB_VK_ALONE=1)
// lab: clears and copies the engine still ran itself (its compute shaders, in shadPS4), per report
std::atomic<u64> clears_to_engine{0}, copies_to_engine{0};

/// Nanoseconds per time stamp counter tick (measured once against steady_clock).
double TscNs() {
    static const double ns = [] {
        const auto t0 = std::chrono::steady_clock::now();
        const u64 c0 = __rdtsc();
        std::this_thread::sleep_for(std::chrono::milliseconds(20));
        const u64 c1 = __rdtsc();
        const auto t1 = std::chrono::steady_clock::now();
        return double(std::chrono::duration_cast<std::chrono::nanoseconds>(t1 - t0).count()) /
               double(std::max<u64>(1, c1 - c0));
    }();
    return ns;
}

/// Adds the time since construction to a counter (ns).
struct Timer {
    std::atomic<u64>& out;
    u64 start = __rdtsc();
    explicit Timer(std::atomic<u64>& o) : out(o) {}
    ~Timer() {
        out.fetch_add(u64(double(__rdtsc() - start) * TscNs()), std::memory_order_relaxed);
    }
};
/// What the open command buffer has bound (Gpu::StateEpoch): a draw sets only what changed.
struct Bound {
    u64 epoch = 0;
    VkPipeline pipeline = VK_NULL_HANDLE;
    vk::Viewport viewport{};
    vk::Rect2D scissor{};
    float bias[2]{};
    u32 stencil_ref = ~0u;
    u64 vertex_key = 0;
    VkBuffer vb[16]{};
    u64 vb_offset[16]{};
    VkBuffer ib = VK_NULL_HANDLE;
    u64 ib_offset = 0;
    vk::IndexType ib_type{};
    /// Forgets everything when the command buffer or its state changed under us.
    void Sync() {
        if (epoch != Gpu::StateEpoch()) {
            *this = Bound{};
            epoch = Gpu::StateEpoch();
        }
    }
};
Bound bound;
std::atomic<u64> state_skips{0}; // dynamic state and bindings left as they were

/// CPU time of a draw by section: each call adds the time since the previous one to section i.
// capture thread: resolve .. packet; recorder: ring .. record
enum DrawSection { SecResolve, SecTextures, SecVertices, SecPipeline, SecConstants, SecIndices,
                   SecPacket, SecRing, SecPass, SecSets, SecRecord, SecCount };
constexpr const char* DrawSectionNames[SecCount] = {
    "resolve", "textures", "vertices", "pipeline", "constants", "indices", "packet",
    "| ring copies", "pass", "sets", "record"};
std::atomic<u64> section_ns[SecCount]{};
struct Lap {
    u64 t = __rdtsc(); // section_ns counts ticks (the report converts: TscNs)
    void Start() {
        t = __rdtsc();
    }
    void operator()(DrawSection i) {
        const u64 now = __rdtsc();
        section_ns[i].fetch_add(now - t, std::memory_order_relaxed);
        t = now;
    }
};
thread_local Lap lap;
std::unordered_set<u64> vertex_layouts; // distinct attribute/binding layouts
std::unordered_set<u32> logged_prims;
std::unordered_set<u64> good_tsharps; // T# addresses checked readable once

/// Reads guest memory without faulting on a bad pointer (only for things not seen before).
bool Read(u64 address, void* out, std::size_t size) {
    if (address < 0x10000) {
        return false;
    }
#ifdef _WIN32
    SIZE_T done = 0;
    return ReadProcessMemory(GetCurrentProcess(), reinterpret_cast<const void*>(address), out, size,
                             &done) &&
           done == size;
#else
    iovec local{out, size}, remote{reinterpret_cast<void*>(address), size};
    return process_vm_readv(getpid(), &local, 1, &remote, 1, 0) == ssize_t(size);
#endif
}

/// Plain reads of the engine's context, which the engine probe found readable at every draw.
template <class T>
T R(u64 address) {
    T v;
    std::memcpy(&v, reinterpret_cast<const void*>(address), sizeof(T));
    return v;
}
u64 Q(u64 address) {
    return address ? R<u64>(address) : 0;
}

u64 Fnv(const u8* p, std::size_t n, u64 h = 0xcbf29ce484222325ull) {
    for (std::size_t i = 0; i < n; ++i) {
        h = (h ^ p[i]) * 0x100000001b3ull;
    }
    return h;
}

template <class T>
void Mix(u64& h, const T& v) {
    h = Fnv(reinterpret_cast<const u8*>(&v), sizeof(T), h);
}

/// shaders.idx (tools/gcn2hlsl.py): S <hash> <name> <kind>, then T/M/B/I lines for that shader.
bool LoadIndex() {
    std::ifstream f(shader_root / "hlsl" / "shaders.idx");
    if (!f) {
        return false;
    }
    std::string line;
    ShaderInfo* cur = nullptr;
    while (std::getline(f, line)) {
        std::istringstream is(line);
        char tag = 0;
        is >> tag;
        if (tag == 'S') {
            std::string hash, name, kind;
            is >> hash >> name >> kind;
            const u64 key = std::stoull(hash, nullptr, 16);
            if (shaders.count(key)) {
                cur = nullptr; // the same program listed under another effect
                continue;
            }
            cur = &shaders[key];
            cur->hash = key;
            cur->name = name;
            cur->kind = kind;
            for (const char* p : OwnPixelPasses) {
                cur->reads_own_pixel = cur->reads_own_pixel || name == p;
            }
        } else if (cur && tag == 'T') {
            int slot = 0, dims = 0;
            is >> slot >> dims;
            cur->textures.push_back({slot, dims});
        } else if (cur && tag == 'M') {
            int slot = 0;
            std::string k;
            is >> slot >> k;
            cur->samplers.push_back({slot, k == "cmp"});
        } else if (cur && tag == 'B') {
            int slot = 0;
            is >> slot;
            cur->cbuffers.push_back(slot);
        } else if (cur && tag == 'I') {
            int sem = 0, size = 0;
            is >> sem >> size;
            cur->inputs.push_back({sem, size});
        }
    }
    return !shaders.empty();
}

/// Descriptor set of a stage: VS (and ES) 0, PS 1, GS 2.
u32 StageSet(const ShaderInfo& s) {
    return s.kind == "ps" ? 1 : s.kind == "gs" ? 2 : 0;
}

vk::ShaderStageFlagBits StageBit(const ShaderInfo& s) {
    return s.kind == "ps"   ? vk::ShaderStageFlagBits::eFragment
           : s.kind == "gs" ? vk::ShaderStageFlagBits::eGeometry
                            : vk::ShaderStageFlagBits::eVertex;
}

vk::DescriptorType DescriptorType(Spirv::Kind k) {
    switch (k) {
    case Spirv::Kind::UniformBuffer:
        return vk::DescriptorType::eUniformBufferDynamic; // offsets given when bound (StageSet)
    case Spirv::Kind::StorageBuffer:
        return vk::DescriptorType::eStorageBuffer;
    case Spirv::Kind::SampledImage:
        return vk::DescriptorType::eSampledImage;
    case Spirv::Kind::StorageImage:
        return vk::DescriptorType::eStorageImage;
    case Spirv::Kind::Sampler:
        return vk::DescriptorType::eSampler;
    case Spirv::Kind::UniformTexelBuffer:
        return vk::DescriptorType::eUniformTexelBuffer;
    default:
        return vk::DescriptorType::eStorageTexelBuffer;
    }
}

VkShaderModule MakeModule(const Vulkan::Instance& inst, const std::vector<u32>& code) {
    auto [result, module] = inst.GetDevice().createShaderModule(
        {.codeSize = code.size() * 4, .pCode = code.data()});
    return result == vk::Result::eSuccess ? VkShaderModule(module) : VK_NULL_HANDLE;
}

/// The OrbShdr hash of the GCN program gcn/<name>.bin (shadPS4's pgm_hash, which OCTR's shader
/// changes name programs by); 0 when there is none.
u64 GuestProgramHash(const std::string& name) {
    std::ifstream f(shader_root / "gcn" / (name + ".bin"), std::ios::binary);
    const std::string bytes((std::istreambuf_iterator<char>(f)), std::istreambuf_iterator<char>());
    const std::size_t at = bytes.find("OrbShdr");
    if (at == std::string::npos || at + 24 > bytes.size()) {
        return 0;
    }
    u64 hash = 0;
    std::memcpy(&hash, bytes.data() + at + 16, sizeof(hash));
    return hash;
}

/// spirv/<name>.spv as a VkShaderModule on the presenter's device (once per shader), its
/// descriptors moved to the stage's set, and the stage's descriptor set layout.
void LoadModule(ShaderInfo& s) {
    const Vulkan::Instance* inst = instance.load();
    if (s.load_tried || !inst) {
        return;
    }
    s.load_tried = true;
    struct Publish {
        ShaderInfo& shader;
        ~Publish() { shader.load_done.store(true, std::memory_order_release); }
    } publish{s};
    // lab: a first draw with a new shader cost the capture thread 23-30 ms ("resolve") on a new
    // track; slow loads are logged by part (file, SPIR-V preparation, driver)
    using LoadClock = std::chrono::steady_clock;
    struct SlowLoadLog {
        const ShaderInfo& s;
        LoadClock::time_point start = LoadClock::now(), read{}, prepared{};
        static double Ms(LoadClock::time_point a, LoadClock::time_point b) {
            return std::chrono::duration<double, std::milli>(b - a).count();
        }
        ~SlowLoadLog() {
            static std::atomic<int> told{0};
            const auto end = LoadClock::now();
            const double all = Ms(start, end);
            if (all >= 3.0 && told.fetch_add(1, std::memory_order_relaxed) < 200) {
                const auto r = read == LoadClock::time_point{} ? end : read;
                const auto p = prepared == LoadClock::time_point{} ? end : prepared;
                std::printf("Native Vulkan: shader %s loaded in %.1f ms (file %.1f, preparation "
                            "%.1f, driver %.1f)\n",
                            s.name.c_str(), all, Ms(start, r), Ms(r, p), Ms(p, end));
            }
        }
    } slow_load{s};
    // a shader written for the PC in place of the translation, where there is one
    // (BB_VK_NATIVE_SHADERS=0: the translations; BB_VK_NATIVE_SKIP=Name,...: the translations of
    // the shaders whose names start with one of these)
    static const bool native_shaders = [] {
        const char* env = std::getenv("BB_VK_NATIVE_SHADERS");
        return !(env && env[0] == '0');
    }();
    static const std::vector<std::string> native_skip = [] {
        std::vector<std::string> names;
        const char* env = std::getenv("BB_VK_NATIVE_SKIP");
        for (std::string rest = env ? env : ""; !rest.empty();) {
            const std::size_t comma = rest.find(',');
            if (comma) {
                names.push_back(rest.substr(0, comma));
            }
            rest = comma == std::string::npos ? "" : rest.substr(comma + 1);
        }
        return names;
    }();
    const bool skipped = std::any_of(native_skip.begin(), native_skip.end(),
                                     [&](const std::string& n) { return s.name.rfind(n, 0) == 0; });
    fs::path path = shader_root / "native" / (s.name + ".spv");
    std::error_code ec;
    s.native = native_shaders && !skipped && fs::exists(path, ec);
    if (s.native) {
        std::printf("Native Vulkan: %s: the PC shader in place of the translation\n", s.name.c_str());
    } else {
        path = shader_root / "spirv" / (s.name + ".spv");
    }
    s.code = Spirv::ReadFile(path);
    slow_load.read = LoadClock::now();
    if (s.code.empty() ||
        !Spirv::Prepare(s.code, StageSet(s), &s.bindings, &s.input_locations)) {
        modules_failed.fetch_add(1, std::memory_order_relaxed);
        std::printf("Native Vulkan: %s.spv missing or damaged\n", s.name.c_str());
        return;
    }
    // OCTR's shader changes, as shadPS4's pipeline cache makes them (bb_hud_scale.h): the HUD of
    // the 21:9 and 32:9 layouts (BB_HUD_SCALE) and no motion blur (BB_NO_MOTION_BLUR); they name
    // the guest program by its OrbShdr hash, which the dumped GCN program carries
    if (!s.native && (!BbHud::Entries().empty() || BbBlur::Enabled())) {
        if (const u64 pgm = GuestProgramHash(s.name)) {
            if (auto changed = BbHud::ForModule(pgm, 0, s.code, false)) {
                s.code = std::move(*changed);
            }
        }
    }
    slow_load.prepared = LoadClock::now();
    s.module = MakeModule(*inst, s.code);
    if (!s.native) {
        const u64 pgm = GuestProgramHash(s.name);
        if (std::find(std::begin(BbBlur::Shaders), std::end(BbBlur::Shaders), pgm) != std::end(BbBlur::Shaders)) {
            if (auto code = BbBlur::Unblur(s.code)) s.no_blur_module = MakeModule(*inst, *code);
        }
    }
    if (!s.module) {
        modules_failed.fetch_add(1, std::memory_order_relaxed);
        std::printf("Native Vulkan: %s: vkCreateShaderModule failed\n", s.name.c_str());
        return;
    }
    std::vector<vk::DescriptorSetLayoutBinding> lb;
    for (const Spirv::Binding& b : s.bindings) {
        if (b.kind == Spirv::Kind::UniformBuffer) {
            for (u32 i = 0; i < b.count; ++i) {
                s.ubo_slots.push_back(b.binding + i);
            }
        }
        lb.push_back({.binding = b.binding,
                      .descriptorType = DescriptorType(b.kind),
                      .descriptorCount = b.count,
                      .stageFlags = StageBit(s)});
    }
    std::sort(s.ubo_slots.begin(), s.ubo_slots.end());
    auto [lr, layout] = inst->GetDevice().createDescriptorSetLayout(
        {.bindingCount = u32(lb.size()), .pBindings = lb.data()});
    s.set_layout = lr == vk::Result::eSuccess ? VkDescriptorSetLayout(layout) : VK_NULL_HANDLE;
    modules_made.fetch_add(1, std::memory_order_relaxed);
}

/// The VS module with the inputs at `uint_mask` / `sint_mask` taking integer data.
VkShaderModule Variant(ShaderInfo& s, u32 uint_mask, u32 sint_mask) {
    uint_mask &= s.input_locations;
    sint_mask &= s.input_locations;
    if (!(uint_mask | sint_mask)) {
        return s.module;
    }
    const u64 key = uint_mask | u64(sint_mask) << 32;
    if (const auto it = s.variants.find(key); it != s.variants.end()) {
        return it->second;
    }
    std::vector<u32> code = s.code;
    VkShaderModule m = VK_NULL_HANDLE;
    if (Spirv::IntegerInputs(code, uint_mask, sint_mask)) {
        m = MakeModule(*instance.load(), code);
    }
    if (!m) {
        variants_failed.fetch_add(1, std::memory_order_relaxed);
        std::printf("Native Vulkan: %s: no module for integer inputs %x/%x\n", s.name.c_str(),
                    uint_mask, sint_mask);
    }
    return s.variants[key] = m;
}

/// Which program is at `code` now: the shader hash of its OrbShdr footer (the program's second
/// dword is the distance to it), else a hash of its first bytes; with its size.
u64 ProgramFingerprint(u64 code, u32 size) {
    if (size >= 8 && R<u32>(code) == 0xBEEB03FFu) {
        const u64 footer = code + (u64(R<u32>(code + 4)) + 1) * 8;
        if (footer + 24 <= code + size + 64 && std::memcmp(reinterpret_cast<const void*>(footer), "OrbShdr", 7) == 0) {
            return R<u64>(footer + 16) ^ (u64(size) << 40);
        }
    }
    return Fnv(reinterpret_cast<const u8*>(code), std::min<u32>(size, 64)) ^ (u64(size) << 40);
}

std::atomic<u64> programs_replaced{0}; // a cached address held another program by now

/// The translated shader for a bound engine shader (cached by program address, checked against
/// the program there: the game unloads shader packages and loads others at the same addresses
/// when it changes screens, and a stale entry gave the track select's preview video draw the
/// title screen's shader, a "program in the wrong stage", so it was left out).
ShaderInfo* Resolve(u64 handle, const char* stage) {
    if (!handle) {
        return nullptr;
    }
    const u64 gnm = Q(handle + ShGnm);
    if (!gnm) {
        return nullptr;
    }
    const u32 size = R<u32>(gnm) & 0x7fffff;
    const u64 code = (u64(R<u32>(gnm + 8)) << 8) | (u64(R<u32>(gnm + 12)) << 40);
    const u64 fingerprint = size ? ProgramFingerprint(code, size) : 0;
    if (const auto it = shader_by_code.find(code); it != shader_by_code.end()) {
        if (it->second.fingerprint == fingerprint) {
            return it->second.info;
        }
        if (programs_replaced.fetch_add(1, std::memory_order_relaxed) < 40) {
            std::printf("Native Vulkan: another %s program at %llx now (%s before): resolved again\n",
                        stage, (unsigned long long)code,
                        it->second.info ? it->second.info->name.c_str() : "none");
        }
    }
    ShaderInfo* info = nullptr;
    std::vector<u8> bytes(size);
    if (size && Read(code, bytes.data(), size)) {
        const u64 hash = Fnv(bytes.data(), size);
        if (const auto f = shaders.find(hash); f != shaders.end()) {
            info = &f->second;
        } else {
            unknown_programs.fetch_add(1, std::memory_order_relaxed);
            std::printf("Native Vulkan: no translation for the %s program at %llx (%u bytes, hash "
                        "%016llx)\n",
                        stage, (unsigned long long)code, size, (unsigned long long)hash);
        }
    } else {
        unknown_programs.fetch_add(1, std::memory_order_relaxed);
        std::printf("Native Vulkan: %s program at %llx (%u bytes) is not readable\n", stage,
                    (unsigned long long)code, size);
    }
    shader_by_code[code] = CachedProgram{info, fingerprint};
    return info;
}

/// CB_COLOR_INFO FORMAT (GCN data format) and NUMBER_TYPE (0 unorm, 1 snorm, 4 uint, 5 sint,
/// 6 srgb, 7 float) -> Vulkan, as the D3D11 port's ColorTargetFormat (port/src/gfx/formats.cpp).
vk::Format ColorFormat(u32 info) {
    using F = vk::Format;
    const u32 fmt = (info >> 2) & 0x1f, num = (info >> 8) & 7;
    const bool sn = num == 1, ui = num == 4, si = num == 5, fl = num == 7;
    switch (fmt) {
    case 1: // 8
        return sn ? F::eR8Snorm : ui ? F::eR8Uint : si ? F::eR8Sint : F::eR8Unorm;
    case 2: // 16
        return fl ? F::eR16Sfloat : sn ? F::eR16Snorm : ui ? F::eR16Uint : si ? F::eR16Sint
                                                                          : F::eR16Unorm;
    case 3: // 8_8
        return sn ? F::eR8G8Snorm : ui ? F::eR8G8Uint : F::eR8G8Unorm;
    case 4: // 32
        return fl ? F::eR32Sfloat : si ? F::eR32Sint : F::eR32Uint;
    case 5: // 16_16
        return fl ? F::eR16G16Sfloat : sn ? F::eR16G16Snorm : ui ? F::eR16G16Uint : F::eR16G16Unorm;
    case 6: // 10_11_11
    case 7: // 11_11_10
        return F::eB10G11R11UfloatPack32;
    case 8: // 10_10_10_2
    case 9: // 2_10_10_10
        return ui ? F::eA2B10G10R10UintPack32 : F::eA2B10G10R10UnormPack32;
    case 10: // 8_8_8_8
        return num == 6 ? F::eR8G8B8A8Srgb : sn ? F::eR8G8B8A8Snorm : ui ? F::eR8G8B8A8Uint
                                                                    : F::eR8G8B8A8Unorm;
    case 11: // 32_32
        return fl ? F::eR32G32Sfloat : F::eR32G32Uint;
    case 12: // 16_16_16_16
        return fl ? F::eR16G16B16A16Sfloat : sn ? F::eR16G16B16A16Snorm
               : ui ? F::eR16G16B16A16Uint : F::eR16G16B16A16Unorm;
    case 14: // 32_32_32_32
        return fl ? F::eR32G32B32A32Sfloat : F::eR32G32B32A32Uint;
    case 16: // 5_6_5
        return F::eR5G6B5UnormPack16;
    default:
        return F::eUndefined;
    }
}

u32 FormatBytes(vk::Format f) {
    using F = vk::Format;
    switch (f) {
    case F::eR8Unorm:
    case F::eR8Snorm:
    case F::eR8Uint:
    case F::eR8Sint:
        return 1;
    case F::eR16Sfloat:
    case F::eR16Snorm:
    case F::eR16Uint:
    case F::eR16Sint:
    case F::eR16Unorm:
    case F::eR8G8Snorm:
    case F::eR8G8Uint:
    case F::eR8G8Unorm:
    case F::eR5G6B5UnormPack16:
    case F::eD16Unorm:
        return 2;
    case F::eR32G32Sfloat:
    case F::eR32G32Uint:
    case F::eR16G16B16A16Sfloat:
    case F::eR16G16B16A16Snorm:
    case F::eR16G16B16A16Uint:
    case F::eR16G16B16A16Unorm:
    case F::eD32SfloatS8Uint:
        return 8;
    case F::eR32G32B32A32Sfloat:
    case F::eR32G32B32A32Uint:
        return 16;
    default:
        return 4;
    }
}

/// Integer color formats cannot blend.
bool IntegerFormat(vk::Format f) {
    using F = vk::Format;
    switch (f) {
    case F::eR8Uint:
    case F::eR8Sint:
    case F::eR16Uint:
    case F::eR16Sint:
    case F::eR8G8Uint:
    case F::eR32Uint:
    case F::eR32Sint:
    case F::eR16G16Uint:
    case F::eA2B10G10R10UintPack32:
    case F::eR8G8B8A8Uint:
    case F::eR32G32Uint:
    case F::eR16G16B16A16Uint:
    case F::eR32G32B32A32Uint:
        return true;
    default:
        return false;
    }
}

// ------------------------------------------------------------------ the recording thread
// Three threads in a row. The game's thread keeps only what the engine may change as soon as the
// call returns: its context, the render target and buffer objects the context points to, and
// the shaders' constants (Capture). The capture thread turns those, in order, into batches
// (shaders, targets, textures, vertex layout, pipeline, and the vertex and index data, which
// stay put until the GPU has run the submission: each submission waits for it). The recorder
// thread records the batches: ring uploads, layouts, passes, descriptor sets, commands, submits.
// Gpu is only used there (and before it starts). BB_VK_CAPTURE_THREAD=0 captures on the game's
// thread, BB_VK_RECORD_THREAD=0 records there too.

/// Bump memory for the bytes a batch captures; its pointers stay valid until the batch is reset.
struct Arena {
    static constexpr std::size_t ChunkSize = 1 << 20;
    std::vector<std::pair<std::unique_ptr<u8[]>, std::size_t>> chunks; // memory, size
    std::size_t chunk = 0, used = 0;
    u8* Take(std::size_t n) {
        n = (n + 15) & ~std::size_t(15);
        while (chunk < chunks.size() && used + n > chunks[chunk].second) {
            ++chunk;
            used = 0;
        }
        if (chunk == chunks.size()) {
            const std::size_t size = std::max(n, ChunkSize);
            chunks.emplace_back(std::unique_ptr<u8[]>(new u8[size]), size);
            used = 0;
        }
        u8* p = chunks[chunk].first.get() + used;
        used += n;
        return p;
    }
    void Reset() {
        // large one-off chunks (a resident buffer's first upload) are not kept
        std::erase_if(chunks, [](const auto& c) { return c.second > ChunkSize; });
        if (chunks.size() > 4) {
            chunks.resize(4);
        }
        chunk = used = 0;
    }
};

/// A draw as captured: everything its recording needs, by value.
struct DrawPacket {
    // user-provided: a value-initialized packet is not zeroed whole first (6.4 KB a draw, ~9% of
    // the capture thread in the adventure hub); the members below keep their initializers, and
    // the vertex input arrays, filled by Draw up to their counts (vb whole), none
    DrawPacket() {}
    VkPipeline pipeline = VK_NULL_HANDLE;
    VkPipelineLayout layout = VK_NULL_HANDLE;
    const ShaderInfo* vs = nullptr;
    const ShaderInfo* ps = nullptr;
    const ShaderInfo* gs = nullptr;
    Ref cb[3][14];
    Gpu::Pass pass;
    const Target* depth_ro = nullptr;
    vk::Viewport viewport{};
    vk::Rect2D scissor{};
    float bias_units = 0.0f, bias_slope = 0.0f;
    u32 stencil_ref = 0;
    u64 vertex_key = 0;
    u32 binding_count = 0, attribute_count = 0;
    union {
        u8 no_init_ = 0;
        struct {
            StageRes res[3]; // vs, ps, gs: set by Draw (gs only with a geometry shader)
            vk::VertexInputBindingDescription2EXT bindings[17];
            vk::VertexInputAttributeDescription2EXT attributes[32];
            Ref vb[16];
        };
    };
    bool indexed = false;
    bool writes_depth = false; // depth or stencil written (else the attachment is only read)
    bool writes_z = false;     // depth values written (writes_depth without it: stencil only)
    const Target* twin = nullptr; // a depth copy's destination, sampled as the depth target instead
    const struct UpscaleJob* upscale = nullptr; // the display pass's first draw: DLSS first
    Ref ib;
    vk::IndexType ib_type = vk::IndexType::eUint32;
    u32 count = 0;
};

struct ClearPacket {
    Target* target = nullptr;
    bool color = false, depth = false, stencil = false;
    float c[4]{};
    float z = 0.0f;
    u32 s = 0;
};

/// A texture copy between our images, in logical texels counted from the top.
struct CopyPacket {
    Target* src = nullptr;
    Target* dst = nullptr;
    bool from_depth = false, same_format = false;
    u32 sx = 0, dx = 0, w = 0, h = 0, src_bytes = 0;
    u32 dst_w = 0, dst_h = 0;
    s32 s_top = 0, d_top = 0;
};

struct GeoUploadPacket {
    Ref data;
    VkBuffer dst = VK_NULL_HANDLE;
    u64 dst_offset = 0;
};

struct GeoFreePacket {
    VkBuffer buffer = VK_NULL_HANDLE;
    VmaAllocation allocation = nullptr;
};

/// A submission: the display buffers the presenter asked for go to General layout first.
struct SubmitPacket {
    std::vector<std::pair<u64, Target*>> shown;
};

enum class Op : u8 { Draw, Clear, Copy, GeoUpload, GeoFree, Retire, TexRetire, Submit };

struct Batch {
    std::vector<std::pair<Op, u32>> ops; // in order; the index into the op's own list
    std::vector<DrawPacket> draws;
    std::vector<ClearPacket> clears;
    std::vector<CopyPacket> copies;
    std::vector<GeoUploadPacket> geo_uploads;
    std::vector<GeoFreePacket> geo_frees;
    std::vector<Tex::Texture*> tex_retired;
    std::vector<std::unique_ptr<Target>> retired;
    std::vector<SubmitPacket> submits;
    Arena arena;
    u64 seq = 0; // which opening of the batch (its arena pointers repeat across openings)
    void Clear() {
        ops.clear();
        draws.clear();
        clears.clear();
        copies.clear();
        geo_uploads.clear();
        geo_frees.clear();
        tex_retired.clear();
        retired.clear();
        submits.clear();
        arena.Reset();
    }
};

constexpr std::size_t BatchCount = 16; // queued at most: the game waits beyond (~1000 draws)
constexpr std::size_t BatchOps = 64;   // operations a batch takes before it is handed over
std::array<Batch, BatchCount> batch_pool;
Batch* open_batch = nullptr; // the game's side, under `mutex`
bool record_thread = true;   // BB_VK_RECORD_THREAD=0: recorded on the game's thread
std::mutex queue_mutex;
std::condition_variable queue_cv, free_cv;
std::deque<Batch*> queued_batches, free_batches;
std::mutex gpu_mutex; // held while recording (Gpu is not thread safe; Report reads its times)
std::atomic<u64> submits_queued{0}, submits_recorded{0}, batch_waits{0};
std::mutex recorded_mutex;
std::condition_variable recorded_cv;
// the GPU timeline value once submission k (submits_recorded) is on the queue (BB_VK_OWN_SIGNALS)
constexpr u64 SubmitValueRing = 4096;
std::atomic<u64> submit_values[SubmitValueRing]{};
u64 batch_seq = 0;     // Batch::seq of the open batch (game side)
u64 recording_seq = 0; // Batch::seq of the batch being recorded (recorder side)

/// `b` takes the game's operations from now (holding `mutex`).
void OpenBatch(Batch* b) {
    open_batch = b;
    b->seq = ++batch_seq;
    const auto& settings = BbSettings::Get();
    const int res = settings.render_res >= 0 ? settings.render_res.load() : settings.startup_render_res;
    requested_height = settings.native_resolution_requested ?
        (res >= 0 ? BbSettings::RenderResHeights[res] : 1080) : 0;
    if (settings.temporal == BbSettings::TemporalDlss && settings.dlss_quality > 0) {
        constexpr float ratios[] = {1, 1, 2.0f/3, 0.58f, 0.5f, 1.0f/3};
        if (settings.startup_temporal != BbSettings::TemporalDlss ||
            settings.dlss_quality != settings.startup_dlss_quality || settings.native_resolution_requested) {
            const u64 device = image_base ? Q(image_base + DeviceGlobal) : 0;
            const u32 output = device ? R<u32>(device + 0x544) : 0;
            requested_height = BbLiveGraphics::Extent(output ? output : settings.dlss_output ? 2160 : 1080,
                                                       ratios[settings.dlss_quality.load()]);
        }
    } else if (settings.startup_temporal == BbSettings::TemporalDlss && settings.startup_dlss_quality > 0) {
        requested_height = res >= 0 ? BbSettings::RenderResHeights[res] : 1080;
    }
}

/// A draw, clear or submission as the game's thread hands it to the capture thread: the engine
/// context, with its pointers to the objects copied here pointing at the copies.
struct Capture {
    enum class Kind : u8 { Draw, Clear, Copy, Submit };
    Kind kind = Kind::Draw;
    u64 dev = 0;
    bool indexed = false;
    u32 count = 0;
    u64 index_addr = 0;
    u32 flags = 0, stencil = 0; // a clear's
    float color[4]{}, depth = 0.0f;
    bool has_color = false;
    u32 copy_src[8]{}, copy_dst[8]{}; // a copy's T#s and parameters
    s32 copy_p[8]{};
    u64 copy_key = 0;
    alignas(16) u8 ctx[CtxBytes];
    alignas(16) u8 color_targets[8][ColorTargetBytes];
    alignas(16) u8 depth_target[DepthTargetBytes];
    alignas(16) u8 buffers[16][BufferBytes]; // vertex buffer resources, by stream slot
    alignas(16) u8 index_buffer[BufferBytes];
    // the T#s of the vertex and pixel shaders' texture slots: the engine's texture objects are
    // rewritten in place (a Bink video points its planes at the next decoded frame)
    alignas(16) u32 tsharps[2][16][8];
    // the vertex, pixel and geometry shaders' constants
    struct Cb {
        u32 slot, size, offset;
    };
    Cb cbs[3][16];
    u32 cb_count[3]{};
    std::vector<u8> bytes;
    u32 used = 0;
};

constexpr std::size_t CaptureCount = 512; // handed over at most: the game waits beyond
std::array<Capture, CaptureCount> capture_pool;
std::atomic<bool> capture_thread{false}; // BB_VK_CAPTURE_THREAD=0: captured on the game's thread
std::mutex capture_mutex;
std::condition_variable capture_cv, capture_free_cv;
std::deque<Capture*> capture_queue, capture_free;
u64 captures_handed = 0;                  // under capture_mutex
int free_waiters = 0;                     // under capture_mutex: threads waiting for a free capture
std::atomic<u64> captures_done{0};        // the capture thread's count, in order
std::atomic<int> done_waiters{0};         // threads waiting on captures_done (WaitCaptured)
const Capture* capturing = nullptr;       // the capture being turned into a batch (under `mutex`)

void Flush();
// deferred copies (RunCopy)
bool defer_copies = true;
bool feedback_loops = false; // ReadInPlace (BB_VK_FEEDBACK=0: off), with the layout extension on
std::vector<const Gpu::Image*> stale_copies; // copy destinations a ReadInPlace left unmade
std::vector<CopyPacket> pending_copies; // recorder side; at most one per destination
std::atomic<u64> copies_dropped{0}, copies_swapped{0}, copies_in_place{0}, copies_twinned{0}, stale_reads{0};
void BeforeRead(const Gpu::Image* img);
void ReportTemporalInputs(double seconds);
struct DrawPacket;
struct Target;
void NativeTemporal(u64 ctx, DrawPacket& d, Target* const colors[8], Target* depth, u32 count);
void UpscaleForDisplay(DrawPacket& d);
void BeforeWrite(const Gpu::Image* img);
void BeforeStencilWrite(const Gpu::Image* img);
void ReadInPlace(DrawPacket& d);
void Covered(const Gpu::Image* img);
void FlushCopiesFrom(const Gpu::Image* img);
bool DropCopyInto(const Gpu::Image* img);
void StartRecorder();
u64 GeoSerial();
void GeoUpload(const void* src, u64 n, VkBuffer dst, u64 dst_offset);
void GeoFree(VkBuffer buffer, VmaAllocation allocation);
void TexRetire(Tex::Texture* texture);

/// Captured bytes for the ring.
Ref Stage(u64 size, u64 align) {
    Ref r;
    r.data = open_batch->arena.Take(size);
    r.size = size;
    r.align = align;
    return r;
}

template <class T>
T& Push(Op op, std::vector<T>& list) {
    open_batch->ops.push_back({op, u32(list.size())});
    return list.emplace_back();
}

/// After each whole operation (never between a draw's captured bytes and the draw).
void EndOp() {
    if (!record_thread || open_batch->ops.size() >= BatchOps) {
        Flush();
    }
}

// Image views destroyed since the descriptor set cache last looked (any thread): the cached sets
// naming them go before any set is looked up again (the driver may hand the handles out again).
std::mutex dead_views_mutex;
std::vector<VkImageView> dead_views;
std::atomic<bool> views_died{false};

void ViewsDestroyed(const std::vector<VkImageView>& views) {
    if (views.empty()) {
        return;
    }
    std::lock_guard lk(dead_views_mutex);
    dead_views.insert(dead_views.end(), views.begin(), views.end());
    views_died.store(true, std::memory_order_release);
}

// Sampled views in another channel order than the identity (a T#'s dst_sel, a target's component
// swap), per view they copy: made on first use, destroyed with that view.
struct SwizzledView {
    u32 code;
    VkImageView view;
};
std::mutex swizzle_mutex;
std::unordered_map<VkImageView, std::vector<SwizzledView>> swizzled_views;
std::atomic<u64> swizzled_made{0};

vk::ComponentSwizzle SwizzleOf(u32 c) {
    switch (c) {
    case 0:
        return vk::ComponentSwizzle::eZero;
    case 1:
        return vk::ComponentSwizzle::eOne;
    case 2:
        return vk::ComponentSwizzle::eR;
    case 3:
        return vk::ComponentSwizzle::eG;
    case 4:
        return vk::ComponentSwizzle::eB;
    default:
        return vk::ComponentSwizzle::eA;
    }
}

/// `base` (made from `like`) reading in channel order `code` (SwizzleCode). `base` itself when
/// such a view cannot be made.
VkImageView Swizzled(VkImageView base, vk::ImageViewCreateInfo like, u32 code) {
    std::lock_guard lk(swizzle_mutex);
    std::vector<SwizzledView>& list = swizzled_views[base];
    for (const SwizzledView& s : list) {
        if (s.code == code) {
            return s.view;
        }
    }
    like.components = vk::ComponentMapping{SwizzleOf(code & 7), SwizzleOf((code >> 3) & 7),
                                           SwizzleOf((code >> 6) & 7), SwizzleOf((code >> 9) & 7)};
    auto [r, view] = instance.load()->GetDevice().createImageView(like);
    if (r != vk::Result::eSuccess) {
        static std::atomic<int> logged{0};
        if (logged.fetch_add(1) < 5) {
            std::printf("Native Vulkan: view in channel order %o not made (%s)\n", code,
                        vk::to_string(r).c_str());
        }
        return base;
    }
    list.push_back({code, VkImageView(view)});
    swizzled_made.fetch_add(1, std::memory_order_relaxed);
    return list.back().view;
}

/// Takes the swizzled views of `bases` out of the cache, into `out` (swizzle_mutex held): they go
/// with the views they copy.
void TakeSwizzledLocked(const std::vector<VkImageView>& bases, std::vector<VkImageView>& out) {
    for (const VkImageView base : bases) {
        if (const auto it = swizzled_views.find(base); it != swizzled_views.end()) {
            for (const SwizzledView& s : it->second) {
                out.push_back(s.view);
            }
            swizzled_views.erase(it);
        }
    }
}

/// A target's sampled view (2D or one-slice array) in channel order `code`.
VkImageView TargetView(const Target& t, bool arrayed, u32 code) {
    const VkImageView base = arrayed ? t.view_array : t.view;
    if (!code || !base) {
        return base;
    }
    return Swizzled(base,
                    {.image = t.img.image,
                     .viewType = arrayed ? vk::ImageViewType::e2DArray : vk::ImageViewType::e2D,
                     .format = t.img.format,
                     .subresourceRange = {.aspectMask = vk::ImageAspectFlagBits::eColor,
                                          .baseMipLevel = 0,
                                          .levelCount = 1,
                                          .baseArrayLayer = 0,
                                          .layerCount = 1}},
                    code);
}

/// A texture's view (`view` or `view_array`, as Tex made them) in channel order `code`.
VkImageView TextureView(const Tex::Texture& t, bool arrayed, u32 code) {
    const VkImageView base = arrayed ? t.view_array : t.view;
    if (!code || !base) {
        return base;
    }
    const vk::ImageViewType type = base == t.view_array ? vk::ImageViewType::e2DArray
                                   : t.cube             ? vk::ImageViewType::eCube
                                                        : vk::ImageViewType::e2D;
    return Swizzled(base,
                    {.image = t.image,
                     .viewType = type,
                     .format = t.format,
                     .subresourceRange = {.aspectMask = vk::ImageAspectFlagBits::eColor,
                                          .baseMipLevel = t.first_level,
                                          .levelCount = t.levels - t.first_level,
                                          .baseArrayLayer = 0,
                                          .layerCount = t.slices}},
                    code);
}

void DestroyTarget(const Vulkan::Instance& inst, Target& t) {
    const vk::Device dev = inst.GetDevice();
    const VmaAllocator vma = inst.GetAllocator();
    const VkImage image = t.img.image;
    const VmaAllocation allocation = t.allocation;
    Tex::UnwatchTarget(&t.written_over); // usually done when it left `targets`
    std::vector<VkImageView> views{t.view};
    if (t.view_array) {
        views.push_back(t.view_array);
    }
    if (t.img.attach && t.img.attach != t.view) {
        views.push_back(t.img.attach);
    }
    {
        std::lock_guard lk(swizzle_mutex);
        std::vector<VkImageView> swizzled;
        TakeSwizzledLocked(views, swizzled);
        views.insert(views.end(), swizzled.begin(), swizzled.end());
    }
    ViewsDestroyed(views); // cached sets may hold them
    auto destroy = [dev, vma, image, allocation, views] {
        for (const VkImageView v : views) {
            if (v) {
                dev.destroyImageView(v);
            }
        }
        if (image) {
            vmaDestroyImage(vma, image, allocation);
        }
    };
    if (drawing) {
        Gpu::Defer(destroy); // the GPU may still use it
    } else {
        destroy();
    }
    target_bytes.fetch_sub(t.bytes, std::memory_order_relaxed);
    t.img = {};
    t.allocation = nullptr;
    t.view = t.view_array = VK_NULL_HANDLE;
    t.comp_swap = 0;
    t.bytes = 0;
}

/// The image for the target at `base`, made again when its size or format changes.
/// Whole depth -> color copies whose destination still holds what the depth target holds (the
/// capture thread): destination, depth target. A draw sampling the destination that writes
/// neither depth nor stencil samples the depth target instead (bound read-only), and the copy is
/// left unmade (the recorder's DropTwinCopy). Forgotten when either is written.
std::vector<std::pair<const Target*, Target*>> depth_twins;

void ForgetTwin(const Target* t) {
    std::erase_if(depth_twins, [t](const auto& e) { return e.first == t || e.second == t; });
}

Target* MakeTarget(u64 base, u32 w, u32 h, vk::Format format, bool depth, u32 comp_swap,
                   const char* what) {
    const Vulkan::Instance* inst = instance.load();
    if (!inst) {
        return nullptr;
    }
    const u32 native_w = w, native_h = h;
    float scale = 1.0f;
    const auto& settings = BbSettings::Get();
    if (settings.native_live_graphics && native_scene_w && native_scene_h) {
        scale = BbLiveGraphics::SceneScale(w, h, native_scene_h, live_height,
                    Vulkan::FrameCapture::IsDisplayBuffer(base), format == vk::Format::eD16Unorm,
                    native_scene_w);
        w = BbLiveGraphics::Extent(w, scale);
        h = BbLiveGraphics::Extent(h, scale);
    }
    if (format == vk::Format::eD16Unorm) {
        // shadow maps at shadow_quality's scale (half, the game's, double: the cascade atlas
        // 2048x8192 becomes 4096x16384), within the device's largest image. As for the scaled
        // scene targets, the game sees its own size: viewports and scissors follow the depth
        // target's scale, texel reads its own (InfoConstants tscale), copies theirs.
        const float wanted = BbSettings::ShadowScale();
        static const u32 largest =
            inst->GetPhysicalDevice().getProperties().limits.maxImageDimension2D;
        scale = std::min(wanted, float(largest) / float(std::max(w, h)));
        if (scale != 1.0f) {
            w = BbLiveGraphics::Extent(w, scale);
            h = BbLiveGraphics::Extent(h, scale);
        }
    }
    std::unique_ptr<Target>& slot = targets[base];
    if (slot && slot->img.width == w && slot->img.height == h && slot->img.format == format &&
        slot->native_w == native_w && slot->native_h == native_h && slot->scale == scale) {
        if (slot->written_over.load(std::memory_order_acquire)) { // drawn to again: ours again
            slot->written_over.store(false, std::memory_order_relaxed);
            Tex::WatchTarget(base, u64(native_w) * native_h * FormatBytes(format), &slot->written_over);
            if (targets_reclaimed.fetch_add(1, std::memory_order_relaxed) < 32) {
                std::printf("Native Vulkan: %s %llx %ux%u %s drawn to again after the game wrote "
                            "over it\n", what, (unsigned long long)base, w, h,
                            vk::to_string(format).c_str());
            }
        }
        return slot.get();
    }
    if (slot) {
        Tex::UnwatchTarget(&slot->written_over);
        ForgetTwin(slot.get());
        targets_remade.fetch_add(1, std::memory_order_relaxed);
        if (drawing) {
            // work queued before still draws to the old image: it goes after that work
            Push(Op::Retire, open_batch->retired) = std::move(slot);
        } else {
            DestroyTarget(*inst, *slot);
        }
    }
    slot = std::make_unique<Target>();
    Target& t = *slot;
    t.native_w = native_w;
    t.native_h = native_h;
    t.scale = scale;
    using U = vk::ImageUsageFlagBits;
    // only RGBA8 targets are viewed in another format (the presenter's sRGB-ness of the display
    // buffer); naming both formats keeps them compressible (AMD drops DCC on an image whose views
    // may take any format), and every other target is made immutable
    const bool rgba8 = format == vk::Format::eR8G8B8A8Unorm || format == vk::Format::eR8G8B8A8Srgb;
    static constexpr std::array<vk::Format, 2> rgba8_views{vk::Format::eR8G8B8A8Unorm,
                                                          vk::Format::eR8G8B8A8Srgb};
    const vk::ImageFormatListCreateInfo view_formats{.viewFormatCount = u32(rgba8_views.size()),
                                                     .pViewFormats = rgba8_views.data()};
    const vk::ImageCreateInfo ici{
        .pNext = rgba8 ? &view_formats : nullptr,
        .flags = rgba8 ? vk::ImageCreateFlags{vk::ImageCreateFlagBits::eMutableFormat} : vk::ImageCreateFlags{},
        .imageType = vk::ImageType::e2D,
        .format = format,
        .extent = {w, h, 1},
        .mipLevels = 1,
        .arrayLayers = 1,
        .samples = vk::SampleCountFlagBits::e1,
        .tiling = vk::ImageTiling::eOptimal,
        .usage = U::eSampled | U::eTransferDst | U::eTransferSrc |
                 (depth ? vk::ImageUsageFlags{U::eDepthStencilAttachment}
                        : vk::ImageUsageFlags{U::eColorAttachment}) |
                 // the formats the reflection blends read in place (ReadInPlace); targets trade
                 // images (SwapForClear), so any of them may be the one
                 (feedback_loops && (format == vk::Format::eR8G8B8A8Unorm ||
                                     format == vk::Format::eR8G8Unorm)
                      ? vk::ImageUsageFlags{U::eAttachmentFeedbackLoopEXT}
                      : vk::ImageUsageFlags{}),
        .sharingMode = vk::SharingMode::eExclusive,
        .initialLayout = vk::ImageLayout::eUndefined,
    };
    VmaAllocationCreateInfo aci{};
    aci.usage = VMA_MEMORY_USAGE_AUTO_PREFER_DEVICE;
    aci.flags = VMA_ALLOCATION_CREATE_DEDICATED_MEMORY_BIT;
    VkImage image = VK_NULL_HANDLE;
    VmaAllocation allocation = nullptr;
    const VkImageCreateInfo& raw = ici;
    const VkResult r =
        vmaCreateImage(inst->GetAllocator(), &raw, &aci, &image, &allocation, nullptr);
    if (r != VK_SUCCESS) {
        targets_failed.fetch_add(1, std::memory_order_relaxed);
        std::printf("Native Vulkan: %s %llx %ux%u %s: image not created (%s)\n", what,
                    (unsigned long long)base, w, h, vk::to_string(format).c_str(),
                    vk::to_string(vk::Result(r)).c_str());
        targets.erase(base);
        return nullptr;
    }
    const bool stencil = format == vk::Format::eD32SfloatS8Uint ||
                         format == vk::Format::eD24UnormS8Uint;
    auto view_of = [&](vk::ImageViewType type, vk::ImageAspectFlags aspects) {
        auto [vr, view] = inst->GetDevice().createImageView({
            .image = image,
            .viewType = type,
            .format = format,
            .subresourceRange = {.aspectMask = aspects,
                                 .baseMipLevel = 0,
                                 .levelCount = 1,
                                 .baseArrayLayer = 0,
                                 .layerCount = 1},
        });
        return vr == vk::Result::eSuccess ? VkImageView(view) : VK_NULL_HANDLE;
    };
    const vk::ImageAspectFlags sampled = depth ? vk::ImageAspectFlagBits::eDepth
                                               : vk::ImageAspectFlagBits::eColor;
    t.img.image = image;
    t.allocation = allocation;
    t.view = view_of(vk::ImageViewType::e2D, sampled);
    t.view_array = view_of(vk::ImageViewType::e2DArray, sampled);
    t.img.attach = stencil ? view_of(vk::ImageViewType::e2D, vk::ImageAspectFlagBits::eDepth |
                                                                  vk::ImageAspectFlagBits::eStencil)
                           : t.view;
    t.img.width = w;
    t.img.height = h;
    t.img.format = format;
    t.img.depth = depth;
    t.img.stencil = stencil;
    t.img.layout = vk::ImageLayout::eUndefined;
    t.comp_swap = comp_swap;
    t.bytes = u64(w) * h * FormatBytes(format);
    Tex::WatchTarget(base, u64(native_w) * native_h * FormatBytes(format), &t.written_over);
    target_bytes.fetch_add(t.bytes, std::memory_order_relaxed);
    targets_made.fetch_add(1, std::memory_order_relaxed);
    std::printf("Native Vulkan: %s %llx %ux%u %s swap %u%s\n", what, (unsigned long long)base, w, h,
                vk::to_string(format).c_str(), comp_swap, t.view && t.img.attach ? "" : " (no view)");
    return &t;
}

Target* Current(u64 base) {
    const auto it = targets.find(base);
    if (it == targets.end()) {
        return nullptr;
    }
    if (it->second->written_over.load(std::memory_order_acquire)) {
        if (targets_passed_over.fetch_add(1, std::memory_order_relaxed) < 32) {
            std::printf("Native Vulkan: target %llx %ux%u written over by the game: read from "
                        "memory\n", (unsigned long long)base, it->second->img.width,
                        it->second->img.height);
        }
        return nullptr;
    }
    return it->second.get();
}

/// Gnm::RenderTarget: registers from +0x10 (CB_COLOR_BASE, PITCH, SLICE, VIEW, INFO, ATTRIB),
/// width | height << 16 at +0x4c.
Target* ColorTarget(u64 handle) {
    const u64 base = u64(R<u32>(handle + 0x10)) << 8;
    const u32 info = R<u32>(handle + 0x20), wh = R<u32>(handle + 0x4c);
    const u32 w = wh & 0xffff, h = wh >> 16;
    const vk::Format format = ColorFormat(info);
    if (!base || !w || !h || format == vk::Format::eUndefined) {
        if (unusable_targets.fetch_add(1, std::memory_order_relaxed) < 8) {
            std::printf("Native Vulkan: unusable color target %llx: base %llx info %x size %ux%u\n",
                        (unsigned long long)handle, (unsigned long long)base, info, w, h);
        }
        return nullptr;
    }
    return MakeTarget(base, w, h, format, false, (info >> 11) & 3, "color target");
}

/// Gnm::DepthRenderTarget: +0x50 DB_Z_INFO, +0x54 DB_STENCIL_INFO, +0x58 DB_Z_READ_BASE,
/// width | height << 16 at +0x80. Z_16 without stencil is a shadow map (its depth bias is in
/// 16-bit units, so it stays 16-bit); everything else is 32-bit float depth with 8-bit stencil.
Target* DepthTarget(u64 handle) {
    const u64 base = u64(R<u32>(handle + 0x58)) << 8;
    const u32 wh = R<u32>(handle + 0x80);
    const u32 w = wh & 0xffff, h = wh >> 16;
    if (!base || !w || !h) {
        unusable_targets.fetch_add(1, std::memory_order_relaxed);
        return nullptr;
    }
    const bool no_stencil = (R<u32>(handle + 0x54) & 1) == 0;
    const bool z16 = (R<u32>(handle + 0x50) & 3) == 1 && no_stencil;
    vk::Format format = vk::Format::eD16Unorm;
    if (!z16) {
        // depth alone where the game declares no stencil (no stencil plane to clear, keep or
        // copy); a target already made with stencil keeps it rather than being remade
        const auto it = targets.find(base);
        const bool had_stencil = it != targets.end() && it->second && it->second->img.stencil &&
                                 it->second->native_w == w && it->second->native_h == h;
        const vk::Format want =
            no_stencil && !had_stencil ? vk::Format::eD32Sfloat : vk::Format::eD32SfloatS8Uint;
        const Vulkan::Instance* inst = instance.load();
        format = inst ? inst->GetSupportedFormat(want,
                                                 vk::FormatFeatureFlagBits2::eDepthStencilAttachment)
                      : want;
    }
    return MakeTarget(base, w, h, format, true, 0, "depth target");
}

/// A four-target G-buffer identifies the scene without assuming a display aspect ratio.
void ObserveScene(u64 ctx, bool clearing) {
    unsigned colors = 0;
    for (unsigned i = 0; i < 8; ++i) colors += Q(ctx + CtxColorTargets + i * 8) != 0;
    const u64 depth = Q(ctx + CtxDepthTarget);
    if (colors != 4 || !depth || !Q(ctx + CtxColorTargets) || !Q(ctx + CtxColorTargets + 24)) {
        native_gbuffer_open = false;
        return;
    }
    const u32 size = R<u32>(depth + 0x80);
    const u32 w = size & 0xffff, h = size >> 16;
    if (w < 640 || h < 360) return;
    native_scene_w = w;
    native_scene_h = h;
    if (clearing && !native_gbuffer_open) {
        live_height = requested_height; // All attachments switch together, before their clear.
        BbSettings::Get().native_scene_height = live_height ? live_height : h;
    }
    native_gbuffer_open = true;
}

/// Effective channel order the shader sees (the port's SwizzleCode): T# dst_sel applied to the
/// memory order of the data (render targets may have been written with a component swap).
/// Per component 0 = zero, 1 = one, 2..5 = logical x..w; 0 overall = identity.
u32 SwizzleCode(const u32* tsharp, const Target* target) {
    const Tex::Info t = Tex::Describe(tsharp);
    static constexpr u8 MemToLogical[4][4] = {{0, 1, 2, 3}, {2, 1, 0, 3}, {3, 2, 1, 0}, {3, 0, 1, 2}};
    u32 swap = 0;
    // one- and two-channel formats (8, 16, 32, 8_8, 16_16, 32_32) have no swap to undo
    if (target && t.dfmt != 1 && t.dfmt != 2 && t.dfmt != 4 && t.dfmt != 3 && t.dfmt != 5 &&
        t.dfmt != 11) {
        swap = target->comp_swap;
    }
    u32 code = 0;
    for (int c = 0; c < 4; ++c) {
        const u32 d = (t.dst_sel >> (3 * c)) & 7;
        const u32 v = d == 0 ? 0 : d == 1 ? 1 : d >= 4 ? 2 + MemToLogical[swap][d - 4] : 2 + c;
        code |= v << (3 * c);
    }
    return code == (2 | 3 << 3 | 4 << 6 | 5 << 9) ? 0 : code;
}

/// The textures and samplers a shader stage samples. Texture slots hold T# pointers (unset: the
/// device's missing texture); a T# whose image is a render target uses that target's image.
/// Sampler slots hold packed keys, expanded into an S# the way the engine's commit code does
/// (the D3D11 port's BindTextures).
void BindStage(bool vertex, const ShaderInfo& s, u64 ctx, u64 dev, StageRes& res) {
    const u64 tex_slots = ctx + (vertex ? CtxVsTextures : CtxPsTextures);
    for (const auto& [slot, dims] : s.textures) {
        if (slot >= 16) {
            continue;
        }
        u64 t = Q(tex_slots + slot * 8);
        if (!t) {
            t = dev + DevMissingTexture;
            unset_textures.fetch_add(1, std::memory_order_relaxed);
        }
        u32 tsharp[8];
        // a direct-mapped cache in front of the set (its lookup was ~6% of the capture thread in
        // the adventure hub)
        static std::array<u64, 65536> recent_good{}; // the hub binds thousands of T#s a frame
        u64& recent = recent_good[(t * 0x9E3779B97F4A7C15ull) >> 48];
        if (recent == t) {
            std::memcpy(tsharp, reinterpret_cast<const void*>(t), sizeof(tsharp));
        } else if (!good_tsharps.count(t)) {
            if (!Read(t, tsharp, sizeof(tsharp))) {
                bad_tsharps.fetch_add(1, std::memory_order_relaxed);
                continue;
            }
            good_tsharps.insert(t);
            recent = t;
        } else {
            std::memcpy(tsharp, reinterpret_cast<const void*>(t), sizeof(tsharp));
            recent = t;
        }
        texture_binds.fetch_add(1, std::memory_order_relaxed);
        Slot& out = res.slots[slot];
        if (Target* target = Current(Tex::TSharpBase(tsharp))) {
            target_binds.fetch_add(1, std::memory_order_relaxed);
            out.target = target;
            if (LogCopies()) {
                // lab: a T# that does not describe our image there (another size or format) means
                // the memory holds something else now (a video frame where a menu target was)
                const Tex::Info info = Tex::Describe(tsharp);
                if (info.width != target->img.width || info.height != target->img.height) {
                    static std::unordered_set<u64> logged_mismatch;
                    const u64 key = info.base ^ (u64(info.width) << 40) ^ (u64(info.height) << 20) ^
                                    std::hash<std::string>{}(s.name);
                    if (logged_mismatch.size() < 500 && logged_mismatch.insert(key).second) {
                        std::printf("Native Vulkan: [%.1f s] %s slot %u samples our image %llx (%ux%u %s) "
                                    "through a T# of %ux%u dfmt %u nfmt %u tiling %u\n",
                                    Seconds(), s.name.c_str(), slot, (unsigned long long)info.base,
                                    target->img.width, target->img.height,
                                    vk::to_string(target->img.format).c_str(), info.width, info.height,
                                    info.dfmt, info.nfmt, info.tiling);
                    }
                }
            }
            if (LogCopies() && !missed_copies.empty()) {
                const u64 base = Tex::TSharpBase(tsharp);
                if (const auto m = missed_copies.find(base); m != missed_copies.end()) {
                    static std::unordered_set<u64> logged;
                    const u64 key = base ^ std::hash<std::string>{}(s.name);
                    if (logged.size() < 500 && logged.insert(key).second) {
                        std::printf("Native Vulkan: [%.1f s] %s samples our image %llx (%ux%u), whose "
                                    "copy from %llx was not done: it shows what was drawn there before\n",
                                    Seconds(), s.name.c_str(), (unsigned long long)base,
                                    target->img.width, target->img.height,
                                    (unsigned long long)m->second);
                    }
                }
            }
        } else if (const Tex::Texture* tex = Tex::Get(tsharp)) {
            // bound even while its upload is on the way: the recorder waits a moment for it (StageSet)
            if (!tex->ready.load(std::memory_order_acquire)) {
                textures_not_ready.fetch_add(1, std::memory_order_relaxed);
            }
            out.texture = tex;
        } else {
            texture_misses.fetch_add(1, std::memory_order_relaxed);
            // lab: which texture was left without an image, the first time each one is
            static std::mutex miss_mutex;
            static std::unordered_set<u64> missed;
            const Tex::Info info = Tex::Describe(tsharp);
            std::lock_guard ml(miss_mutex);
            if (missed.size() < 80 && missed.insert(info.base).second) {
                std::printf("Native Vulkan: texture without an image: %llx %ux%u dfmt %u nfmt %u "
                            "levels %u (slot %u of %s)\n",
                            (unsigned long long)info.base, info.width, info.height, info.dfmt, info.nfmt,
                            info.last_level + 1, slot, s.name.c_str());
            }
        }
        // the channel order goes in the image view, as the PS4 sampler applies dst_sel for free
        // (selecting channels in the shader took 3-5x the original's instructions). A depth view
        // reads (D, 0, 0, 1) and the shaders read D from x: depth keeps its own view, and gen 2
        // shaders (which still select channels) its code
        const u32 code = SwizzleCode(tsharp, out.target);
        const bool depth = out.target && out.target->img.depth;
        res.view_swz[slot] = u16(depth ? 0 : code);
        res.swz[slot] = u16(depth ? code : 0);
        if (depth && code && (code & 7) != 2 && LogCopies()) {
            static std::atomic<int> logged{0};
            if (logged.fetch_add(1) < 20) {
                std::printf("Native Vulkan: %s slot %u samples a depth target in channel order %o "
                            "(read as D, 0, 0, 1)\n", s.name.c_str(), slot, code);
            }
        }
        // lab: BB_VK_LOG_SHADER=<part of a name>: every texture bound to that shader's draws, once
        // per (shader, slot, texture), to catch textures read in the wrong format or channel order
        static const char* log_shader = std::getenv("BB_VK_LOG_SHADER");
        const auto wanted = [&] { // comma-separated parts of names
            if (!log_shader || !*log_shader) {
                return false;
            }
            std::string list = log_shader;
            for (std::size_t at = 0; at <= list.size();) {
                const std::size_t end = std::min(list.find(',', at), list.size());
                if (end > at && s.name.find(list.substr(at, end - at)) != std::string::npos) {
                    return true;
                }
                at = end + 1;
            }
            return false;
        };
        if (wanted()) {
            static std::mutex log_mutex;
            static std::unordered_set<u64> logged;
            const Tex::Info info = Tex::Describe(tsharp);
            const u64 key = std::hash<std::string>{}(s.name) ^ (u64(slot) << 56) ^ info.base;
            std::lock_guard ll(log_mutex);
            if (s.name.rfind("Gui", 0) != 0 && logged.size() < 3000 && logged.insert(key).second) {
                std::printf("Native Vulkan: bind %s slot %u: %llx %ux%u dfmt %u nfmt %u dst_sel %03o "
                            "levels %u -> %s, vk format %s, swizzle code %o\n",
                            s.name.c_str(), slot, (unsigned long long)info.base, info.width, info.height,
                            info.dfmt, info.nfmt, info.dst_sel, info.last_level + 1,
                            out.target ? "render target" : out.texture ? "texture" : "NO IMAGE",
                            vk::to_string(info.format).c_str(), code);
            }
        }
    }
    const u64 sampler_slots = ctx + (vertex ? CtxVsSamplers : CtxPsSamplers);
    for (const auto& [slot, compare] : s.samplers) {
        if (slot >= 16) {
            continue;
        }
        const u32 k = u32(Q(sampler_slots + slot * 8));
        u32 ss[4] = {0, 0xfff000, 0x5000000, 0};
        if (k && vertex) {
            ss[0] = (k >> 8) & 0xfff;
            ss[2] = (k & 0xf) << 20 | 0x4000000 | (k & 0xc0) << 18;
        } else if (k) {
            ss[0] = (k >> 8) & 0x7fff;
            ss[2] = (k & 0x30) << 22 | (k & 0xc0) << 18 | (k & 0xf) << 20;
        }
        sampler_binds.fetch_add(1, std::memory_order_relaxed);
        // a depth target read through this slot (the translator pairs t# and s# by number)
        const bool depth = res.slots[slot].target && res.slots[slot].target->img.depth;
        res.samplers[slot] = Tex::Sampler(ss, compare, depth);
        if (!res.samplers[slot]) {
            sampler_misses.fetch_add(1, std::memory_order_relaxed);
        }
    }
}

/// Gnm vertex DataFormat (surface format | channel type << 8) -> Vulkan, as the D3D11 port's
/// VertexFormat: integer data (uint/sint, and uscaled/sscaled) is fetched raw, and the shaders
/// convert scaled data themselves (their conversion modes, b13). `sign`: 1 unsigned, 2 signed
/// integer data, 0 otherwise.
vk::Format VertexFormat(u32 df, int* sign) {
    using F = vk::Format;
    const u32 sf = df & 0xff, ch = (df >> 8) & 0xf; // 0 unorm 1 snorm 2 uscaled 3 sscaled 4 uint
                                                    // 5 sint 6 snorm_nz 7 float
    const bool u = ch == 2 || ch == 4, s = ch == 3 || ch == 5, sn = ch == 1 || ch == 6, fl = ch == 7;
    *sign = u ? 1 : s ? 2 : 0;
    switch (sf) {
    case 4: // 32
        return fl ? F::eR32Sfloat : u ? F::eR32Uint : s ? F::eR32Sint : F::eUndefined;
    case 11: // 32_32
        return fl ? F::eR32G32Sfloat : u ? F::eR32G32Uint : s ? F::eR32G32Sint : F::eUndefined;
    case 13: // 32_32_32
        return fl ? F::eR32G32B32Sfloat : u ? F::eR32G32B32Uint : s ? F::eR32G32B32Sint
                                                                    : F::eUndefined;
    case 14: // 32_32_32_32
        return fl ? F::eR32G32B32A32Sfloat : u ? F::eR32G32B32A32Uint : s ? F::eR32G32B32A32Sint
                                                                          : F::eUndefined;
    case 2: // 16
        return fl ? F::eR16Sfloat : u ? F::eR16Uint : s ? F::eR16Sint : sn ? F::eR16Snorm
                                                                           : F::eR16Unorm;
    case 5: // 16_16
        return fl ? F::eR16G16Sfloat : u ? F::eR16G16Uint : s ? F::eR16G16Sint
               : sn ? F::eR16G16Snorm : F::eR16G16Unorm;
    case 12: // 16_16_16_16
        return fl ? F::eR16G16B16A16Sfloat : u ? F::eR16G16B16A16Uint : s ? F::eR16G16B16A16Sint
               : sn ? F::eR16G16B16A16Snorm : F::eR16G16B16A16Unorm;
    case 1: // 8
        return u ? F::eR8Uint : s ? F::eR8Sint : sn ? F::eR8Snorm : F::eR8Unorm;
    case 3: // 8_8
        return u ? F::eR8G8Uint : s ? F::eR8G8Sint : sn ? F::eR8G8Snorm : F::eR8G8Unorm;
    case 10: // 8_8_8_8
        return u ? F::eR8G8B8A8Uint : s ? F::eR8G8B8A8Sint : sn ? F::eR8G8B8A8Snorm
                                                               : F::eR8G8B8A8Unorm;
    case 8: // 10_10_10_2
    case 9: // 2_10_10_10
        return u ? F::eA2B10G10R10UintPack32 : s ? F::eA2B10G10R10SintPack32
                                                 : F::eA2B10G10R10UnormPack32;
    case 6: // 10_11_11
    case 7: // 11_11_10
        *sign = 0;
        return F::eB10G11R11UfloatPack32;
    default:
        return F::eUndefined;
    }
}

/// Binding of the inputs no engine vertex element feeds: a null buffer (zeros), as the port's
/// zero buffer in slot 15.
constexpr u32 ZeroBinding = 15;

/// Vertex streams and attributes of a draw, as the D3D11 port's GetLayout: each VS input
/// semantic is matched (by usage and usage index from the shader header) to an element of the
/// engine's vertex formats, which gives its stream slot, offset and data format. The streams are
/// slices of imported guest memory, read in place.
/// `vertex_end`: one past the highest vertex the draw reads (made only when a stream is copied).
void FetchVertices(u64 ctx, u64 vsh, const ShaderInfo& vs, VertexInput& vi,
                   FnRef<u32> vertex_end) {
    const u64 hdr = Q(vsh + ShHeader);
    const s32 nin = hdr ? R<s32>(hdr + HdrInputElements) : 0;
    const u64 ins = hdr ? Q(hdr + HdrInputElements + 0x10) : 0;
    u64 key = 0xcbf29ce484222325ull;
    bool used[16]{};
    u32 locations = vs.input_locations;
    if (!locations) { // a module that did not load: the index's inputs
        for (const auto& [sem, size] : vs.inputs) {
            locations |= sem < 32 ? 1u << sem : 0;
        }
    }
    // the matching depends only on the shader and the engine's vertex formats, which do not
    // change: made once per pair (reading their guest memory for every input of every draw was
    // ~10% of the capture thread in the adventure hub)
    struct Attr {
        u8 sem = 0, binding = 0, sign = 0, vin = 0;
        bool missing = false;
        vk::Format format = vk::Format::eUndefined;
        u32 offset = 0;
    };
    struct Layout {
        u64 vsh = 0;
        u64 vf[15]{};
        u32 locations = 0, count = 0;
        Attr attrs[32];
    };
    thread_local std::array<Layout, 256> layouts;
    u64 vf[15];
    u64 h = vsh ^ (u64(locations) << 32);
    for (int slot = 0; slot < 15; ++slot) {
        vf[slot] = Q(ctx + CtxVertexFormats + slot * 8);
        h = (h ^ vf[slot]) * 0x100000001b3ull;
    }
    Layout& layout = layouts[(h ^ h >> 29) & 255];
    if (layout.vsh != vsh || layout.locations != locations || !std::equal(vf, vf + 15, layout.vf)) {
        layout.vsh = 0;
        layout.count = 0;
        for (u32 sem = 0; sem < 32; ++sem) {
            Attr attr{.sem = u8(sem)};
            if (!(locations >> sem & 1)) {
                continue;
            }
            u32 usage = 0xff, uidx = 0xff;
            for (s32 k = 0; ins && k < nin && k < 64; ++k) {
                if (R<u32>(ins + k * 12 + 8) == sem) {
                    usage = R<u32>(ins + k * 12);
                    uidx = R<u32>(ins + k * 12 + 4);
                }
            }
            vk::Format format = vk::Format::eUndefined;
            int binding = -1;
            u32 offset = 0;
            for (int slot = 0; slot < 15 && usage != 0xff && binding < 0; ++slot) {
                const u64 el = vf[slot] ? Q(vf[slot] + 0x18) : 0, fm = vf[slot] ? Q(vf[slot] + 0x28) : 0;
                for (int k = 0; el && fm && k < 32 && R<u8>(el + k * 12) != ','; ++k) {
                    if (R<u8>(el + k * 12 + 4) != usage || R<u8>(el + k * 12 + 5) != uidx) {
                        continue;
                    }
                    const u32 df = R<u32>(fm + k * 4);
                    int sign = 0;
                    format = VertexFormat(df, &sign);
                    if (format == vk::Format::eUndefined) {
                        unknown_vertex_formats.fetch_add(1, std::memory_order_relaxed);
                        break;
                    }
                    attr.sign = u8(sign);
                    const u32 ch = (df >> 8) & 0xf;
                    attr.vin = u8(ch == 2 ? 1 : ch == 3 ? 2 : 0);
                    binding = slot;
                    offset = R<u16>(el + k * 12 + 8);
                    break;
                }
            }
            if (binding < 0) {
                // lab: which vertex shader input found no element (each shader and input once): a
                // blend weight read as zero changes what a material looks like
                static std::mutex missing_mutex;
                static std::unordered_set<u64> missing_logged;
                std::lock_guard ml(missing_mutex);
                const u64 mkey = std::hash<std::string>{}(vs.name) ^ (u64(sem) << 58);
                if (missing_logged.size() < 300 && missing_logged.insert(mkey).second) {
                    std::printf("Native Vulkan: vertex input missing: %s location %u (usage %u index %u)%s\n",
                                vs.name.c_str(), sem, usage, uidx,
                                usage == 0xff ? " - not in the shader header" : " - no vertex format element");
                }
                binding = ZeroBinding;
                format = vk::Format::eR32G32B32A32Sfloat;
                // lab: a missing vertex color (usage 4) reads white, as engines give a mesh without
                // colors; zeros made the blended track's plates layer black (Roo's Tubes)
                offset = usage == 4 && Gpu::ConstantVertices() ? 16 : 0;
                attr.missing = true;
            } else {
                // lab: BB_VK_LOG_SHADER also names the inputs a matching vertex shader did find
                static const char* log_inputs = std::getenv("BB_VK_LOG_SHADER");
                if (log_inputs && *log_inputs) {
                    std::string list = log_inputs;
                    bool wanted = false;
                    for (std::size_t at = 0; at <= list.size() && !wanted;) {
                        const std::size_t end = std::min(list.find(',', at), list.size());
                        wanted = end > at && vs.name.find(list.substr(at, end - at)) != std::string::npos;
                        at = end + 1;
                    }
                    static std::mutex found_mutex;
                    static std::unordered_set<u64> found_logged;
                    std::lock_guard fl(found_mutex);
                    const u64 fkey = std::hash<std::string>{}(vs.name) ^ (u64(sem) << 58);
                    if (wanted && found_logged.size() < 400 && found_logged.insert(fkey).second) {
                        std::printf("Native Vulkan: vertex input found: %s location %u (usage %u index %u) "
                                    "slot %d offset %u format %s\n",
                                    vs.name.c_str(), sem, usage, uidx, binding, offset,
                                    vk::to_string(format).c_str());
                    }
                }
            }
            attr.binding = u8(binding);
            attr.format = format;
            attr.offset = offset;
            layout.attrs[layout.count++] = attr;
        }
        layout.vsh = vsh;
        layout.locations = locations;
        std::copy(vf, vf + 15, layout.vf);
    }
    bool zero_binding = false;
    for (u32 i = 0; i < layout.count; ++i) {
        const Attr& attr = layout.attrs[i];
        if (attr.missing) {
            missing_attributes.fetch_add(1, std::memory_order_relaxed); // the port feeds zeros
            zero_binding = true;
        } else {
            used[attr.binding] = true;
            vi.vin[attr.sem] = attr.vin;
            if (attr.sign) {
                integer_attributes.fetch_add(1, std::memory_order_relaxed);
                (attr.sign == 1 ? vi.uint_mask : vi.sint_mask) |= 1u << attr.sem;
            }
        }
        vi.attributes.push_back({.location = attr.sem, .binding = attr.binding,
                                 .format = attr.format, .offset = attr.offset});
        Mix(key, u32(attr.sem)); // the types the key was made of (pipelines.bin keeps it)
        Mix(key, attr.format);
        Mix(key, int(attr.binding));
        Mix(key, attr.offset);
    }
    for (int slot = 0; slot < 15; ++slot) {
        if (!used[slot]) {
            continue;
        }
        vb_binds.fetch_add(1, std::memory_order_relaxed);
        // engine buffer resource: {u32 size; u64 address at +8}
        const u64 vb = Q(ctx + CtxVertexBuffers + slot * 8);
        const u64 base = vb ? Q(vb + 8) : 0;
        const u32 size = vb ? R<u32>(vb) : 0;
        const u32 stride = R<u32>(ctx + CtxVbStrides + slot * 4);
        const u32 first = R<u32>(ctx + CtxVbOffsets + slot * 4);
        Mix(key, stride);
        vi.bindings.push_back({.binding = u32(slot), .stride = stride,
                               .inputRate = vk::VertexInputRate::eVertex, .divisor = 1});
        if (!base || !size || !stride) {
            bad_vertex_buffers.fetch_add(1, std::memory_order_relaxed);
            vi.ok = false;
        } else if (const Geo::Binding g = vi.copy ? Geo::Use(base, size) : Geo::Binding{};
                   g.buffer) {
            vb_resident.fetch_add(1, std::memory_order_relaxed);
            vi.buffers[slot] = Ref{.buffer = g.buffer, .offset = g.offset + first};
        } else if (const Buf::Slice s = force_copy ? Buf::Slice{} : Buf::Import(base, size);
                   s.buffer) {
            vb_in_place.fetch_add(1, std::memory_order_relaxed);
            vi.buffers[slot] = Ref{.buffer = s.buffer, .offset = s.offset + first};
        } else if (!vi.copy) {
            vi.ok = false; // stage 4 counting only
        } else {
            // the part the draw reads, through the upload ring (only memory that is readable)
            const u64 bytes = std::min<u64>(size, u64(first) + u64(vertex_end()) * stride);
            const Ref span = bytes > first ? Stage(bytes - first, 16) : Ref{};
            if (!span.data || !Buf::Readable(base + first, bytes - first)) {
                bad_vertex_buffers.fetch_add(1, std::memory_order_relaxed);
                vi.ok = false;
                continue;
            }
            std::memcpy(span.data, reinterpret_cast<const void*>(base + first), bytes - first);
            vb_copy_bytes.fetch_add(bytes - first, std::memory_order_relaxed);
            vi.buffers[slot] = span;
        }
    }
    if (zero_binding) {
        vi.bindings.push_back({.binding = ZeroBinding, .stride = 0,
                               .inputRate = vk::VertexInputRate::eVertex, .divisor = 1});
    }
    vi.key = key;
    vertex_layouts.insert(key);
}

// ------------------------------------------------------------------ fixed function state
vk::BlendFactor Blend(u32 f) {
    using B = vk::BlendFactor;
    static constexpr B t[] = {
        B::eZero,          B::eOne,                   B::eSrcColor,       B::eOneMinusSrcColor,
        B::eSrcAlpha,      B::eOneMinusSrcAlpha,      B::eDstAlpha,       B::eOneMinusDstAlpha,
        B::eDstColor,      B::eOneMinusDstColor,      B::eSrcAlphaSaturate, B::eOne,
        B::eOne,           B::eConstantColor,         B::eOneMinusConstantColor, B::eSrc1Color,
        B::eOneMinusSrc1Color, B::eSrc1Alpha,         B::eOneMinusSrc1Alpha, B::eConstantColor,
        B::eOneMinusConstantColor};
    return f < 21 ? t[f] : B::eOne;
}

/// Alpha factors may not reference color.
vk::BlendFactor AlphaFactor(vk::BlendFactor f) {
    using B = vk::BlendFactor;
    switch (f) {
    case B::eSrcColor:
        return B::eSrcAlpha;
    case B::eOneMinusSrcColor:
        return B::eOneMinusSrcAlpha;
    case B::eDstColor:
        return B::eDstAlpha;
    case B::eOneMinusDstColor:
        return B::eOneMinusDstAlpha;
    case B::eSrc1Color:
        return B::eSrc1Alpha;
    case B::eOneMinusSrc1Color:
        return B::eOneMinusSrc1Alpha;
    case B::eConstantColor:
        return B::eConstantAlpha;
    case B::eOneMinusConstantColor:
        return B::eOneMinusConstantAlpha;
    default:
        return f;
    }
}

vk::BlendOp BlendOp(u32 f) {
    switch (f) {
    case 1:
        return vk::BlendOp::eSubtract;
    case 2:
        return vk::BlendOp::eMin;
    case 3:
        return vk::BlendOp::eMax;
    case 4:
        return vk::BlendOp::eReverseSubtract;
    default:
        return vk::BlendOp::eAdd;
    }
}

vk::CompareOp Cmp(u32 f) {
    static constexpr vk::CompareOp t[] = {
        vk::CompareOp::eNever,   vk::CompareOp::eLess,     vk::CompareOp::eEqual,
        vk::CompareOp::eLessOrEqual, vk::CompareOp::eGreater, vk::CompareOp::eNotEqual,
        vk::CompareOp::eGreaterOrEqual, vk::CompareOp::eAlways};
    return t[f & 7];
}

vk::StencilOp StencilOp(u32 op) {
    switch (op) {
    case 1:
        return vk::StencilOp::eZero;
    case 2: // ONES
    case 3: // REPLACE_TEST
    case 4: // REPLACE_OP
        return vk::StencilOp::eReplace;
    case 5:
        return vk::StencilOp::eIncrementAndClamp;
    case 6:
        return vk::StencilOp::eDecrementAndClamp;
    case 7:
        return vk::StencilOp::eInvert;
    case 8:
        return vk::StencilOp::eIncrementAndWrap;
    case 9:
        return vk::StencilOp::eDecrementAndWrap;
    default:
        return vk::StencilOp::eKeep;
    }
}

/// What a draw's pipeline is made from.
struct PipelineState {
    ShaderInfo* vs = nullptr;
    VkShaderModule vs_module = VK_NULL_HANDLE;
    ShaderInfo* ps = nullptr;
    ShaderInfo* gs = nullptr; // behind an export shader (vs then is the ES)
    vk::Format colors[8]{};
    u32 color_count = 0;
    vk::Format depth = vk::Format::eUndefined;
    bool stencil = false, depth_read_only = false;
    bool no_blur = false;
    u32 blend = 0, mask = 0, dctl = 0, refmask = 0, sops = 0, setup = 0;
    bool bias = false;
    vk::PrimitiveTopology topology = vk::PrimitiveTopology::eTriangleList;
    const VertexInput* vertices = nullptr;

    u64 Key() const {
        u64 k = 0xcbf29ce484222325ull;
        Mix(k, vs_module);
        Mix(k, ps);
        Mix(k, no_blur);
        Mix(k, gs);
        Mix(k, colors);
        Mix(k, color_count);
        Mix(k, depth);
        Mix(k, depth_read_only);
        Mix(k, blend);
        Mix(k, mask);
        Mix(k, depth != vk::Format::eUndefined ? dctl : 0u);
        Mix(k, (dctl & 1) && depth != vk::Format::eUndefined ? (refmask & 0xffff00) | (u64(sops) << 32)
                                                            : 0ull);
        Mix(k, setup & 0x1807); // cull, front face, polygon offset enables
        Mix(k, topology);
        if (!dynamic_vertex_input) {
            Mix(k, vertices->key);
        }
        return k;
    }
};

/// Sets: VS (or ES) 0, PS 1 (empty without one), GS 2 when there is one.
VkPipelineLayout PipelineLayout(const ShaderInfo& vs, const ShaderInfo* ps,
                                const ShaderInfo* gs = nullptr) {
    const VkDescriptorSetLayout sets[3] = {vs.set_layout, ps ? ps->set_layout : empty_set_layout,
                                           gs ? gs->set_layout : VK_NULL_HANDLE};
    u64 key = 0xcbf29ce484222325ull;
    Mix(key, sets);
    if (const auto it = pipeline_layouts.find(key); it != pipeline_layouts.end()) {
        return it->second;
    }
    const std::size_t dynamic = vs.ubo_slots.size() + (ps ? ps->ubo_slots.size() : 0) +
                                (gs ? gs->ubo_slots.size() : 0);
    if (dynamic > max_dynamic_ubos) {
        std::printf("Native Vulkan: %s: %zu uniform buffers, over the device's %u\n", vs.name.c_str(),
                    dynamic, max_dynamic_ubos);
        return pipeline_layouts[key] = VK_NULL_HANDLE;
    }
    const vk::DescriptorSetLayout vk_sets[3] = {sets[0], sets[1], sets[2]};
    auto [r, layout] = instance.load()->GetDevice().createPipelineLayout(
        {.setLayoutCount = gs ? 3u : 2u, .pSetLayouts = vk_sets});
    return pipeline_layouts[key] = r == vk::Result::eSuccess ? VkPipelineLayout(layout) : VK_NULL_HANDLE;
}

/// Whether compiles of pipelines with a geometry stage are serialized per geometry shader.
/// NVIDIA 610.88's shader compiler (nvgpucomp64) crashed with a null read when two compile
/// threads built pipelines of the same fur ES+GS at once. On the NVIDIA proprietary driver such
/// compiles wait for each other (other pipelines still compile in parallel); elsewhere nothing
/// changes. BB_VK_SERIALIZE_GS=0 turns it off, =1 turns it on for every driver.
bool SerializeGeometryCompiles(const Vulkan::Instance* inst) {
    static const int forced = [] {
        const char* env = std::getenv("BB_VK_SERIALIZE_GS");
        return env && *env ? (env[0] == '1' ? 1 : 0) : -1;
    }();
    if (forced >= 0) {
        return forced == 1;
    }
    return inst && inst->GetDriverID() == vk::DriverId::eNvidiaProprietary;
}

/// The lock a compile of `s` holds while the driver builds it: one of a few mutexes picked by
/// the geometry shader's module, so pipelines sharing a GS (with the same or another ES) are
/// built one at a time. An empty lock when `s` has no GS or serialization is off.
std::unique_lock<std::mutex> GeometryCompileLock(const PipelineState& s,
                                                 const Vulkan::Instance* inst) {
    static std::array<std::mutex, 16> locks;
    if (!s.gs || !SerializeGeometryCompiles(inst)) {
        return {};
    }
    const auto slot =
        std::hash<const void*>{}(reinterpret_cast<const void*>(s.gs->module)) % locks.size();
    return std::unique_lock(locks[slot]);
}

/// A graphics pipeline for the engine state of a draw (the D3D11 port's GetBlend, GetDepthState
/// and GetRaster, in Vulkan terms). Viewport, scissor, depth bias values, stencil reference and,
/// where supported, the vertex layout are dynamic.
VkPipeline MakePipeline(const PipelineState& s, VkPipelineLayout layout) {
    const Vulkan::Instance* inst = instance.load();
    std::vector<vk::PipelineShaderStageCreateInfo> stages{
        {.stage = vk::ShaderStageFlagBits::eVertex, .module = s.vs_module, .pName = "main"}};
    if (s.gs) {
        stages.push_back(
            {.stage = vk::ShaderStageFlagBits::eGeometry, .module = s.gs->module, .pName = "main"});
    }
    if (s.ps) {
        stages.push_back(
            {.stage = vk::ShaderStageFlagBits::eFragment,
             .module = s.no_blur ? s.ps->no_blur_module : s.ps->module, .pName = "main"});
    }
    std::vector<vk::VertexInputBindingDescription> vb;
    std::vector<vk::VertexInputAttributeDescription> va;
    if (!dynamic_vertex_input) {
        for (const auto& b : s.vertices->bindings) {
            vb.push_back({b.binding, b.stride, b.inputRate});
        }
        for (const auto& a : s.vertices->attributes) {
            va.push_back({a.location, a.binding, a.format, a.offset});
        }
    }
    const vk::PipelineVertexInputStateCreateInfo vertex_input{
        .vertexBindingDescriptionCount = u32(vb.size()),
        .pVertexBindingDescriptions = vb.data(),
        .vertexAttributeDescriptionCount = u32(va.size()),
        .pVertexAttributeDescriptions = va.data()};
    const bool strip = s.topology == vk::PrimitiveTopology::eLineStrip ||
                       s.topology == vk::PrimitiveTopology::eTriangleStrip;
    const vk::PipelineInputAssemblyStateCreateInfo assembly{.topology = s.topology,
                                                            .primitiveRestartEnable = strip};
    const vk::PipelineViewportStateCreateInfo viewport{.viewportCount = 1, .scissorCount = 1};
    // PA_SU_SC_MODE_CNTL: CULL_FRONT [0] CULL_BACK [1] FACE [2] (0: counter-clockwise is front),
    // POLY_OFFSET_FRONT/BACK_ENABLE [11-12]. With a negative-height viewport, winding is as in D3D.
    const bool cf = s.setup & 1, cb = (s.setup >> 1) & 1;
    const vk::PipelineRasterizationStateCreateInfo raster{
        .polygonMode = vk::PolygonMode::eFill,
        .cullMode = cf && cb ? vk::CullModeFlagBits::eNone
                    : cf     ? vk::CullModeFlagBits::eFront
                    : cb     ? vk::CullModeFlagBits::eBack
                             : vk::CullModeFlagBits::eNone,
        .frontFace = (s.setup >> 2) & 1 ? vk::FrontFace::eClockwise : vk::FrontFace::eCounterClockwise,
        .depthBiasEnable = s.bias,
        .lineWidth = 1.0f};
    const vk::PipelineMultisampleStateCreateInfo multisample{
        .rasterizationSamples = vk::SampleCountFlagBits::e1};
    // DB_DEPTH_CONTROL: STENCIL_ENABLE [0] Z_ENABLE [1] Z_WRITE_ENABLE [2] ZFUNC [6:4]
    //   BACKFACE_ENABLE [7] STENCILFUNC [10:8] STENCILFUNC_BF [22:20]
    // DB_STENCILREFMASK (ctx+0x114): TESTVAL [7:0] MASK [15:8] WRITEMASK [23:16] OPVAL [31:24]
    // DB_STENCIL_CONTROL (ctx+0x118): FAIL [3:0] ZPASS [7:4] ZFAIL [11:8] and back-face copies
    const bool has_depth = s.depth != vk::Format::eUndefined;
    const bool stencil_on = has_depth && s.stencil && (s.dctl & 1);
    const u32 write_mask = s.depth_read_only ? 0 : (s.refmask >> 16) & 0xff;
    const vk::StencilOpState front{.failOp = StencilOp(s.sops & 0xf),
                                   .passOp = StencilOp((s.sops >> 4) & 0xf),
                                   .depthFailOp = StencilOp((s.sops >> 8) & 0xf),
                                   .compareOp = Cmp((s.dctl >> 8) & 7),
                                   .compareMask = (s.refmask >> 8) & 0xff,
                                   .writeMask = write_mask};
    const vk::StencilOpState back = (s.dctl >> 7) & 1
                                        ? vk::StencilOpState{.failOp = StencilOp((s.sops >> 12) & 0xf),
                                                             .passOp = StencilOp((s.sops >> 16) & 0xf),
                                                             .depthFailOp = StencilOp((s.sops >> 20) & 0xf),
                                                             .compareOp = Cmp((s.dctl >> 20) & 7),
                                                             .compareMask = (s.refmask >> 8) & 0xff,
                                                             .writeMask = write_mask}
                                        : front;
    const vk::PipelineDepthStencilStateCreateInfo depth{
        .depthTestEnable = has_depth && ((s.dctl >> 1) & 1),
        .depthWriteEnable = has_depth && !s.depth_read_only && ((s.dctl >> 2) & 1),
        .depthCompareOp = Cmp((s.dctl >> 4) & 7),
        .stencilTestEnable = stencil_on,
        .front = front,
        .back = back};
    // CB_BLEND_CONTROL: SRC [4:0] OP [7:5] DST [12:8], alpha copies at 16/21/24, SEPARATE_ALPHA
    // [29], ENABLE [30]; the same for every target. Write masks: 4 bits per target.
    std::array<vk::PipelineColorBlendAttachmentState, 8> blends{};
    for (u32 i = 0; i < s.color_count; ++i) {
        auto& b = blends[i];
        b.blendEnable = ((s.blend >> 30) & 1) && s.colors[i] != vk::Format::eUndefined &&
                        !IntegerFormat(s.colors[i]);
        b.srcColorBlendFactor = Blend(s.blend & 0x1f);
        b.colorBlendOp = BlendOp((s.blend >> 5) & 7);
        b.dstColorBlendFactor = Blend((s.blend >> 8) & 0x1f);
        if ((s.blend >> 29) & 1) {
            b.srcAlphaBlendFactor = Blend((s.blend >> 16) & 0x1f);
            b.alphaBlendOp = BlendOp((s.blend >> 21) & 7);
            b.dstAlphaBlendFactor = Blend((s.blend >> 24) & 0x1f);
        } else {
            b.srcAlphaBlendFactor = b.srcColorBlendFactor;
            b.alphaBlendOp = b.colorBlendOp;
            b.dstAlphaBlendFactor = b.dstColorBlendFactor;
        }
        b.srcAlphaBlendFactor = AlphaFactor(b.srcAlphaBlendFactor);
        b.dstAlphaBlendFactor = AlphaFactor(b.dstAlphaBlendFactor);
        b.colorWriteMask = vk::ColorComponentFlags((s.mask >> (i * 4)) & 0xf);
    }
    const vk::PipelineColorBlendStateCreateInfo blend{.attachmentCount = s.color_count,
                                                      .pAttachments = blends.data(),
                                                      .blendConstants = std::array{1.0f, 1.0f, 1.0f, 1.0f}};
    std::vector<vk::DynamicState> dyn{vk::DynamicState::eViewport, vk::DynamicState::eScissor,
                                      vk::DynamicState::eDepthBias,
                                      vk::DynamicState::eStencilReference};
    if (dynamic_vertex_input) {
        dyn.push_back(vk::DynamicState::eVertexInputEXT);
    }
    const vk::PipelineDynamicStateCreateInfo dynamic{.dynamicStateCount = u32(dyn.size()),
                                                     .pDynamicStates = dyn.data()};
    const vk::PipelineRenderingCreateInfo rendering{
        .colorAttachmentCount = s.color_count,
        .pColorAttachmentFormats = s.colors,
        .depthAttachmentFormat = s.depth,
        .stencilAttachmentFormat = s.stencil ? s.depth : vk::Format::eUndefined};
    const vk::GraphicsPipelineCreateInfo info{
        .pNext = &rendering,
        .flags = feedback_loops && s.ps && s.ps->reads_own_pixel
                     ? vk::PipelineCreateFlags{vk::PipelineCreateFlagBits::eColorAttachmentFeedbackLoopEXT}
                     : vk::PipelineCreateFlags{},
        .stageCount = u32(stages.size()),
        .pStages = stages.data(),
        .pVertexInputState = &vertex_input,
        .pInputAssemblyState = &assembly,
        .pViewportState = &viewport,
        .pRasterizationState = &raster,
        .pMultisampleState = &multisample,
        .pDepthStencilState = &depth,
        .pColorBlendState = &blend,
        .pDynamicState = &dynamic,
        .layout = layout};
    // Lab: a driver whose shader compiler crashes on a translation (NVIDIA 610.88's nvgpucomp64,
    // a null read) ends the game with no hint of the shader: each compile names its shaders
    // first, and BB_VK_SKIP_SHADERS=<name>,<name> leaves such pipelines out.
    const std::string names = s.vs->name + (s.gs ? " + " + s.gs->name : "") + " + " +
                              (s.ps ? s.ps->name : std::string("-"));
    if (const char* skip = std::getenv("BB_VK_SKIP_SHADERS")) {
        for (const auto* sh : {s.vs, s.gs, s.ps}) {
            if (sh && !sh->name.empty() && std::strstr(skip, sh->name.c_str())) {
                return VK_NULL_HANDLE;
            }
        }
    }
    std::printf("Native Vulkan: compiling pipeline %s (thread %zu)\n", names.c_str(),
                std::hash<std::thread::id>{}(std::this_thread::get_id()) % 100000);
    std::fflush(stdout);
    auto serialized = GeometryCompileLock(s, inst);
    auto [r, pipeline] = inst->GetDevice().createGraphicsPipeline(Gpu::PipelineCache(), info);
    if (serialized.owns_lock()) {
        serialized.unlock();
    }
    if (r != vk::Result::eSuccess) {
        if (pipelines_failed.fetch_add(1, std::memory_order_relaxed) < 16) {
            std::printf("Native Vulkan: pipeline %s%s%s + %s not created (%s)\n",
                        s.vs->name.c_str(), s.gs ? " + " : "", s.gs ? s.gs->name.c_str() : "",
                        s.ps ? s.ps->name.c_str() : "-", vk::to_string(r).c_str());
        }
        return VK_NULL_HANDLE;
    }
    return pipeline;
}

// ------------------------------------------------------------------ pipeline compiles
// Pipelines compile on their own threads (a compile takes ~100 ms on the AMD Windows driver,
// whose VkPipelineCache stays empty); a draw whose pipeline is still compiling is left out.
// Every pipeline's description goes to pipelines.bin, and the next run compiles all of them
// while the game starts, so a pipeline seen once is ready before its first draw.
// BB_VK_SYNC_PIPELINES=1 compiles at the draw instead (nothing left out).

/// What a pipeline is made from, by value (one record of pipelines.bin).
struct PipelineDesc {
    u64 vs = 0, ps = 0, gs = 0; // program hashes; 0: none
    u64 vertex_key = 0;
    u32 uint_mask = 0, sint_mask = 0;
    vk::Format colors[8]{};
    u32 color_count = 0;
    vk::Format depth = vk::Format::eUndefined;
    u32 stencil = 0, depth_read_only = 0, bias = 0;
    u32 blend = 0, mask = 0, dctl = 0, refmask = 0, sops = 0, setup = 0;
    vk::PrimitiveTopology topology = vk::PrimitiveTopology::eTriangleList;
    u32 binding_count = 0, attribute_count = 0;
    u32 bindings[16][4]{};   // binding, stride, input rate, divisor
    u32 attributes[32][4]{}; // location, binding, format, offset
};
static_assert(std::is_trivially_copyable_v<PipelineDesc>);
constexpr u32 PipelineFileMagic = 0x44504242; // "BBPD"

struct CompileJob {
    ShaderInfo* module = nullptr; // module load, otherwise a pipeline compile
    u64 key = 0;
    PipelineState st;
    VertexInput vi; // st.vertices
    VkPipelineLayout layout = VK_NULL_HANDLE;
};

bool async_pipelines = true;
std::mutex compile_mutex;
std::condition_variable compile_cv;
std::deque<std::unique_ptr<CompileJob>> compile_queue;
std::vector<std::pair<u64, VkPipeline>> compiled; // done, not yet in `pipelines`
std::unordered_set<u64> compiling;                // queued or compiling (under `mutex`)
std::vector<PipelineDesc> known;                  // every description this run (under `mutex`)
std::unordered_set<u64> known_keys;
bool known_dirty = false;
std::atomic<u64> compiles_done{0}, compile_ns{0}, preloaded{0}, skipped_compiling{0};
/// BB_VK_PIPELINE_WAIT_MS=<n>: a draw whose shaders are still loading or whose pipeline is still
/// compiling waits up to n ms for them (at most 4n ms in a second) instead of being left out
/// (10 by default; 0: left out at once). On an RTX 5080 a first run's waits took about 1 ms each
/// (275 draws, 278 ms in all) and caused none of its hitches.
u32 pipeline_wait_ms = 10;
std::condition_variable compiled_cv; // with compile_mutex: a compile finished
std::atomic<u64> waited_pipelines{0}, waited_modules{0}, pipeline_wait_ns{0};

void CompileThread() {
    BbCpu::Register("bb:NativeCompile");
    for (;;) {
        std::unique_ptr<CompileJob> job;
        {
            std::unique_lock lk(compile_mutex);
            compile_cv.wait(lk, [] { return !compile_queue.empty(); });
            job = std::move(compile_queue.front());
            compile_queue.pop_front();
        }
        if (job->module) {
            LoadModule(*job->module);
            { std::lock_guard lk(compile_mutex); } // a waiter checks load_done under it
            compiled_cv.notify_all();
            continue;
        }
        const auto t0 = std::chrono::steady_clock::now();
        const VkPipeline pipeline = MakePipeline(job->st, job->layout);
        compile_ns.fetch_add(u64(std::chrono::duration_cast<std::chrono::nanoseconds>(
                                     std::chrono::steady_clock::now() - t0)
                                     .count()),
                             std::memory_order_relaxed);
        compiles_done.fetch_add(1, std::memory_order_relaxed);
        {
            std::lock_guard lk(compile_mutex);
            compiled.emplace_back(job->key, pipeline);
        }
        compiled_cv.notify_all();
    }
}

/// A first-use shader follows the same async policy as its pipeline. The capture thread must
/// not wait on shader file I/O or reflection while the game is submitting frames.
bool ModuleReady(ShaderInfo& shader) {
    if (shader.load_done.load(std::memory_order_acquire)) {
        return true; // a failed load is complete too; Draw checks its module/layout
    }
    if (!drawing || !async_pipelines) {
        LoadModule(shader);
        return true;
    }
    if (!shader.load_queued) {
        shader.load_queued = true;
        auto job = std::make_unique<CompileJob>();
        job->module = &shader;
        {
            std::lock_guard lk(compile_mutex);
            compile_queue.push_front(std::move(job)); // first-use modules before warmup pipelines
        }
        compile_cv.notify_one();
    }
    return false;
}

/// Starts the compile threads: a few, leaving cores to the game. BB_VK_COMPILE_THREADS=<n>
/// (lab): NVIDIA 610.88 crashed with two threads compiling pipelines of the same fur ES+GS.
void StartCompileThreads() {
    unsigned n = std::clamp(std::thread::hardware_concurrency() / 4, 1u, 4u);
    if (const char* env = std::getenv("BB_VK_COMPILE_THREADS"); env && std::atoi(env) > 0) {
        n = std::min(unsigned(std::atoi(env)), 8u);
    }
    for (unsigned i = 0; i < n; ++i) {
        std::thread(CompileThread).detach();
    }
    std::printf("Native Vulkan: %u pipeline compile threads%s\n", n,
                SerializeGeometryCompiles(instance.load())
                    ? ", geometry-shader pipelines one at a time per GS (BB_VK_SERIALIZE_GS=0: off)"
                    : "");
}

/// Moves finished compiles into `pipelines` (holding `mutex`).
void TakeCompiled() {
    std::lock_guard lk(compile_mutex);
    for (const auto& [key, pipeline] : compiled) {
        pipelines[key] = pipeline;
        compiling.erase(key);
    }
    compiled.clear();
}

/// Queues `st` for a compile thread (holding `mutex`).
void Enqueue(u64 key, const PipelineState& st, VkPipelineLayout layout) {
    auto job = std::make_unique<CompileJob>();
    job->key = key;
    job->st = st;
    job->vi.bindings = st.vertices->bindings;
    job->vi.attributes = st.vertices->attributes;
    job->vi.key = st.vertices->key;
    job->st.vertices = &job->vi;
    job->layout = layout;
    compiling.insert(key);
    {
        std::lock_guard lk(compile_mutex);
        compile_queue.push_back(std::move(job));
    }
    compile_cv.notify_one();
}

/// Moves a queued compile a draw is waiting for to the front, once (holding `mutex`).
void Hurry(u64 key) {
    static std::unordered_set<u64> hurried;
    if (!hurried.insert(key).second) {
        return;
    }
    std::lock_guard lk(compile_mutex);
    const auto it = std::find_if(compile_queue.begin(), compile_queue.end(),
                                 [key](const auto& job) { return job->key == key; });
    if (it != compile_queue.end() && it != compile_queue.begin()) {
        auto job = std::move(*it);
        compile_queue.erase(it);
        compile_queue.push_front(std::move(job));
    }
}

/// BB_VK_PIPELINE_WAIT_MS: waits until `done()` (checked under compile_mutex), within the
/// budget: n ms for one draw, 4n ms in a second (holding `mutex`; the compile threads never take
/// it). True when it came true.
std::chrono::steady_clock::time_point wait_window{}; // the budget's current second
u64 wait_spent_ns = 0;                                // spent in it
template <typename Done>
bool WaitWithinBudget(Done done) {
    using Clock = std::chrono::steady_clock;
    auto& window = wait_window;
    auto& spent_ns = wait_spent_ns;
    const auto now = Clock::now();
    if (now - window >= std::chrono::seconds(1)) {
        window = now;
        spent_ns = 0;
    }
    const u64 budget_ns = u64(pipeline_wait_ms) * 4'000'000ull;
    if (spent_ns >= budget_ns) {
        return false;
    }
    const u64 wait_ns = std::min<u64>(u64(pipeline_wait_ms) * 1'000'000ull, budget_ns - spent_ns);
    bool ok = false;
    {
        std::unique_lock lk(compile_mutex);
        ok = compiled_cv.wait_for(lk, std::chrono::nanoseconds(wait_ns), done);
    }
    const u64 took = u64(std::chrono::duration_cast<std::chrono::nanoseconds>(Clock::now() - now).count());
    spent_ns += took;
    pipeline_wait_ns.fetch_add(took, std::memory_order_relaxed);
    return ok;
}

/// Waits for the compile of `key` within the budget, then takes the finished compiles (holding
/// `mutex`). True when it is done.
bool WaitForCompile(u64 key) {
    const bool done = WaitWithinBudget([key] {
        return std::any_of(compiled.begin(), compiled.end(),
                           [key](const auto& c) { return c.first == key; });
    });
    if (done) {
        waited_pipelines.fetch_add(1, std::memory_order_relaxed);
        TakeCompiled();
    }
    return done;
}

/// Waits for the loads of a draw's shader modules (queued by ModuleReady) within the budget.
bool WaitForModules(ShaderInfo* vs, ShaderInfo* ps, ShaderInfo* gs) {
    const auto loaded = [](ShaderInfo* s) { return !s || s->load_done.load(std::memory_order_acquire); };
    const bool done = WaitWithinBudget([&] { return loaded(vs) && loaded(ps) && loaded(gs); });
    if (done) {
        waited_modules.fetch_add(1, std::memory_order_relaxed);
    }
    return done;
}

/// Records the description of a pipeline seen for the first time (holding `mutex`).
void Remember(u64 key, const PipelineState& st, const VertexInput& vi) {
    if (!known_keys.insert(key).second || vi.bindings.size() > 16 || vi.attributes.size() > 32) {
        return;
    }
    PipelineDesc d{};
    d.vs = st.vs->hash;
    d.ps = st.ps ? st.ps->hash : 0;
    d.gs = st.gs ? st.gs->hash : 0;
    d.vertex_key = vi.key;
    d.uint_mask = vi.uint_mask;
    d.sint_mask = vi.sint_mask;
    std::copy(std::begin(st.colors), std::end(st.colors), d.colors);
    d.color_count = st.color_count;
    d.depth = st.depth;
    d.stencil = u32(st.stencil) | (st.no_blur ? 2u : 0u);
    d.depth_read_only = st.depth_read_only;
    d.bias = st.bias;
    d.blend = st.blend;
    d.mask = st.mask;
    d.dctl = st.dctl;
    d.refmask = st.refmask;
    d.sops = st.sops;
    d.setup = st.setup;
    d.topology = st.topology;
    d.binding_count = u32(vi.bindings.size());
    for (u32 i = 0; i < d.binding_count; ++i) {
        const auto& b = vi.bindings[i];
        d.bindings[i][0] = b.binding;
        d.bindings[i][1] = b.stride;
        d.bindings[i][2] = u32(b.inputRate);
        d.bindings[i][3] = b.divisor;
    }
    d.attribute_count = u32(vi.attributes.size());
    for (u32 i = 0; i < d.attribute_count; ++i) {
        const auto& a = vi.attributes[i];
        d.attributes[i][0] = a.location;
        d.attributes[i][1] = a.binding;
        d.attributes[i][2] = u32(a.format);
        d.attributes[i][3] = a.offset;
    }
    known.push_back(d);
    known_dirty = true;
}

fs::path PipelineFile() {
    return shader_root / "pipelines.bin";
}

/// Every description, when new ones came since the last save (holding `mutex`).
bool TakeKnown(std::vector<PipelineDesc>* out) {
    if (!known_dirty || shader_root.empty()) {
        return false;
    }
    known_dirty = false;
    *out = known;
    return true;
}

/// Writes the descriptions to pipelines.bin (not holding `mutex`: the capture thread needs it
/// for every draw, and this and the pipeline cache's 27 MB took it 30-45 ms every 5 seconds
/// while a new track compiled its pipelines).
void SaveKnown(const std::vector<PipelineDesc>& known) {
    const fs::path tmp = PipelineFile().string() + ".tmp";
    {
        std::ofstream out(tmp, std::ios::binary | std::ios::trunc);
        const u32 head[2] = {PipelineFileMagic, u32(sizeof(PipelineDesc))};
        out.write(reinterpret_cast<const char*>(head), sizeof(head));
        out.write(reinterpret_cast<const char*>(known.data()),
                  std::streamsize(known.size() * sizeof(PipelineDesc)));
        if (!out) {
            return;
        }
    }
    std::error_code ec;
    fs::rename(tmp, PipelineFile(), ec);
}

/// Queues every pipeline of pipelines.bin (holding `mutex`, at start).
void PreloadKnown() {
    std::ifstream in(PipelineFile(), std::ios::binary);
    u32 head[2]{};
    if (!in.read(reinterpret_cast<char*>(head), sizeof(head)) || head[0] != PipelineFileMagic ||
        head[1] != sizeof(PipelineDesc)) {
        return; // none yet, or an older layout: made again from the draws
    }
    PipelineDesc d{};
    u64 missing = 0;
    while (in.read(reinterpret_cast<char*>(&d), sizeof(d))) {
        const auto vs_it = shaders.find(d.vs);
        const auto ps_it = d.ps ? shaders.find(d.ps) : shaders.end();
        const auto gs_it = d.gs ? shaders.find(d.gs) : shaders.end();
        if (vs_it == shaders.end() || (d.ps && ps_it == shaders.end()) ||
            (d.gs && gs_it == shaders.end()) || d.binding_count > 16 || d.attribute_count > 32) {
            ++missing;
            continue;
        }
        ShaderInfo& vs = vs_it->second;
        ShaderInfo* ps = d.ps ? &ps_it->second : nullptr;
        ShaderInfo* gs = d.gs ? &gs_it->second : nullptr;
        if ((vs.kind != "vs" && vs.kind != "es") || (ps && ps->kind != "ps") || (gs && gs->kind != "gs")) {
            ++missing; // a program in the wrong stage (recorded before draws were checked)
            continue;
        }
        LoadModule(vs);
        if (ps) {
            LoadModule(*ps);
        }
        if (gs) {
            LoadModule(*gs);
        }
        if (!vs.module || !vs.set_layout || (ps && (!ps->module || !ps->set_layout)) ||
            (gs && (!gs->module || !gs->set_layout))) {
            ++missing;
            continue;
        }
        VertexInput vi;
        vi.key = d.vertex_key;
        vi.uint_mask = d.uint_mask;
        vi.sint_mask = d.sint_mask;
        for (u32 i = 0; i < d.binding_count; ++i) {
            vi.bindings.push_back({.binding = d.bindings[i][0],
                                   .stride = d.bindings[i][1],
                                   .inputRate = vk::VertexInputRate(d.bindings[i][2]),
                                   .divisor = d.bindings[i][3]});
        }
        for (u32 i = 0; i < d.attribute_count; ++i) {
            vi.attributes.push_back({.location = d.attributes[i][0],
                                     .binding = d.attributes[i][1],
                                     .format = vk::Format(d.attributes[i][2]),
                                     .offset = d.attributes[i][3]});
        }
        PipelineState st;
        st.vs = &vs;
        st.vs_module = Variant(vs, d.uint_mask, d.sint_mask);
        st.ps = ps;
        st.gs = gs;
        std::copy(std::begin(d.colors), std::end(d.colors), st.colors);
        st.color_count = d.color_count;
        st.depth = d.depth;
        st.stencil = (d.stencil & 1) != 0;
        st.no_blur = (d.stencil & 2) && ps && ps->no_blur_module;
        st.depth_read_only = d.depth_read_only;
        st.bias = d.bias;
        st.blend = d.blend;
        st.mask = d.mask;
        st.dctl = d.dctl;
        st.refmask = d.refmask;
        st.sops = d.sops;
        st.setup = d.setup;
        st.topology = d.topology;
        st.vertices = &vi;
        const VkPipelineLayout layout = st.vs_module ? PipelineLayout(vs, ps, gs) : VK_NULL_HANDLE;
        if (!layout) {
            ++missing;
            continue;
        }
        const u64 key = st.Key();
        if (!known_keys.insert(key).second) {
            continue;
        }
        known.push_back(d);
        Enqueue(key, st, layout);
        preloaded.fetch_add(1, std::memory_order_relaxed);
    }
    std::printf("Native Vulkan: %llu pipelines from %s compiling (%llu no longer made)\n",
                (unsigned long long)preloaded.load(), PipelineFile().string().c_str(),
                (unsigned long long)missing);
}

// ------------------------------------------------------------------ constants
/// Copies a stage's constant buffers (the shader header's vectors) into the upload ring; the
/// spans go to `cbs` by slot. False: the ring could not take them.
/// The constants a stage's slot captured last (stage 0 vs, 1 ps, 2 gs; slot 13 is InfoCB).
struct LastConstants {
    u64 seq = 0; // Batch::seq it was captured in
    u32 size = 0;
    Ref ref;
};
LastConstants last_constants[3][14];
std::atomic<u64> constants_reused{0}, ring_reused{0};

/// `size` bytes at `src` as the constants of `stage`'s `slot`: the slot's last capture when the
/// bytes are the same and in the open batch (the recorder then uploads them once), else a copy.
Ref Constants(u32 stage, u32 slot, const void* src, u32 size) {
    LastConstants& last = last_constants[stage][slot];
    if (last.seq == open_batch->seq && last.size == size && std::memcmp(last.ref.data, src, size) == 0) {
        constants_reused.fetch_add(1, std::memory_order_relaxed);
        return last.ref;
    }
    const Ref r = Stage((size + 15) & ~15u, ubo_align);
    std::memcpy(r.data, src, size);
    last = LastConstants{open_batch->seq, size, r};
    return r;
}

bool StageConstants(u32 stage, u64 shader, Ref cbs[14]) {
    if (capturing) { // copied on the game's thread (CaptureConstants)
        const Capture& c = *capturing;
        for (u32 k = 0; k < c.cb_count[stage]; ++k) {
            const Capture::Cb& cb = c.cbs[stage][k];
            cbs[cb.slot] = Constants(stage, cb.slot, c.bytes.data() + cb.offset, cb.size);
        }
        return true;
    }
    const u64 hdr = Q(shader + ShHeader);
    if (!hdr) {
        return true;
    }
    const s32 n = R<s32>(hdr + HdrCbMemory);
    const u64 mem = Q(hdr + HdrCbMemory + 0x10), size_of = Q(hdr + HdrCbSize + 0x10),
              idx = Q(hdr + HdrCbIndex + 0x10);
    for (s32 k = 0; k < n && k < 16; ++k) {
        const u64 data = Q(mem + k * 8);
        const u32 size = u32(R<u64>(size_of + k * 8));
        const u32 slot = R<u32>(idx + k * 4);
        if (slot >= 13 || !data || !size || size > 65536) {
            continue;
        }
        cbs[slot] = Constants(stage, slot, reinterpret_cast<const void*>(data), size);
    }
    return true;
}

bool InfoConstants(u32 stage, const ShaderInfo& s, const StageRes& res, const u32* vin, Ref* span,
                   float scale = 1.0f) {
    if (s.ubo_slots.empty() || s.ubo_slots.back() != 13) {
        return true; // not read (gen 3 shaders without input conversion or texture scales)
    }
    InfoCB info{};
    std::copy(std::begin(res.swz), std::end(res.swz), info.swz);
    if (vin) {
        std::memcpy(info.vin, vin, sizeof(info.vin));
    }
    info.scale[0] = 1.0f / scale;
    info.scale[1] = scale;
    std::fill(std::begin(info.tscale), std::end(info.tscale), 1.0f);
    for (std::size_t slot = 0; slot < std::size(res.slots); ++slot) {
        if (res.slots[slot].target) info.tscale[slot] = res.slots[slot].target->scale;
    }
    *span = Constants(stage, 13, &info, sizeof(info));
    return true;
}

// ------------------------------------------------------------------ descriptor sets
// A stage's set holds its textures and samplers, and its constant buffers as dynamic uniform
// buffers over the upload ring (each draw gives its offsets when it binds the set), so a set
// depends only on what the stage samples: sets are made once and kept across command buffers.
// A destroyed view drops the sets naming it (kept in their pools, unused, until the cache is
// emptied: the pools go once the GPU is done with them).
// All of it on the recording side (under gpu_mutex).

struct CachedSet {
    std::vector<u64> key;
    VkDescriptorSet set = VK_NULL_HANDLE;
};
std::unordered_map<u64, CachedSet> set_cache;
std::vector<VkDescriptorPool> set_pools; // set_cache's; the last one takes new sets
std::unordered_map<VkImageView, std::vector<u64>> sets_by_view; // the cached sets naming each view
std::size_t orphan_sets = 0; // dropped for a destroyed view, still allocated in their pools
constexpr std::size_t MaxOrphanSets = 4096;
std::atomic<u64> sets_made{0}, sets_reused{0}, sets_dropped{0};
constexpr std::size_t MaxCachedSets = 16384;
constexpr u32 SetsPerCachePool = 1024;

/// Forgets every cached set; their pools go once the GPU has finished what uses them.
void DropSets() {
    sets_dropped.fetch_add(set_cache.size(), std::memory_order_relaxed);
    set_cache.clear();
    sets_by_view.clear();
    orphan_sets = 0;
    if (!set_pools.empty()) {
        const vk::Device dev = instance.load()->GetDevice();
        Gpu::Defer([dev, pools = std::move(set_pools)] {
            for (const VkDescriptorPool pool : pools) {
                dev.destroyDescriptorPool(pool);
            }
        });
        set_pools.clear();
    }
}

/// A set of `layout` from the cache's pools (a new pool when the last one is full).
VkDescriptorSet AllocateKept(VkDescriptorSetLayout layout) {
    const vk::Device dev = instance.load()->GetDevice();
    for (int attempt = 0; attempt < 2; ++attempt) {
        if (!set_pools.empty()) {
            const vk::DescriptorSetLayout l{layout};
            vk::DescriptorSet set;
            const vk::DescriptorSetAllocateInfo ai{.descriptorPool = set_pools.back(),
                                                   .descriptorSetCount = 1,
                                                   .pSetLayouts = &l};
            if (dev.allocateDescriptorSets(&ai, &set) == vk::Result::eSuccess) {
                return set;
            }
        }
        static constexpr std::array<vk::DescriptorPoolSize, 7> sizes{{
            {vk::DescriptorType::eUniformBufferDynamic, SetsPerCachePool * 4},
            {vk::DescriptorType::eSampledImage, SetsPerCachePool * 16},
            {vk::DescriptorType::eSampler, SetsPerCachePool * 16},
            {vk::DescriptorType::eStorageBuffer, 256},
            {vk::DescriptorType::eStorageImage, 256},
            {vk::DescriptorType::eUniformTexelBuffer, 256},
            {vk::DescriptorType::eStorageTexelBuffer, 256},
        }};
        auto [r, pool] = dev.createDescriptorPool(
            {.maxSets = SetsPerCachePool, .poolSizeCount = u32(sizes.size()), .pPoolSizes = sizes.data()});
        if (r != vk::Result::eSuccess) {
            return VK_NULL_HANDLE;
        }
        set_pools.push_back(pool);
    }
    return VK_NULL_HANDLE;
}

/// Whether a texture's upload is done, waiting for it at most a moment (#224). On a slow PC (an
/// Intel N100's integrated GPU) a texture first used mid-race took 130-190 ms to upload, and the
/// recorder waited for it every time: the picture froze. Past the moment the draw samples nothing
/// for now (a null view reads zeros: a brief pop-in instead of a freeze); its set is keyed on the
/// null view, so the texture's own set is made once it is ready. Zeros are black: a flash on the
/// picture, or a thing with no light on it. So the moment is 2 ms always, and up to 12 while the
/// waits of the last tenth of a second are not 12 yet: enough where uploads are quick, and a slow PC
/// still loses little.
std::atomic<u64> textures_skipped{0};
bool TextureReady(const Tex::Texture* tex) {
    if (tex->ready.load(std::memory_order_acquire)) {
        return true;
    }
    using Clock = std::chrono::steady_clock;
    constexpr auto Most = std::chrono::milliseconds(12);
    static thread_local Clock::time_point window{};
    static thread_local Clock::duration waited{};
    const auto start = Clock::now();
    if (start - window > std::chrono::milliseconds(100)) {
        window = start;
        waited = {};
    }
    const auto until = start + std::max<Clock::duration>(Most - waited, std::chrono::milliseconds(2));
    while (Clock::now() < until) {
        std::this_thread::yield();
        if (tex->ready.load(std::memory_order_acquire)) {
            waited += Clock::now() - start;
            return true;
        }
    }
    waited += Clock::now() - start;
    textures_skipped.fetch_add(1, std::memory_order_relaxed);
    return false;
}

/// `t` is one of the pass's targets read in place (its feedback loop).
bool InPlace(const Gpu::Pass& pass, const Target* t) {
    for (u32 c = 0; pass.feedback && c < 8; ++c) {
        if (((pass.feedback >> c) & 1) && pass.color[c] == &t->img) {
            return true;
        }
    }
    return false;
}

/// A stage's descriptor set for what it samples (bindings b# 0.., t# 64.., s# 128..): the
/// cached one, else written now and kept.
vk::DescriptorSet StageSet(const ShaderInfo& s, const StageRes& res, const Target* depth_ro,
                           const Gpu::Pass* pass = nullptr) {
    if (views_died.load(std::memory_order_acquire)) {
        // only the sets naming a destroyed view go (dropping the whole cache made a 35-54 ms
        // hitch each time a texture left the pool mid-race)
        std::vector<VkImageView> dead;
        {
            std::lock_guard lk(dead_views_mutex);
            dead.swap(dead_views);
            views_died.store(false, std::memory_order_relaxed);
        }
        for (const VkImageView v : dead) {
            const auto it = sets_by_view.find(v);
            if (it == sets_by_view.end()) {
                continue;
            }
            for (const u64 h : it->second) {
                if (set_cache.erase(h)) {
                    ++orphan_sets;
                    sets_dropped.fetch_add(1, std::memory_order_relaxed);
                }
            }
            sets_by_view.erase(it);
        }
        if (orphan_sets > MaxOrphanSets) {
            DropSets();
        }
    }
    static const u32 default_ss[4] = {0, 0xfff000, 0x5000000, 0};
    // the image and sampler descriptors, in binding order: with the layout, the cache key
    static std::vector<vk::DescriptorImageInfo> images;
    static std::vector<u64> key;
    images.clear();
    key.clear();
    key.push_back(u64(s.set_layout));
    for (const Spirv::Binding& b : s.bindings) {
        switch (b.kind) {
        case Spirv::Kind::SampledImage:
            for (u32 i = 0; i < b.count; ++i) {
                const u32 slot = b.binding + i - 64;
                vk::DescriptorImageInfo ii{.imageLayout = vk::ImageLayout::eShaderReadOnlyOptimal};
                if (slot < 16 && b.dim == 3 && !b.arrayed) {
                    // a cube (gcn2hlsl's TextureCube): the cube view of a six-face texture, which
                    // filters across faces as the PS4 does (no seams on rough reflections)
                    if (const Tex::Texture* tex = res.slots[slot].texture; tex && tex->slices == 6) {
                        // its views are made on the upload thread: read once it is ready
                        if (TextureReady(tex) && !tex->broken.load(std::memory_order_relaxed) && tex->view &&
                            tex->view != tex->view_array) {
                            ii.imageView = TextureView(*tex, false, res.view_swz[slot]);
                        }
                    }
                } else if (slot < 16 && b.dim == 1) { // 2D (no 3D or cube targets yet)
                    if (const Target* t = res.slots[slot].target) {
                        ii.imageView = TargetView(*t, b.arrayed, res.view_swz[slot]);
                        if (t == depth_ro) {
                            ii.imageLayout = pass && pass->stencil_written
                                                 ? vk::ImageLayout::eDepthReadOnlyStencilAttachmentOptimal
                                                 : vk::ImageLayout::eDepthStencilReadOnlyOptimal;
                        } else if (pass && InPlace(*pass, t)) {
                            ii.imageLayout = vk::ImageLayout::eAttachmentFeedbackLoopOptimalEXT;
                        }
                    } else if (const Tex::Texture* tex = res.slots[slot].texture;
                               tex && (b.arrayed || tex->slices == 1)) {
                        // its upload is submitted before this draw's submission (a remade video
                        // frame is often still on the way): never a draw on undefined data. Not
                        // ready after a moment: nothing sampled for now (TextureReady)
                        // a plain 2D binding takes only one-slice textures (view types must match)
                        if (TextureReady(tex) && !tex->broken.load(std::memory_order_relaxed)) {
                            ii.imageView = TextureView(*tex, b.arrayed, res.view_swz[slot]);
                        }
                    }
                }
                images.push_back(ii); // no image: a null descriptor, which reads zeros
                key.push_back(u64(VkImageView(ii.imageView)));
                key.push_back(u64(ii.imageLayout));
            }
            break;
        case Spirv::Kind::Sampler:
            for (u32 i = 0; i < b.count; ++i) {
                const u32 slot = b.binding + i - 128;
                VkSampler smp = slot < 16 ? res.samplers[slot] : VK_NULL_HANDLE;
                if (!smp) {
                    smp = Tex::Sampler(default_ss, false, false); // samplers cannot be null
                }
                images.push_back({.sampler = smp});
                key.push_back(u64(smp));
            }
            break;
        case Spirv::Kind::StorageImage:
            for (u32 i = 0; i < b.count; ++i) {
                images.push_back({.imageLayout = vk::ImageLayout::eGeneral});
            }
            break;
        default:
            break;
        }
    }
    u64 h = 0xcbf29ce484222325ull;
    for (const u64 w : key) {
        h = (h ^ w) * 0x100000001b3ull;
        h ^= h >> 29;
    }
    const auto it = set_cache.find(h);
    if (it != set_cache.end() && it->second.key == key) {
        sets_reused.fetch_add(1, std::memory_order_relaxed);
        return it->second.set;
    }
    // kept unless another key has this hash (that set is written for this command buffer only)
    const bool keep = it == set_cache.end();
    if (keep && set_cache.size() >= MaxCachedSets) {
        DropSets();
    }
    const vk::DescriptorSet set = keep ? vk::DescriptorSet{AllocateKept(s.set_layout)}
                                       : Gpu::AllocateSet(s.set_layout);
    if (!set) {
        return set;
    }
    static std::vector<vk::DescriptorBufferInfo> buffers;
    static std::vector<vk::WriteDescriptorSet> writes;
    buffers.clear();
    writes.clear();
    for (const Spirv::Binding& b : s.bindings) {
        if (b.kind == Spirv::Kind::UniformBuffer || b.kind == Spirv::Kind::StorageBuffer) {
            for (u32 i = 0; i < b.count; ++i) {
                // uniform buffers: the ring, moved by the draw's offset; storage: none bound
                buffers.push_back(b.kind == Spirv::Kind::UniformBuffer
                                      ? vk::DescriptorBufferInfo{Gpu::UniformBuffer(), 0, Gpu::UniformRange()}
                                      : vk::DescriptorBufferInfo{VK_NULL_HANDLE, 0, VK_WHOLE_SIZE});
            }
        }
    }
    std::size_t next_image = 0, next_buffer = 0;
    for (const Spirv::Binding& b : s.bindings) {
        vk::WriteDescriptorSet w{.dstSet = set,
                                 .dstBinding = b.binding,
                                 .descriptorCount = b.count,
                                 .descriptorType = DescriptorType(b.kind)};
        switch (b.kind) {
        case Spirv::Kind::UniformBuffer:
        case Spirv::Kind::StorageBuffer:
            w.pBufferInfo = &buffers[next_buffer];
            next_buffer += b.count;
            break;
        case Spirv::Kind::SampledImage:
        case Spirv::Kind::Sampler:
        case Spirv::Kind::StorageImage:
            w.pImageInfo = &images[next_image];
            next_image += b.count;
            break;
        default: // texel buffers: none bound
            continue;
        }
        writes.push_back(w);
    }
    instance.load()->GetDevice().updateDescriptorSets(writes, {});
    sets_made.fetch_add(1, std::memory_order_relaxed);
    if (keep) {
        set_cache.emplace(h, CachedSet{key, set});
        for (const vk::DescriptorImageInfo& ii : images) {
            if (ii.imageView) {
                auto& list = sets_by_view[VkImageView(ii.imageView)];
                if (list.empty() || list.back() != h) {
                    list.push_back(h);
                }
            }
        }
    }
    return set;
}

// ------------------------------------------------------------------ the draw
vk::PrimitiveTopology Topology(u32 prim) {
    switch (prim) {
    case 0:
        return vk::PrimitiveTopology::ePointList;
    case 1:
        return vk::PrimitiveTopology::eLineList;
    case 2:
        return vk::PrimitiveTopology::eLineStrip;
    case 4:
        return vk::PrimitiveTopology::eTriangleStrip;
    default: // 3 list, 5 fan and 6 quads (as generated lists), anything else as the port
        return vk::PrimitiveTopology::eTriangleList;
    }
}

/// Captures a draw (the game's thread): its state, constants and data, into the open batch.
void Draw(u64 ctx, u64 dev, u64 vsh, ShaderInfo& vs, u64 psh, ShaderInfo* ps, u64 gsh,
          ShaderInfo* gs, Target* colors[8], Target* depth_target, bool indexed, u32 count,
          u64 index_addr) {
    if (gs && (!gs->module || !gs->set_layout)) {
        skipped_gs.fetch_add(1, std::memory_order_relaxed);
        return;
    }
    if (!count || !vs.module || !vs.set_layout || (ps && (!ps->module || !ps->set_layout))) {
        skipped_pipeline.fetch_add(1, std::memory_order_relaxed);
        return;
    }
    lap(SecResolve);
    StageRes vres, pres;
    BindStage(true, vs, ctx, dev, vres);
    if (ps) {
        BindStage(false, *ps, ctx, dev, pres);
    }
    lap(SecTextures);
    static thread_local VertexInput vi_reused;
    VertexInput& vi = vi_reused;
    vi.Reset();
    vi.copy = true;
    u32 vertex_end = 0; // made once, when a stream has to be copied
    const u32 isize_ = R<u32>(ctx + CtxIndexSize) == 2 ? 2 : 4;
    // the draw's indices, copied with its vertices: the engine rewrites index memory (rings)
    // before the GPU runs the frame, so they are read now, and the copy gives the vertex range
    Ref index_copy{};
    bool index_unreadable = false;
    FetchVertices(ctx, vsh, vs, vi, [&]() -> u32 {
        if (vertex_end) {
            return vertex_end;
        }
        vertex_end = count;
        if (indexed && index_addr) {
            const u64 bytes = u64(count) * isize_;
            index_copy = Stage(bytes, 4);
            // scanned in cached memory: the ring is write-combined, slow to read back. Guest
            // memory is read directly when it is readable, else through a scratch copy
            static thread_local std::vector<std::uint8_t> scratch;
            const void* from = reinterpret_cast<const void*>(index_addr);
            if (!Buf::Readable(index_addr, bytes)) {
                scratch.resize(bytes);
                from = scratch.data();
                if (!Read(index_addr, scratch.data(), bytes)) {
                    from = nullptr;
                }
            }
            if (!from) {
                index_copy = {};
                index_unreadable = true;
                return vertex_end;
            }
            std::memcpy(index_copy.data, from, bytes);
            u32 top = 0;
            if (isize_ == 2) {
                const auto* p = static_cast<const std::uint16_t*>(from);
                for (u32 i = 0; i < count; ++i) {
                    top = p[i] != 0xffff ? std::max<u32>(top, p[i]) : top;
                }
            } else {
                const auto* p = static_cast<const u32*>(from);
                for (u32 i = 0; i < count; ++i) {
                    top = p[i] != 0xffffffffu ? std::max(top, p[i]) : top;
                }
            }
            vertex_end = top + 1;
        }
        return vertex_end;
    });
    if (index_unreadable) {
        skipped_indices.fetch_add(1, std::memory_order_relaxed);
        return;
    }
    if (!vi.ok) {
        skipped_vertices.fetch_add(1, std::memory_order_relaxed);
        return;
    }
    lap(SecVertices);

    // attachments; a sampled target cannot be a color attachment of the same draw, and a sampled
    // depth target is bound read-only (or, when the draw writes depth, not at all, as the port)
    Gpu::Pass pass;
    const u32 dctl = R<u32>(ctx + CtxDepthStencilControl);
    const bool zwrite = (dctl >> 2) & 1;
    for (int i = 0; i < 8; ++i) {
        pass.color[i] = colors[i] ? &colors[i]->img : nullptr;
    }
    pass.depth = depth_target ? &depth_target->img : nullptr;
    const Target* depth_ro = nullptr;
    // a depth copy's destination that still holds the depth: the depth target itself, its depth
    // read-only (its stencil may still be written), when the draw writes no depth
    const bool swrite = depth_target && depth_target->img.stencil && (dctl & 1) &&
                        ((R<u32>(ctx + CtxStencilControl) >> 16) & 0xff);
    const Target* twin = nullptr;
    for (StageRes* res : {&vres, &pres}) {
        for (Slot& slot : res->slots) {
            Target* t = slot.target;
            if (!t) {
                continue;
            }
            if (depth_target && !depth_twins.empty()) {
                for (const auto& [dst, src] : depth_twins) {
                    if (dst == t && (zwrite || src != depth_target)) {
                        static std::atomic<int> told{0};
                        if (told.fetch_add(1, std::memory_order_relaxed) < 6) {
                            std::printf("Native Vulkan: depth copy %s sampled by %s not read from "
                                        "the depth target: depth write %d, other depth target %d\n",
                                        Gpu::Describe(&t->img).c_str(),
                                        ps ? ps->name.c_str() : "-", zwrite, src != depth_target);
                        }
                        break;
                    }
                    if (dst == t) {
                        twin = t;
                        slot.target = t = depth_target;
                        // as a depth target bound directly: its own view, the channel order left
                        // to the shader
                        const std::size_t i = &slot - res->slots;
                        res->swz[i] = res->view_swz[i];
                        res->view_swz[i] = 0;
                        break;
                    }
                }
            }
            if (std::find(colors, colors + 8, t) != colors + 8) {
                color_feedback.fetch_add(1, std::memory_order_relaxed);
                slot.target = nullptr;
            } else if (t == depth_target) {
                if (zwrite) {
                    pass.depth = nullptr;
                    depth_dropped.fetch_add(1, std::memory_order_relaxed);
                } else {
                    pass.depth_read_only = true;
                    pass.stencil_written = swrite;
                    depth_ro = t;
                    depth_read_only.fetch_add(1, std::memory_order_relaxed);
                }
            }
        }
    }
    for (int i = 0; i < 8; ++i) {
        if (colors[i]) {
            ForgetTwin(colors[i]); // drawn to
        }
    }
    if (!pass.depth) {
        depth_ro = nullptr;
        pass.depth_read_only = false;
        pass.stencil_written = false;
    }

    // pipeline
    PipelineState st;
    st.vs = &vs;
    st.vs_module = Variant(vs, vi.uint_mask, vi.sint_mask);
    st.ps = ps;
    st.no_blur = ps && ps->no_blur_module && BbSettings::Get().game_patches[1];
    st.gs = gs;
    for (u32 i = 0; i < 8; ++i) {
        if (pass.color[i]) {
            st.colors[i] = pass.color[i]->format;
            st.color_count = i + 1;
        }
    }
    if (pass.depth) {
        st.depth = pass.depth->format;
        st.stencil = pass.depth->stencil;
        st.depth_read_only = pass.depth_read_only && !pass.stencil_written; // no depth write either way
    }
    st.blend = R<u32>(ctx + CtxBlendControl);
    // the write mask names the shader's (logical) channels, which is the order the native targets
    // keep; shadPS4 moves it to the swapped memory order only because its images hold that order
    st.mask = R<u32>(ctx + CtxRtMask);
    st.dctl = dctl;
    st.refmask = R<u32>(ctx + CtxStencilControl);
    st.sops = R<u32>(ctx + CtxStencilOpControl);
    st.setup = R<u32>(ctx + CtxPrimSetup);
    st.bias = (st.setup >> 11) & 3;
    const u32 prim = R<u32>(ctx + CtxPrimType);
    if (prim > 6 && logged_prims.insert(prim).second) {
        std::printf("Native Vulkan: primitive type %u (drawn as a triangle list, as the port)\n", prim);
    }
    st.topology = Topology(prim);
    st.vertices = &vi;
    if (!st.vs_module) {
        skipped_pipeline.fetch_add(1, std::memory_order_relaxed);
        return;
    }
    const u64 key = st.Key();
    pipeline_keys.insert(key);
    const VkPipelineLayout layout = PipelineLayout(vs, ps, gs);
    auto found = pipelines.find(key);
    if (found == pipelines.end() && compiling.count(key)) {
        TakeCompiled();
        found = pipelines.find(key);
    }
    VkPipeline pipeline = VK_NULL_HANDLE;
    if (found != pipelines.end()) {
        pipeline = found->second;
    } else if (!compiling.count(key)) {
        if (!layout) {
            pipelines[key] = VK_NULL_HANDLE;
        } else {
            Remember(key, st, vi);
            if (async_pipelines) {
                Enqueue(key, st, layout);
            } else {
                pipeline = pipelines[key] = MakePipeline(st, layout);
            }
        }
    }
    if (!pipeline && compiling.count(key)) {
        Hurry(key);
        if (pipeline_wait_ms && WaitForCompile(key)) {
            pipeline = pipelines[key];
        } else {
            skipped_compiling.fetch_add(1, std::memory_order_relaxed);
            return;
        }
    }
    if (!pipeline) {
        skipped_pipeline.fetch_add(1, std::memory_order_relaxed);
        return;
    }

    lap(SecPipeline);
    DrawPacket& d = Push(Op::Draw, open_batch->draws); // value-initialized
    Ref* const vcb = d.cb[0];
    Ref* const pcb = d.cb[1];
    Ref* const gcb = d.cb[2];
    const StageRes gres{}; // the geometry shader samples nothing (as the port binds it)
    // a draw given up from here is left in the batch as nothing to record
    auto drop = [&] { d.pipeline = VK_NULL_HANDLE; };
    const float render_scale = pass.depth && depth_target ? depth_target->scale :
                                colors[0] ? colors[0]->scale : 1.0f;
    if (!StageConstants(0, vsh, vcb) || !InfoConstants(0, vs, vres, vi.vin, &vcb[13], render_scale) ||
        (ps && (!StageConstants(1, psh, pcb) || !InfoConstants(1, *ps, pres, nullptr, &pcb[13], render_scale))) ||
        (gs && (!StageConstants(2, gsh, gcb) || !InfoConstants(2, *gs, gres, nullptr, &gcb[13], render_scale)))) {
        skipped_memory.fetch_add(1, std::memory_order_relaxed);
        drop();
        return;
    }
    lap(SecConstants);
    Ref index_ref{};
    vk::IndexType index_type = vk::IndexType::eUint32;
    u32 index_count = count;
    const u32 isize = R<u32>(ctx + CtxIndexSize) == 2 ? 2 : 4;
    if (prim == 5 || prim == 6) { // fans and quads: triangle-list indices made here
        generated_index_draws.fetch_add(1, std::memory_order_relaxed);
        auto src = [&](u32 i) -> u32 {
            if (!indexed) {
                return i;
            }
            return isize == 2 ? R<std::uint16_t>(index_addr + i * 2) : R<u32>(index_addr + i * 4);
        };
        std::vector<u32> gen;
        if (prim == 5) {
            for (u32 i = 1; i + 1 < count; ++i) {
                gen.insert(gen.end(), {src(0), src(i), src(i + 1)});
            }
        } else {
            for (u32 i = 0; i + 3 < count; i += 4) {
                gen.insert(gen.end(), {src(i), src(i + 1), src(i + 2), src(i), src(i + 2), src(i + 3)});
            }
        }
        if (gen.empty()) {
            drop();
            return;
        }
        const Ref span = Stage(gen.size() * 4, 4);
        std::memcpy(span.data, gen.data(), gen.size() * 4);
        ib_copy_bytes.fetch_add(gen.size() * 4, std::memory_order_relaxed);
        index_ref = span;
        index_count = u32(gen.size());
        indexed = true;
    } else if (indexed) {
        ib_draws.fetch_add(1, std::memory_order_relaxed);
        const u64 bytes = u64(count) * isize;
        const u64 ib = Q(ctx + CtxIndexBuffer);
        const u64 ib_base = ib ? Q(ib + 8) : 0;
        const u32 ib_size = ib ? R<u32>(ib) : 0;
        // the whole engine index buffer when the draw's indices lie in it (one window for all
        // its draws), else just the draw's indices
        const bool inside = ib_base && index_addr >= ib_base && index_addr + bytes <= ib_base + ib_size;
        const Geo::Binding g = inside ? Geo::Use(ib_base, ib_size) : Geo::Binding{};
        // imported only when the resident copy and the copy made for the vertex range are not
        // used
        const Buf::Slice s = (g.buffer && (index_addr - ib_base) % isize == 0) || index_copy.data || force_copy
                                 ? Buf::Slice{}
                             : inside ? Buf::Import(ib_base, ib_size)
                                      : Buf::Import(index_addr, bytes);
        const u64 offset = s.offset + (inside ? index_addr - ib_base : 0);
        if (g.buffer && (index_addr - ib_base) % isize == 0) {
            ib_resident.fetch_add(1, std::memory_order_relaxed);
            index_ref = Ref{.buffer = g.buffer, .offset = g.offset + (index_addr - ib_base)};
        } else if (index_copy.data) {
            ib_copy_bytes.fetch_add(bytes, std::memory_order_relaxed);
            index_ref = index_copy;
        } else if (s.buffer && offset % isize == 0) {
            ib_in_place.fetch_add(1, std::memory_order_relaxed);
            index_ref = Ref{.buffer = s.buffer, .offset = offset};
        } else {
            // a plain copy from memory known readable (Read is a system call, for the rest)
            const Ref span = Stage(bytes, 4);
            if (Buf::Readable(index_addr, bytes)) {
                std::memcpy(span.data, reinterpret_cast<const void*>(index_addr), bytes);
            } else if (!Read(index_addr, span.data, bytes)) {
                skipped_indices.fetch_add(1, std::memory_order_relaxed);
                drop();
                return;
            }
            ib_copy_bytes.fetch_add(bytes, std::memory_order_relaxed);
            index_ref = span;
        }
        index_type = isize == 2 ? vk::IndexType::eUint16 : vk::IndexType::eUint32;
    }
    lap(SecIndices);

    // viewport and scissor: the engine counts y from the bottom of the target (the shadow
    // cascades of the 2048x8192 atlas are at y 6144, 4096, 2048); a negative height flips y as
    // in D3D
    ViewportI vp = R<ViewportI>(ctx + CtxViewport);
    const auto scaled = [render_scale](s32 v) { return s32(std::lround(v * render_scale)); };
    vp.x = scaled(vp.x); vp.y = scaled(vp.y); vp.w = scaled(vp.w); vp.h = scaled(vp.h);
    const u32 target_h = pass.depth ? pass.depth->height
                         : pass.color[0] ? pass.color[0]->height
                                         : 0;
    // the rendering area: the smallest attachment (as Gpu::Render)
    u32 area_w = ~0u, area_h = ~0u;
    for (const Gpu::Image* c : pass.color) {
        if (c) {
            area_w = std::min(area_w, c->width);
            area_h = std::min(area_h, c->height);
        }
    }
    if (pass.depth) {
        area_w = std::min(area_w, pass.depth->width);
        area_h = std::min(area_h, pass.depth->height);
    }
    const s32 top = target_h && vp.y + vp.h <= s32(target_h) ? s32(target_h) - vp.y - vp.h : vp.y;
    d.viewport = vk::Viewport{float(vp.x), float(top + vp.h), float(vp.w), -float(vp.h),
                              std::clamp(vp.zmin, 0.0f, 1.0f), std::clamp(vp.zmax, 0.0f, 1.0f)};
    // drawing outside the rendering area is undefined in Vulkan: the scissor stays inside it
    s32 x0 = 0, y0 = 0, x1 = s32(area_w), y1 = s32(area_h);
    if (R<u8>(ctx + CtxScissorEnabled)) {
        // bottom-up too (the GUI clips the sliding values of its option selectors with it)
        ViewportI sc = R<ViewportI>(ctx + CtxScissor);
        sc.x = scaled(sc.x); sc.y = scaled(sc.y); sc.w = scaled(sc.w); sc.h = scaled(sc.h);
        const s32 sy = target_h ? s32(target_h) - sc.y - sc.h : sc.y;
        x0 = std::clamp(sc.x, 0, x1);
        y0 = std::clamp(sy, 0, y1);
        x1 = std::clamp(sc.x + sc.w, x0, x1);
        y1 = std::clamp(sy + sc.h, y0, y1);
    }
    d.scissor = vk::Rect2D{{x0, y0}, {u32(x1 - x0), u32(y1 - y0)}};
    // the engine's packed rasterizer state (ctx+0x190): bit 4 sign + bits 5-30 polygon offset
    // scale (1/16 units), bits 31-62 the offset (float bits)
    if (st.bias) {
        const u64 rkey = Q(ctx + CtxRasterState);
        d.bias_slope = float((rkey >> 5) & 0x3ffffff) * ((rkey & 0x10) ? -1.0f : 1.0f) / 16.0f;
        const u32 obits = u32(rkey >> 31);
        float units;
        std::memcpy(&units, &obits, 4);
        d.bias_units = float(s32(units));
    }
    const bool uses_opval = (st.sops & 0xf) == 4 || ((st.sops >> 4) & 0xf) == 4 ||
                            ((st.sops >> 8) & 0xf) == 4;
    d.stencil_ref = uses_opval ? st.refmask >> 24 : st.refmask & 0xff;
    d.vertex_key = vi.key;
    d.binding_count = u32(std::min<std::size_t>(vi.bindings.size(), 17));
    d.attribute_count = u32(std::min<std::size_t>(vi.attributes.size(), 32));
    std::copy_n(vi.bindings.begin(), d.binding_count, d.bindings);
    std::copy_n(vi.attributes.begin(), d.attribute_count, d.attributes);
    std::copy(std::begin(vi.buffers), std::end(vi.buffers), d.vb);
    d.indexed = indexed;
    d.ib = index_ref;
    d.ib_type = index_type;
    d.count = indexed ? index_count : count;
    d.vs = &vs;
    d.ps = ps;
    d.gs = gs;
    d.res[0] = vres;
    d.res[1] = pres;
    if (gs) {
        d.res[2] = gres;
    }
    d.pass = pass;
    d.depth_ro = depth_ro;
    // depth writes need the depth test on (DB_DEPTH_CONTROL Z_ENABLE, Z_WRITE_ENABLE), stencil
    // writes the stencil test and a write mask
    d.writes_z = pass.depth && !pass.depth_read_only && ((dctl >> 1) & 1) && ((dctl >> 2) & 1);
    d.writes_depth = d.writes_z ||
                     (pass.depth && (!pass.depth_read_only || pass.stencil_written) && st.stencil &&
                      (dctl & 1) && ((st.refmask >> 16) & 0xff));
    d.twin = twin;
    if (d.writes_z) {
        ForgetTwin(depth_target); // the copies took the depth only: stencil writes keep them
    }
    d.layout = layout;
    d.pipeline = pipeline;
    NativeTemporal(ctx, d, colors, depth_target, count);
    lap(SecPacket);
}

/// Ring bytes of a captured Ref (the recorder). False: the ring could not take them.
bool ToRing(Ref& r) {
    if (!r.data) {
        return true;
    }
    // the same captured bytes (constants reused at capture) go up once per batch and command
    // buffer: a small table of the last uploads by address
    struct Uploaded {
        u64 seq = 0, serial = 0;
        const u8* data = nullptr;
        u64 size = 0;
        VkBuffer buffer = VK_NULL_HANDLE;
        u64 offset = 0;
    };
    static Uploaded uploaded[64];
    Uploaded& u = uploaded[(reinterpret_cast<std::uintptr_t>(r.data) >> 4) & 63];
    if (u.data == r.data && u.size == r.size && u.seq == recording_seq && u.serial == Gpu::Serial()) {
        ring_reused.fetch_add(1, std::memory_order_relaxed);
        r.buffer = u.buffer;
        r.offset = u.offset;
        r.data = nullptr;
        return true;
    }
    const Gpu::Span span = Gpu::Upload(r.size, r.align);
    if (!span.data) {
        return false;
    }
    std::memcpy(span.data, r.data, r.size);
    u = Uploaded{recording_seq, Gpu::Serial(), r.data, r.size, span.buffer, span.offset};
    r.buffer = span.buffer;
    r.offset = span.offset;
    r.data = nullptr;
    return true;
}

/// A pixel shader that samples copies of its own targets at its own pixel reads the targets
/// themselves instead (a feedback loop), and the copies are not made. Their destinations then
/// hold something older until a whole copy or clear covers them: a read before that is counted
/// (stale_reads), which would show a destination something else reads too.
void ReadInPlace(DrawPacket& d) {
    for (Slot& slot : d.res[1].slots) {
        Target* const b = slot.target;
        if (!b) {
            continue;
        }
        const auto it = std::find_if(pending_copies.begin(), pending_copies.end(),
                                     [&](const CopyPacket& q) { return q.dst == b; });
        if (it == pending_copies.end()) {
            continue;
        }
        const CopyPacket p = *it;
        Target* const a = p.src;
        u32 at = 8;
        for (u32 c = 0; c < 8; ++c) {
            if (d.pass.color[c] == &a->img) {
                at = c;
            }
        }
        if (at == 8 || p.from_depth || p.sx || p.dx || p.s_top || p.d_top ||
            p.w != a->img.width || p.h != a->img.height || b->img.width != a->img.width ||
            b->img.height != a->img.height || b->img.format != a->img.format ||
            b->comp_swap != a->comp_swap ||
            !(a->img.format == vk::Format::eR8G8B8A8Unorm || a->img.format == vk::Format::eR8G8Unorm)) {
            continue;
        }
        pending_copies.erase(it);
        for (Slot& other : d.res[1].slots) {
            if (other.target == b) {
                other.target = a;
            }
        }
        d.pass.feedback |= u8(1u << at);
        if (std::find(stale_copies.begin(), stale_copies.end(), &b->img) == stale_copies.end()) {
            stale_copies.push_back(&b->img);
        }
        copies_in_place.fetch_add(1, std::memory_order_relaxed);
        if (Gpu::Tracing()) {
            Gpu::Trace("  read %s in place (copy to %s not made)\n", Gpu::Describe(&a->img).c_str(),
                       Gpu::Describe(&b->img).c_str());
        }
    }
}

/// Records a captured draw (the recorder thread).
void RecordDraw(DrawPacket& d) {
    if (!d.pipeline) {
        return; // given up while it was captured
    }
    lap.Start();
    // pending copies this draw reads or writes over are made first (before the ring is used)
    if (feedback_loops && d.ps && d.ps->reads_own_pixel && !pending_copies.empty()) {
        ReadInPlace(d);
    }
    if (d.twin && DropCopyInto(&d.twin->img)) {
        // sampled as the depth target instead: the copy's destination misses it
        copies_twinned.fetch_add(1, std::memory_order_relaxed);
        if (std::find(stale_copies.begin(), stale_copies.end(), &d.twin->img) == stale_copies.end()) {
            stale_copies.push_back(&d.twin->img);
        }
        if (Gpu::Tracing()) {
            Gpu::Trace("  %s read as the depth target (copy not made)\n",
                       Gpu::Describe(&d.twin->img).c_str());
        }
    }
    // DLSS before the ring is used (a new DLSS feature submits what was recorded)
    if (d.upscale) {
        UpscaleForDisplay(d);
    }
    if (!pending_copies.empty()) {
        for (const StageRes* res : {&d.res[0], &d.res[1]}) {
            for (const Slot& slot : res->slots) {
                if (slot.target) {
                    BeforeRead(&slot.target->img);
                }
            }
        }
        for (const Gpu::Image* c : d.pass.color) {
            if (c) {
                BeforeWrite(c);
            }
        }
        if (d.pass.depth) {
            // a depth attachment only tested against is read
            if (d.writes_z) {
                BeforeWrite(d.pass.depth);
            } else if (d.writes_depth) {
                BeforeStencilWrite(d.pass.depth);
            } else {
                BeforeRead(d.pass.depth);
            }
        }
    }
    // everything taken from the upload ring first: a full ring submits early, which ends the
    // command buffer, so nothing may be bound before
    bool ok = true;
    for (auto& stage : d.cb) {
        for (Ref& r : stage) {
            ok = ok && ToRing(r);
        }
    }
    for (Ref& r : d.vb) {
        ok = ok && ToRing(r);
    }
    if (d.indexed) {
        ok = ok && ToRing(d.ib);
    }
    if (!ok) {
        skipped_memory.fetch_add(1, std::memory_order_relaxed);
        return;
    }
    lap(SecRing);
    // layouts of the sampled targets, then the pass
    for (const StageRes* res : {&d.res[0], &d.res[1]}) {
        for (const Slot& slot : res->slots) {
            if (slot.target && slot.target != d.depth_ro && !InPlace(d.pass, slot.target)) {
                Gpu::Use(const_cast<Target*>(slot.target)->img, vk::ImageLayout::eShaderReadOnlyOptimal);
            }
        }
    }
    Gpu::Render(d.pass);
    if (Gpu::Tracing()) {
        std::string sampled;
        for (const StageRes* res : {&d.res[0], &d.res[1]}) {
            for (const Slot& slot : res->slots) {
                if (slot.target) {
                    sampled += " " + Gpu::Describe(&slot.target->img);
                }
            }
        }
        if (!sampled.empty()) {
            Gpu::Trace("    draw samples%s\n", sampled.c_str());
        }
    }
    if (!Gpu::Rendering()) {
        skipped_pipeline.fetch_add(1, std::memory_order_relaxed);
        return;
    }
    lap(SecPass);
    const ShaderInfo* ps = d.ps;
    const ShaderInfo* gs = d.gs;
    const vk::DescriptorSet vset = StageSet(*d.vs, d.res[0], d.depth_ro, &d.pass);
    // set 1 is bound even without a PS when the GS's set 2 follows it (an empty set)
    const vk::DescriptorSet pset = ps   ? StageSet(*ps, d.res[1], d.depth_ro, &d.pass)
                                   : gs ? Gpu::AllocateSet(empty_set_layout)
                                        : vk::DescriptorSet{};
    const vk::DescriptorSet gset = gs ? StageSet(*gs, d.res[2], nullptr) : vk::DescriptorSet{};
    if (!vset || ((ps || gs) && !pset) || (gs && !gset)) {
        skipped_memory.fetch_add(1, std::memory_order_relaxed);
        return;
    }
    // the constant buffers' ring offsets, by set and then binding (PipelineLayout keeps the
    // count within the device's limit)
    u32 offsets[64];
    u32 offset_count = 0;
    const VkBuffer ubo = Gpu::UniformBuffer();
    const u32 zero = u32(Gpu::ZeroUniform());
    auto add_offsets = [&](const ShaderInfo& s, const Ref* cbs) {
        for (const u32 slot : s.ubo_slots) {
            if (offset_count < 64) {
                offsets[offset_count++] =
                    slot < 14 && cbs[slot].buffer == ubo ? u32(cbs[slot].offset) : zero;
            }
        }
    };
    add_offsets(*d.vs, d.cb[0]);
    if (ps) {
        add_offsets(*ps, d.cb[1]);
    }
    if (gs) {
        add_offsets(*gs, d.cb[2]);
    }

    lap(SecSets);
    const vk::CommandBuffer cmd = Gpu::Cmd();
    bound.Sync();
    if (bound.pipeline != d.pipeline) {
        cmd.bindPipeline(vk::PipelineBindPoint::eGraphics, d.pipeline);
        bound.pipeline = d.pipeline;
    } else {
        state_skips.fetch_add(1, std::memory_order_relaxed);
    }
    const vk::DescriptorSet sets[3] = {vset, pset, gset};
    cmd.bindDescriptorSets(vk::PipelineBindPoint::eGraphics, d.layout, 0, gs ? 3 : ps ? 2 : 1, sets,
                           offset_count, offsets);
    if (std::memcmp(&bound.viewport, &d.viewport, sizeof(d.viewport)) != 0) {
        cmd.setViewport(0, d.viewport);
        bound.viewport = d.viewport;
    }
    if (bound.scissor != d.scissor) {
        cmd.setScissor(0, d.scissor);
        bound.scissor = d.scissor;
    }
    if (bound.bias[0] != d.bias_units || bound.bias[1] != d.bias_slope) {
        cmd.setDepthBias(d.bias_units, 0.0f, d.bias_slope);
        bound.bias[0] = d.bias_units;
        bound.bias[1] = d.bias_slope;
    }
    if (bound.stencil_ref != d.stencil_ref) {
        cmd.setStencilReference(vk::StencilFaceFlagBits::eFrontAndBack, d.stencil_ref);
        bound.stencil_ref = d.stencil_ref;
    }
    // the vertex layout key covers the bindings and attributes (+1: never 0, the unset value)
    if (dynamic_vertex_input && bound.vertex_key != d.vertex_key + 1) {
        cmd.setVertexInputEXT(vk::ArrayProxy<const vk::VertexInputBindingDescription2EXT>(d.binding_count, d.bindings),
                              vk::ArrayProxy<const vk::VertexInputAttributeDescription2EXT>(d.attribute_count, d.attributes));
        bound.vertex_key = d.vertex_key + 1;
    }
    for (u32 k = 0; k < d.binding_count; ++k) {
        const u32 binding = d.bindings[k].binding;
        const VkBuffer buffer = binding == ZeroBinding ? Gpu::ConstantVertices()
                                : binding >= 16              ? VK_NULL_HANDLE
                                                             : d.vb[binding].buffer;
        const u64 offset = binding == ZeroBinding || binding >= 16 ? 0 : d.vb[binding].offset;
        if (binding < 16 && bound.vb[binding] == buffer && bound.vb_offset[binding] == offset && buffer) {
            continue;
        }
        const vk::Buffer vb{buffer};
        const vk::DeviceSize vo = offset;
        cmd.bindVertexBuffers(binding, 1, &vb, &vo);
        if (binding < 16) {
            bound.vb[binding] = buffer;
            bound.vb_offset[binding] = offset;
        }
    }
    if (Gpu::Tracing()) { // each draw timed on its own
        Gpu::Mark(Gpu::Work::Draw, 0, 0, {}, (d.ps ? d.ps : d.vs)->name.c_str());
    }
    if (d.indexed) {
        if (bound.ib != d.ib.buffer || bound.ib_offset != d.ib.offset || bound.ib_type != d.ib_type) {
            cmd.bindIndexBuffer(d.ib.buffer, d.ib.offset, d.ib_type);
            bound.ib = d.ib.buffer;
            bound.ib_offset = d.ib.offset;
            bound.ib_type = d.ib_type;
        }
        cmd.drawIndexed(d.count, 1, 0, 0, 0);
    } else {
        cmd.draw(d.count, 1, 0, 0);
    }
    Gpu::NoteDraw();
    drawn.fetch_add(1, std::memory_order_relaxed);
    lap(SecRecord);
}

// ------------------------------------------------------------------ the game's side of a capture
/// A free capture (the game's thread): waits while the capture thread is a whole pool behind.
Capture& TakeCapture() {
    std::unique_lock lk(capture_mutex);
    if (capture_free.empty()) {
        Timer waited(capture_wait_ns);
        ++free_waiters;
        capture_free_cv.wait(lk, [] { return !capture_free.empty(); });
        --free_waiters;
    }
    Capture* c = capture_free.back(); // the one freed last: likeliest still in the caches
    capture_free.pop_back();
    c->used = 0;
    c->cb_count[0] = c->cb_count[1] = c->cb_count[2] = 0;
    return *c;
}

/// Hands `c` to the capture thread; its number in the order.
u64 Hand(Capture& c) {
    u64 n;
    {
        std::lock_guard lk(capture_mutex);
        capture_queue.push_back(&c);
        n = ++captures_handed;
    }
    capture_cv.notify_one();
    return n;
}

/// Waits until the capture thread has taken capture `n` (all of them: the last handed over).
void WaitCaptured(u64 n = 0) {
    if (!n) {
        std::lock_guard lk(capture_mutex);
        n = captures_handed;
    }
    if (captures_done.load(std::memory_order_acquire) >= n) {
        return;
    }
    Timer waited(capture_wait_ns);
    done_waiters.fetch_add(1, std::memory_order_seq_cst);
    for (u64 v; (v = captures_done.load(std::memory_order_seq_cst)) < n;) {
        captures_done.wait(v, std::memory_order_seq_cst);
    }
    done_waiters.fetch_sub(1, std::memory_order_seq_cst);
}

/// Copies `size` bytes of the engine object at the context's pointer at `field` into `to`, and
/// points the copied context at the copy.
void Keep(Capture& c, u64 field, u8* to, std::size_t size) {
    const u64 p = Q(u64(c.ctx) + field);
    if (!p) {
        return;
    }
    std::memcpy(to, reinterpret_cast<const void*>(p), size);
    const u64 copy = u64(to);
    std::memcpy(c.ctx + field, &copy, 8);
}

/// The context and the render targets it binds (the color ones, the depth one).
void KeepContext(Capture& c, u64 ctx, bool colors, bool depth) {
    std::memcpy(c.ctx, reinterpret_cast<const void*>(ctx), CtxBytes);
    for (int i = 0; colors && i < 8; ++i) {
        Keep(c, CtxColorTargets + i * 8, c.color_targets[i], ColorTargetBytes);
    }
    if (depth) {
        Keep(c, CtxDepthTarget, c.depth_target, DepthTargetBytes);
    }
}

/// The T#s of a stage's texture slots (`field`: CtxVsTextures or CtxPsTextures), each checked
/// readable once.
void KeepTextures(Capture& c, u64 field, u32 (&to)[16][8]) {
    thread_local u64 good[256]{};
    for (int slot = 0; slot < 16; ++slot) {
        const u64 at = u64(c.ctx) + field + slot * 8;
        const u64 t = Q(at);
        if (!t) {
            continue;
        }
        u64& g = good[(t >> 5 ^ t >> 13) & 255];
        if (g != t) {
            if (!Read(t, to[slot], sizeof(to[slot]))) {
                continue; // the capture thread finds it unreadable too
            }
            g = t;
        } else {
            std::memcpy(to[slot], reinterpret_cast<const void*>(t), sizeof(to[slot]));
        }
        const u64 copy = u64(to[slot]);
        std::memcpy(c.ctx + field + slot * 8, &copy, 8);
    }
}

/// A stage's constant buffers, as StageConstants reads them.
void CaptureConstants(Capture& c, u32 stage, u64 shader) {
    const u64 hdr = shader ? Q(shader + ShHeader) : 0;
    if (!hdr) {
        return;
    }
    const s32 n = R<s32>(hdr + HdrCbMemory);
    const u64 mem = Q(hdr + HdrCbMemory + 0x10), size_of = Q(hdr + HdrCbSize + 0x10),
              idx = Q(hdr + HdrCbIndex + 0x10);
    for (s32 k = 0; k < n && k < 16; ++k) {
        const u64 data = Q(mem + k * 8);
        const u32 size = u32(R<u64>(size_of + k * 8));
        const u32 slot = R<u32>(idx + k * 4);
        if (slot >= 13 || !data || !size || size > 65536) {
            continue;
        }
        if (c.bytes.size() < c.used + size) {
            c.bytes.resize(std::max<std::size_t>(c.used + size, c.bytes.size() * 2));
        }
        std::memcpy(c.bytes.data() + c.used, reinterpret_cast<const void*>(data), size);
        c.cbs[stage][c.cb_count[stage]++] = Capture::Cb{slot, size, c.used};
        c.used += size;
    }
}

/// The stream slots a vertex shader's inputs come from (FetchVertices' matching, for every input
/// element of its header), kept per shader and vertex formats: the engine's vertex formats and
/// shader headers do not change.
u32 StreamSlots(u64 ctx, u64 vsh) {
    struct Known {
        u64 vsh = 0;
        u64 vf[15]{};
        u32 slots = 0;
    };
    thread_local std::array<Known, 64> known;
    u64 vf[15];
    u64 h = vsh;
    for (int slot = 0; slot < 15; ++slot) {
        vf[slot] = Q(ctx + CtxVertexFormats + slot * 8);
        h = (h ^ vf[slot]) * 0x100000001b3ull;
    }
    Known& k = known[(h ^ h >> 29) & 63];
    if (k.vsh == vsh && std::equal(vf, vf + 15, k.vf)) {
        return k.slots;
    }
    const u64 hdr = Q(vsh + ShHeader);
    const s32 nin = hdr ? R<s32>(hdr + HdrInputElements) : 0;
    const u64 ins = hdr ? Q(hdr + HdrInputElements + 0x10) : 0;
    u32 slots = 0;
    for (s32 i = 0; ins && i < nin && i < 64; ++i) {
        const u32 usage = R<u32>(ins + i * 12), uidx = R<u32>(ins + i * 12 + 4);
        for (int slot = 0; slot < 15; ++slot) {
            const u64 el = vf[slot] ? Q(vf[slot] + 0x18) : 0, fm = vf[slot] ? Q(vf[slot] + 0x28) : 0;
            bool found = false;
            for (int e = 0; el && fm && e < 32 && R<u8>(el + e * 12) != ','; ++e) {
                if (R<u8>(el + e * 12 + 4) == usage && R<u8>(el + e * 12 + 5) == uidx) {
                    found = true;
                    break;
                }
            }
            if (found) {
                slots |= 1u << slot;
                break;
            }
        }
    }
    k.vsh = vsh;
    std::copy(vf, vf + 15, k.vf);
    k.slots = slots;
    return slots;
}

// ------------------------------------------------------------------ clears and copies
/// kClearRenderTarget(ctx, flags, float4* color, stencil, float depth): flags 1 color (every
/// bound target), 2 depth, 4 stencil. Runs before the engine's own clear.
void ClearFrom(u64 ctx, u32 flags, const float* color, u32 stencil, float depth) {
    ObserveScene(ctx, true);
    clears.fetch_add(1, std::memory_order_relaxed);
    if (flags & 6) {
        if (const u64 dh = Q(ctx + CtxDepthTarget)) {
            if (Target* d = DepthTarget(dh)) {
                ForgetTwin(d);
                ClearPacket& c = Push(Op::Clear, open_batch->clears);
                c.target = d;
                c.depth = flags & 2;
                c.z = depth;
                c.stencil = flags & 4;
                c.s = stencil & 0xff;
            }
        }
    }
    if ((flags & 1) && color) {
        for (int i = 0; i < 8; ++i) {
            if (const u64 h = Q(ctx + CtxColorTargets + i * 8)) {
                if (Target* t = ColorTarget(h)) {
                    ForgetTwin(t);
                    ClearPacket& c = Push(Op::Clear, open_batch->clears);
                    c.target = t;
                    c.color = true;
                    std::memcpy(c.c, color, sizeof(c.c));
                }
            }
        }
    }
    EndOp();
}

/// kClearRenderTarget's hook. With BB_VK_ALONE=1 the clear done here replaces the engine's (its
/// compute clear would only write shadPS4's images, which nothing shows); BB_VK_ALONE_CLEARS=1:
/// the engine's runs too, as before.
__attribute__((sysv_abi)) bool OnClear(u64 ctx, u32 flags, const float* color, u32 stencil,
                                       float depth) {
    if (!drawing || !ctx) {
        clears_to_engine.fetch_add(1, std::memory_order_relaxed);
        return false;
    }
    static const bool engine_too = [] {
        const char* env = std::getenv("BB_VK_ALONE_CLEARS");
        return env && env[0] == '1';
    }();
    const bool replace = alone.load(std::memory_order_relaxed) && !engine_too;
    if (!replace) {
        clears_to_engine.fetch_add(1, std::memory_order_relaxed);
    }
    Timer timer(clear_ns);
    if (!capture_thread) {
        std::lock_guard lk(mutex);
        ClearFrom(ctx, flags, color, stencil, depth);
        return replace;
    }
    Capture& c = TakeCapture();
    c.kind = Capture::Kind::Clear;
    c.flags = flags;
    c.stencil = stencil;
    c.depth = depth;
    c.has_color = color != nullptr;
    if (color) {
        std::memcpy(c.color, color, sizeof(c.color));
    }
    KeepContext(c, ctx, (flags & 1) && color, flags & 6);
    Hand(c);
    return replace;
}

/// A pending whole copy from `t`, which a clear is about to cover all over, goes by swapping the
/// two targets' images instead: the destination takes the source's image as it is (what the copy
/// would have made), the source the destination's old one, which the clear covers. True when it
/// did (the only pending copy from `t`, same size, format and channel order).
bool SwapForClear(Target* t) {
    std::size_t at = pending_copies.size();
    for (std::size_t i = 0; i < pending_copies.size(); ++i) {
        if (pending_copies[i].src != t) {
            continue;
        }
        if (at != pending_copies.size()) {
            return false; // two copies read it: made as copies
        }
        at = i;
    }
    if (at == pending_copies.size()) {
        return false;
    }
    const CopyPacket c = pending_copies[at];
    Target* const d = c.dst;
    if (c.from_depth || d == t || c.sx || c.dx || c.s_top || c.d_top || c.w != t->img.width ||
        c.h != t->img.height || d->img.width != t->img.width || d->img.height != t->img.height ||
        d->img.format != t->img.format || d->comp_swap != t->comp_swap) {
        return false;
    }
    pending_copies.erase(pending_copies.begin() + at);
    FlushCopiesFrom(&d->img); // copies reading the destination's present contents go first
    DropCopyInto(&t->img);    // the clear covers it
    Gpu::EndRendering();      // neither image may stay attached to an open pass
    std::swap(t->img, d->img);
    std::swap(t->allocation, d->allocation);
    std::swap(t->view, d->view);
    std::swap(t->view_array, d->view_array);
    copies_swapped.fetch_add(1, std::memory_order_relaxed);
    if (Gpu::Tracing()) {
        Gpu::Trace("  swap %s <-> %s (in place of a copy)\n", Gpu::Describe(&t->img).c_str(),
                   Gpu::Describe(&d->img).c_str());
    }
    return true;
}

void RunClear(const ClearPacket& c) {
    const bool whole = c.color || (c.depth && (c.stencil || !c.target->img.stencil));
    if (whole) {
        Covered(&c.target->img);
    }
    if (!c.color && !c.depth) {
        BeforeStencilWrite(&c.target->img);
    } else if (!(whole && !pending_copies.empty() && SwapForClear(c.target))) {
        BeforeWrite(&c.target->img);
    }
    if (c.color) {
        Gpu::ClearColor(c.target->img, c.c);
    } else {
        Gpu::ClearDepthStencil(c.target->img, c.depth, c.z, c.stencil, c.s);
    }
}

/// kCopyTexture(ctx, const T# src, const T# dst, const s32 p[8]): p = src x, y, dst x, y, width,
/// height (-1: all), src mip, dst mip, with y counted from the bottom like the viewport. The PS4
/// runs a copy compute shader; here it is an image copy between our images, the destination
/// becoming one of them (the D3D11 port's CopyTextureHook). Mip 0 only; a depth source goes to a
/// color destination of the same texel size (depth -> R32F) through the upload ring.
/// True: the copy is done (between our images).
bool CopyTexture(u64 ctx, const u32* src, const u32* dst, const s32* p) {
    (void)ctx;
    if (!drawing || !src || !dst || !p) {
        return false;
    }
    s32 a[8];
    std::memcpy(a, p, sizeof(a));
    if (a[0] < 0 || a[1] < 0 || a[2] < 0 || a[3] < 0) {
        return false;
    }
    const Tex::Info s = Tex::Describe(src), d = Tex::Describe(dst);
    Target* const source = Current(s.base);
    const bool from_depth = source && source->img.depth;
    const u32 src_bytes = !source ? 0
                          : from_depth ? (source->img.format == vk::Format::eD16Unorm ? 2 : 4)
                                       : FormatBytes(source->img.format);
    int why = SkipCount;
    if (a[6] || a[7]) {
        why = SkipMip;
    } else if (!source) {
        why = SkipSource;
    } else if (d.base == s.base) {
        why = SkipSame;
    } else if (d.format == vk::Format::eUndefined) {
        why = SkipDest;
    } else if (FormatBytes(d.format) != src_bytes) {
        why = SkipFormat;
    }
    auto skip = [&](int reason) -> void {
        copies_skipped.fetch_add(1, std::memory_order_relaxed);
        if (LogCopies()) {
            // lab: every skipped copy (once per source, destination and reason), and whether the
            // destination is one of our images, which then keeps what was drawn there before
            const auto it = targets.find(d.base);
            const bool stale = it != targets.end() && it->second;
            missed_copies[d.base] = s.base;
            static std::unordered_set<u64> logged;
            const u64 key = s.base * 31 + d.base * 7 + u64(reason);
            if (logged.size() < 2000 && logged.insert(key).second) {
                std::printf("Native Vulkan: [%.1f s] copy %llx (%ux%u mip %d, dfmt %u tiling %u) -> %llx "
                            "(%ux%u mip %d %s) not done: %s%s\n",
                            Seconds(), (unsigned long long)s.base, s.width, s.height, a[6], s.dfmt,
                            s.tiling, (unsigned long long)d.base, d.width, d.height, a[7],
                            vk::to_string(d.format).c_str(), CopySkipNames[reason],
                            stale ? "; the destination keeps our older image" : "");
            }
        }
        if (copy_skips[reason].fetch_add(1, std::memory_order_relaxed) < 4) {
            std::printf("Native Vulkan: copy %llx (%ux%u mip %d) -> %llx (%ux%u mip %d %s) not done: "
                        "%s\n",
                        (unsigned long long)s.base, s.width, s.height, a[6],
                        (unsigned long long)d.base, d.width, d.height, a[7],
                        vk::to_string(d.format).c_str(), CopySkipNames[reason]);
        }
    };
    if (why != SkipCount) {
        skip(why);
        return false;
    }
    Target& st = *source;
    Target* dt = MakeTarget(d.base, d.width, d.height, d.format, false,
                            from_depth ? 0 : st.comp_swap, "copy target");
    if (!dt || dt == &st) {
        skip(SkipDest);
        return false;
    }
    const u32 sw = st.img.width, sh = st.img.height, dw = dt->img.width, dh = dt->img.height;
    u32 w = a[4] >= 0 ? BbLiveGraphics::Extent(a[4], st.scale) : sw;
    u32 h = a[5] >= 0 ? BbLiveGraphics::Extent(a[5], st.scale) : sh;
    const auto coordinate = [](s32 value, float scale) { return u32(std::lround(value * scale)); };
    const u32 sx = std::min(coordinate(a[0], st.scale), sw - 1);
    const u32 sy = std::min(coordinate(a[1], st.scale), sh - 1);
    w = std::min(w, sw - sx);
    h = std::min(h, sh - sy);
    const u32 dx = std::min(coordinate(a[2], dt->scale), dw - 1);
    const u32 dy = std::min(coordinate(a[3], dt->scale), dh - 1);
    const u32 copy_dw = std::min(a[4] >= 0 ? BbLiveGraphics::Extent(a[4], dt->scale) : dw, dw - dx);
    const u32 copy_dh = std::min(a[5] >= 0 ? BbLiveGraphics::Extent(a[5], dt->scale) : dh, dh - dy);
    if (!w || !h) {
        return false;
    }
    const s32 s_top = s32(sh - sy - h), d_top = s32(dh - dy - copy_dh);
    missed_copies.erase(d.base);
    CopyPacket& c = Push(Op::Copy, open_batch->copies);
    c = CopyPacket{.src = &st, .dst = dt, .from_depth = from_depth, .sx = sx, .dx = dx, .w = w,
                   .h = h, .src_bytes = src_bytes, .dst_w = copy_dw,
                   .dst_h = copy_dh, .s_top = s_top, .d_top = d_top};
    ForgetTwin(dt);
    if (from_depth && feedback_loops && !sx && !dx && !s_top && !d_top && w == sw && h == sh &&
        dw == sw && dh == sh) {
        depth_twins.emplace_back(dt, &st);
    }
    EndOp();
    return true;
}

/// Records a texture copy (the recorder thread).
void DoCopy(const CopyPacket& c) {
    Target& st = *c.src;
    Target* const dt = c.dst;
    if (Gpu::Tracing()) {
        Gpu::Trace("  copy %s -> %s (%ux%u)\n", Gpu::Describe(&st.img).c_str(),
                    Gpu::Describe(&dt->img).c_str(), c.w, c.h);
    }
    const bool from_depth = c.from_depth;
    const u32 sx = c.sx, dx = c.dx, w = c.w, h = c.h, src_bytes = c.src_bytes;
    const s32 s_top = c.s_top, d_top = c.d_top;
    // a draw sampling the source into the destination (both stay compressed), else transfers:
    // depth through the upload ring
    const bool same_format = st.img.format == dt->img.format && !IntegerFormat(dt->img.format);
    if ((from_depth || same_format) &&
        Blit::Copy(st.img, st.view, {s32(sx), s_top}, dt->img,
                   {{s32(dx), d_top}, {c.dst_w, c.dst_h}}, {w, h})) {
        depth_copies.fetch_add(from_depth, std::memory_order_relaxed);
        draw_copies.fetch_add(1, std::memory_order_relaxed);
        copies.fetch_add(1, std::memory_order_relaxed);
        return;
    }
    Gpu::Span span{};
    if (c.dst_w != w || c.dst_h != h) {
        copies_skipped.fetch_add(1, std::memory_order_relaxed);
        return; // A scaled copy needs the draw path; never issue an out-of-bounds transfer.
    }
    if (from_depth) { // the ring first: a full ring submits early
        span = Gpu::Upload(u64(w) * h * src_bytes, 16);
        if (!span.data) {
            copies_skipped.fetch_add(1, std::memory_order_relaxed);
            return;
        }
    }
    Gpu::Use(st.img, vk::ImageLayout::eTransferSrcOptimal);
    Gpu::Use(dt->img, vk::ImageLayout::eTransferDstOptimal);
    Gpu::EndRendering();
    Gpu::Mark(from_depth ? Gpu::Work::DepthCopy : Gpu::Work::Copy, w, h, dt->img.format);
    Gpu::Barrier();
    if (from_depth) {
        const vk::BufferImageCopy out{.bufferOffset = span.offset,
                                      .imageSubresource = {vk::ImageAspectFlagBits::eDepth, 0, 0, 1},
                                      .imageOffset = {s32(sx), s_top, 0},
                                      .imageExtent = {w, h, 1}};
        Gpu::Cmd().copyImageToBuffer(st.img.image, vk::ImageLayout::eTransferSrcOptimal,
                                     span.buffer, out);
        const vk::BufferMemoryBarrier2 ready{
            .srcStageMask = vk::PipelineStageFlagBits2::eCopy,
            .srcAccessMask = vk::AccessFlagBits2::eTransferWrite,
            .dstStageMask = vk::PipelineStageFlagBits2::eCopy,
            .dstAccessMask = vk::AccessFlagBits2::eTransferRead,
            .srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,
            .dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,
            .buffer = span.buffer,
            .offset = span.offset,
            .size = u64(w) * h * src_bytes};
        Gpu::Cmd().pipelineBarrier2({.bufferMemoryBarrierCount = 1, .pBufferMemoryBarriers = &ready});
        const vk::BufferImageCopy in{.bufferOffset = span.offset,
                                     .imageSubresource = {vk::ImageAspectFlagBits::eColor, 0, 0, 1},
                                     .imageOffset = {s32(dx), d_top, 0},
                                     .imageExtent = {w, h, 1}};
        Gpu::Cmd().copyBufferToImage(span.buffer, dt->img.image,
                                     vk::ImageLayout::eTransferDstOptimal, in);
        depth_copies.fetch_add(1, std::memory_order_relaxed);
    } else {
        const vk::ImageCopy region{.srcSubresource = {vk::ImageAspectFlagBits::eColor, 0, 0, 1},
                                   .srcOffset = {s32(sx), s_top, 0},
                                   .dstSubresource = {vk::ImageAspectFlagBits::eColor, 0, 0, 1},
                                   .dstOffset = {s32(dx), d_top, 0},
                                   .extent = {w, h, 1}};
        Gpu::Cmd().copyImage(st.img.image, vk::ImageLayout::eTransferSrcOptimal, dt->img.image,
                             vk::ImageLayout::eTransferDstOptimal, region);
    }
    copies.fetch_add(1, std::memory_order_relaxed);
}

// ------------------------------------------------------------------ deferred copies
// A copy between our images is recorded when its destination is first read (sampled, copied
// from, shown), or just before its source or destination is written: copies nothing reads are
// never made (the engine copies targets for its compute and for states that never read them),
// a copy repeated before its destination is read is made once, and one whose destination is
// wholly overwritten first is dropped. A pending copy's source has no pending copy into it (that
// one is made when the source is read). BB_VK_DEFER_COPIES=0 records every copy where it is.

/// Makes the pending copies into `img` (it is about to be read, or partly written).
void FlushCopiesInto(const Gpu::Image* img) {
    for (std::size_t i = 0; i < pending_copies.size(); ++i) {
        if (&pending_copies[i].dst->img == img) {
            const CopyPacket c = pending_copies[i];
            pending_copies.erase(pending_copies.begin() + i);
            DoCopy(c);
            return;
        }
    }
}

/// Makes the pending copies from `img` (it is about to be written).
void FlushCopiesFrom(const Gpu::Image* img) {
    for (std::size_t i = 0; i < pending_copies.size();) {
        if (&pending_copies[i].src->img == img) {
            const CopyPacket c = pending_copies[i];
            pending_copies.erase(pending_copies.begin() + i);
            DoCopy(c);
        } else {
            ++i;
        }
    }
}

/// `img` is about to be written (partly, or loaded first).
void BeforeWrite(const Gpu::Image* img) {
    if (!pending_copies.empty()) {
        FlushCopiesFrom(img);
        FlushCopiesInto(img);
    }
}

/// The stencil of depth image `img` is about to be written, its depth kept: pending depth copies
/// from it into color images (which take the depth only) can wait, so a later whole copy into
/// the same destination can still drop them.
void BeforeStencilWrite(const Gpu::Image* img) {
    if (pending_copies.empty()) {
        return;
    }
    for (std::size_t i = 0; i < pending_copies.size();) {
        const CopyPacket& p = pending_copies[i];
        if (&p.src->img == img && !(p.from_depth && !p.dst->img.depth)) {
            const CopyPacket c = p;
            pending_copies.erase(pending_copies.begin() + i);
            DoCopy(c);
        } else {
            ++i;
        }
    }
    FlushCopiesInto(img);
}

/// `img` is about to be read.
void BeforeRead(const Gpu::Image* img) {
    if (!pending_copies.empty()) {
        FlushCopiesInto(img);
    }
    if (!stale_copies.empty() &&
        std::find(stale_copies.begin(), stale_copies.end(), img) != stale_copies.end() &&
        stale_reads.fetch_add(1, std::memory_order_relaxed) < 4) {
        std::printf("Native Vulkan: %s read after a copy into it was left unmade (read in place)\n",
                    Gpu::Describe(img).c_str());
    }
}

/// `img` is wholly written: it no longer misses a copy left unmade.
void Covered(const Gpu::Image* img) {
    if (const auto it = std::find(stale_copies.begin(), stale_copies.end(), img);
        it != stale_copies.end()) {
        stale_copies.erase(it);
    }
}

/// Forgets the pending copy into `img` (wholly overwritten, or gone); true when there was one.
bool DropCopyInto(const Gpu::Image* img) {
    for (std::size_t i = 0; i < pending_copies.size(); ++i) {
        if (&pending_copies[i].dst->img == img) {
            pending_copies.erase(pending_copies.begin() + i);
            copies_dropped.fetch_add(1, std::memory_order_relaxed);
            return true;
        }
    }
    return false;
}

/// Records a captured texture copy, or keeps it until it is needed (the recorder thread).
void RunCopy(const CopyPacket& c) {
    BeforeRead(&c.src->img);
    FlushCopiesFrom(&c.dst->img); // copies reading the destination's present contents go first
    const bool whole = c.dx == 0 && c.d_top == 0 && c.dst_w >= c.dst->img.width && c.dst_h >= c.dst->img.height;
    if (whole) {
        Covered(&c.dst->img);
    }
    if (!whole || !DropCopyInto(&c.dst->img)) {
        FlushCopiesInto(&c.dst->img);
    }
    if (!defer_copies || &c.src->img == &c.dst->img) {
        DoCopy(c);
        return;
    }
    pending_copies.push_back(c);
}

/// Copies done before (keys of their T#s and parameters): the game's thread answers from these
/// without waiting for the capture thread, which does the copy in order with the draws.
std::mutex copies_known_mutex;
std::unordered_set<u64> copies_known;

/// kCopyTexture's hook: with BB_VK_ALONE=1 a copy done here replaces the engine's (its compute
/// copy would only run in shadPS4's images, which nothing shows), else the engine's runs too.
/// With the capture thread the copy is handed over and the answer is whether the same copy was
/// done before: a first one also runs the engine's, which only writes shadPS4's images.
__attribute__((sysv_abi)) bool OnCopy(u64 ctx, const u32* src, const u32* dst, const s32* p) {
    if (!drawing || !src || !dst || !p) {
        return false;
    }
    Timer timer(copy_ns);
    bool done;
    if (capture_thread) {
        Capture& c = TakeCapture();
        c.kind = Capture::Kind::Copy;
        std::memcpy(c.copy_src, src, sizeof(c.copy_src));
        std::memcpy(c.copy_dst, dst, sizeof(c.copy_dst));
        std::memcpy(c.copy_p, p, sizeof(c.copy_p));
        c.copy_key = Fnv(reinterpret_cast<const u8*>(c.copy_p), sizeof(c.copy_p),
                         Fnv(reinterpret_cast<const u8*>(c.copy_dst), sizeof(c.copy_dst),
                             Fnv(reinterpret_cast<const u8*>(c.copy_src), sizeof(c.copy_src))));
        {
            std::lock_guard kl(copies_known_mutex);
            done = copies_known.count(c.copy_key) != 0;
        }
        Hand(c);
    } else {
        std::lock_guard lk(mutex);
        done = CopyTexture(ctx, src, dst, p);
    }
    if (done && alone.load(std::memory_order_relaxed)) {
        copies_replaced.fetch_add(1, std::memory_order_relaxed);
        return true;
    }
    copies_to_engine.fetch_add(1, std::memory_order_relaxed);
    return false;
}

/// Starts the texture, buffer and drawing side once both the switch is on and the presenter's
/// instance exists (the loader and the GnmDriver registration can come in either order).
void StartTextures() {
    static std::once_flag once;
    const Vulkan::Instance* inst = instance.load();
    if (enabled && inst) {
        std::call_once(once, [inst] {
            Tex::Init(*inst);
            Buf::Init(*inst);
            Blit::Init(*inst);
            const char* env = std::getenv("BB_VK_DRAW");
            if (env && env[0] == '0') {
                std::printf("Native Vulkan: BB_VK_DRAW=0: nothing drawn (stage 4)\n");
                return;
            }
            const vk::Device dev = inst->GetDevice();
            auto [er, empty] = dev.createDescriptorSetLayout({});
            empty_set_layout = er == vk::Result::eSuccess ? VkDescriptorSetLayout(empty) : VK_NULL_HANDLE;
            ubo_align = std::max<u64>(
                inst->GetPhysicalDevice().getProperties().limits.minUniformBufferOffsetAlignment, 16);
            max_dynamic_ubos =
                inst->GetPhysicalDevice().getProperties().limits.maxDescriptorSetUniformBuffersDynamic;
            dynamic_vertex_input = inst->IsVertexInputDynamicState();
            std::lock_guard lk(mutex);
            drawing = empty_set_layout &&
                      Gpu::Init(*inst, shader_root.empty()
                                           ? std::string()
                                           : (shader_root / "pipeline_cache.bin").string());
            if (drawing) {
                Dlss::Init(*inst);
            }
            const char* sh = std::getenv("BB_VK_SHOW");
            show = drawing && sh && sh[0] == '1';
            BbSettings::Get().native_live_graphics = show && live_patch_ready;
            const char* al = std::getenv("BB_VK_ALONE");
            if (al && al[0] == '1') {
                alone.store(show, std::memory_order_release);
                std::printf("Native Vulkan: BB_VK_ALONE=1: %s\n",
                            show ? "shadPS4 draws nothing, this renderer draws the frame alone"
                                 : "ignored (needs BB_VK_SHOW=1)");
            }
            const char* fc = std::getenv("BB_VK_VERTEX_COPY");
            force_copy = !(fc && fc[0] == '0');
            const char* dc = std::getenv("BB_VK_DEFER_COPIES");
            defer_copies = !(dc && dc[0] == '0');
            const char* fb = std::getenv("BB_VK_FEEDBACK");
            feedback_loops = defer_copies && !(fb && fb[0] == '0') && inst->IsFeedbackLoopLayoutEnabled();
            std::printf("Native Vulkan: feedback loops %s\n", feedback_loops ? "on" : "off");
            const char* sp = std::getenv("BB_VK_SYNC_PIPELINES");
            async_pipelines = !(sp && sp[0] == '1');
            if (const char* pw = std::getenv("BB_VK_PIPELINE_WAIT_MS"); pw && *pw) {
                pipeline_wait_ms = u32(std::clamp(std::atoi(pw), 0, 100));
            }
            if (pipeline_wait_ms) {
                std::printf("Native Vulkan: a draw waits up to %u ms for its pipeline (%u ms a "
                            "second at most)\n",
                            pipeline_wait_ms, pipeline_wait_ms * 4);
            }
            if (drawing) {
                StartRecorder();
                Geo::Init(*inst, Geo::Host{GeoSerial, GeoUpload, GeoFree});
                Tex::SetHost(Tex::Host{GeoSerial, TexRetire});
                // guest writes to watched pages reach resident geometry and textures
                Vulkan::Rasterizer::native_written = [](VAddr addr, u64 size) {
                    Geo::Written(addr, size);
                    Tex::Written(addr, size);
                };
                Vulkan::Rasterizer::native_unmapped = [](VAddr addr, u64 size) {
                    Geo::Unmapped(addr, size);
                    Tex::Written(addr, size);
                };
                StartCompileThreads();
                PreloadKnown();
            }
            std::printf("Native Vulkan: vertex streams %s\n",
                        force_copy ? "copied at each draw (BB_VK_VERTEX_COPY=0 reads them in place)"
                                   : "read in place (BB_VK_VERTEX_COPY=0)");
            std::printf("Native Vulkan: drawing %s (dynamic vertex input %s, constant alignment "
                        "%llu)%s\n",
                        drawing ? "on" : "NOT available", dynamic_vertex_input ? "yes" : "no",
                        (unsigned long long)ubo_align,
                        show ? "; BB_VK_SHOW=1: its picture is shown" : "");
        });
    }
}

void Report() {
    u64 last = 0, last_draw_ns = 0, last_clear_ns = 0, last_copy_ns = 0, last_submit_ns = 0,
        last_gpu_ns = 0, last_frames = 0, last_submits = 0;
    std::size_t saved_pipelines = 0;
    for (;;) {
        std::this_thread::sleep_for(std::chrono::seconds(5));
        const u64 d = draws.load();
        if (d == last) {
            continue;
        }
        std::size_t keys = 0, live_targets = 0, made_pipelines = 0;
        Tex::Stats tx{};
        Buf::Stats bf{};
        Gpu::Stats gp{};
        std::size_t layouts = 0, displayed = 0;
        bool save_cache = false, save_known = false;
        std::vector<PipelineDesc> known_now;
        {
            std::lock_guard lk(mutex);
            keys = pipeline_keys.size();
            made_pipelines = pipelines.size();
            if (drawing && made_pipelines != saved_pipelines) {
                save_cache = true; // new pipelines compile from the file next run
                saved_pipelines = made_pipelines;
            }
            if (drawing) {
                save_known = TakeKnown(&known_now);
            }
            live_targets = targets.size();
            tx = Tex::GetStats();
            bf = Buf::GetStats();
            layouts = vertex_layouts.size();
        }
        // A recorder batch can wait for the GPU. Never hold up captures while waiting for
        // its statistics: doing so stalls the capture queue every five-second report.
        if (drawing) {
            std::lock_guard g(gpu_mutex);
            gp = Gpu::GetStats();
        }
        // saved without `mutex` (vkGetPipelineCacheData needs no lock of ours; compiles go on)
        if (save_cache) {
            Gpu::SaveCache();
        }
        if (save_known) {
            SaveKnown(known_now);
        }
        {
            std::lock_guard lk(display_mutex);
            for (const auto& [a, s] : shown) {
                displayed += s.image != VK_NULL_HANDLE;
            }
        }
        std::printf("Native Vulkan: %.0f draws/s; in all %llu draws, %llu resolved, %llu with a "
                    "shader missing, %llu with a program in the wrong stage, %llu without a target, %llu without a context; %zu pipeline "
                    "states; %llu shader modules (%llu failed), %llu programs without a "
                    "translation\n",
                    (d - last) / 5.0, (unsigned long long)d, (unsigned long long)resolved.load(),
                    (unsigned long long)missing_shader.load(), (unsigned long long)wrong_stage.load(),
                    (unsigned long long)no_target.load(),
                    (unsigned long long)no_context.load(), keys,
                    (unsigned long long)modules_made.load(), (unsigned long long)modules_failed.load(),
                    (unsigned long long)unknown_programs.load());
        // what shadPS4's command processor still does (to replace before running without it)
        std::printf("Native Vulkan: shadPS4 command packets: %s\n", BbPm4::Report(5.0).c_str());
        std::printf("Native Vulkan: CPU per thread (%% of one core): %s\n", BbCpu::Report().c_str());
        std::printf("Native Vulkan: shadPS4 command processor %s\n", BbPm4::TimeReport(5.0).c_str());
        std::printf("Native Vulkan: shadPS4 command processor loop: %s\n", BbPm4::PhaseReport(5.0).c_str());
        std::printf("Native Vulkan: shadPS4 compute dispatches: %s; engine clears left to it %.0f/s, "
                    "copies %.0f/s\n",
                    BbPm4::DispatchReport(5.0).c_str(),
                    (clears_to_engine.exchange(0, std::memory_order_relaxed)) / 5.0,
                    (copies_to_engine.exchange(0, std::memory_order_relaxed)) / 5.0);
        std::printf("Native Vulkan: %zu target images (%.0f MiB); %llu made, %llu made again at a "
                    "new size or format, %llu failed, %llu unusable target handles; %llu binds passed over "
                    "a target the game wrote over, %llu targets drawn to again after that\n",
                    live_targets, target_bytes.load() / 1048576.0,
                    (unsigned long long)targets_made.load(), (unsigned long long)targets_remade.load(),
                    (unsigned long long)targets_failed.load(),
                    (unsigned long long)unusable_targets.load(),
                    (unsigned long long)targets_passed_over.load(),
                    (unsigned long long)targets_reclaimed.load());
        std::printf("Native Vulkan: texture pool: %llu images reused, %llu kept, %.0f MiB held\n",
                    (unsigned long long)tx.pool_reused, (unsigned long long)tx.pool_kept,
                    tx.pool_bytes / 1048576.0);
        std::printf("Native Vulkan: %llu textures (%.0f MiB), %llu uploaded in %llu batches, %llu "
                    "waiting; not made: %llu unsupported, %llu unreadable, %llu failed; %llu made over "
                    "budget, %llu evicted, %llu made again after the game wrote them, %llu pages "
                    "watched; %llu samplers. Binds: %llu textures (%llu render targets, %llu unset "
                    "slots, %llu without an image, %llu still uploading (%llu drawn without it), %llu unreadable T#), %llu "
                    "samplers (%llu failed)\n",
                    (unsigned long long)tx.textures, tx.bytes / 1048576.0,
                    (unsigned long long)tx.uploads_done, (unsigned long long)tx.upload_batches,
                    (unsigned long long)tx.uploads_pending, (unsigned long long)tx.unsupported,
                    (unsigned long long)tx.unreadable, (unsigned long long)tx.failed,
                    (unsigned long long)tx.over_budget, (unsigned long long)tx.evicted,
                    (unsigned long long)tx.remade, (unsigned long long)tx.watched_pages,
                    (unsigned long long)tx.samplers,
                    (unsigned long long)texture_binds.load(), (unsigned long long)target_binds.load(),
                    (unsigned long long)unset_textures.load(), (unsigned long long)texture_misses.load(),
                    (unsigned long long)textures_not_ready.load(),
                    (unsigned long long)textures_skipped.load(),
                    (unsigned long long)bad_tsharps.load(), (unsigned long long)sampler_binds.load(),
                    (unsigned long long)sampler_misses.load());
        std::printf("Native Vulkan: %zu vertex layouts; vertex streams %llu (%llu resident, %llu read "
                    "in place, %.1f MiB copied, %llu unusable); indexed draws %llu (%llu resident, "
                    "%llu in place, %.1f MiB "
                    "copied), %llu fan/quad draws; attributes: %llu missing, %llu unknown format, "
                    "%llu integer. Imported guest memory: %llu windows (%.0f MiB), %llu not "
                    "importable; %llu of %llu lookups in place\n",
                    layouts, (unsigned long long)vb_binds.load(),
                    (unsigned long long)vb_resident.load(), (unsigned long long)vb_in_place.load(),
                    vb_copy_bytes.load() / 1048576.0, (unsigned long long)bad_vertex_buffers.load(),
                    (unsigned long long)ib_draws.load(), (unsigned long long)ib_resident.load(),
                    (unsigned long long)ib_in_place.load(), ib_copy_bytes.load() / 1048576.0,
                    (unsigned long long)generated_index_draws.load(),
                    (unsigned long long)missing_attributes.load(),
                    (unsigned long long)unknown_vertex_formats.load(),
                    (unsigned long long)integer_attributes.load(), (unsigned long long)bf.windows,
                    bf.bytes / 1048576.0, (unsigned long long)bf.failed_windows,
                    (unsigned long long)bf.hits, (unsigned long long)bf.lookups);
        if (const Geo::Stats g = Geo::GetStats(); g.on) {
            std::printf("Native Vulkan: resident vertex/index buffers: %llu (%.0f MiB), %llu waiting "
                        "to stay unwritten, %llu rewritten too often, %llu unusable, %llu over "
                        "budget, %llu freed unused; %.1f MiB uploaded, %llu partial re-uploads, %llu "
                        "page writes heard; %llu uses, %llu copied (rewritten mid-submission)\n",
                        (unsigned long long)g.buffers, g.bytes / 1048576.0,
                        (unsigned long long)g.candidates, (unsigned long long)g.volatile_buffers,
                        (unsigned long long)g.unusable, (unsigned long long)g.over_budget,
                        (unsigned long long)g.evicted, g.uploaded_bytes / 1048576.0,
                        (unsigned long long)g.reuploads, (unsigned long long)g.writes_heard,
                        (unsigned long long)g.resident_uses, (unsigned long long)g.busy_uses);
        }
        if (drawing) {
            std::printf("Native Vulkan: drawn %llu; not drawn: %llu geometry shader, %llu vertex "
                        "data, %llu pipeline, %llu ring/descriptors, %llu indices. %zu pipelines "
                        "(%llu failed), %llu integer-input variants failed. Feedback: %llu color "
                        "slots unbound, %llu depth targets dropped, %llu read-only. %llu clears (%llu as "
                        "load ops, %llu in the open pass, %llu recorded), "
                        "%llu copies (%llu not done). GPU: %llu submits (%llu early), %llu waits, "
                        "%llu passes, %llu barriers, %.0f MiB constants, %llu descriptor sets in "
                        "%llu pools; stage sets: %llu made, %llu reused, %llu dropped; constants: %llu "
                        "captures reused, %llu uploads reused. Display buffers shown: %zu\n",
                        (unsigned long long)drawn.load(), (unsigned long long)skipped_gs.load(),
                        (unsigned long long)skipped_vertices.load(),
                        (unsigned long long)skipped_pipeline.load(),
                        (unsigned long long)skipped_memory.load(),
                        (unsigned long long)skipped_indices.load(), made_pipelines,
                        (unsigned long long)pipelines_failed.load(),
                        (unsigned long long)variants_failed.load(),
                        (unsigned long long)color_feedback.load(),
                        (unsigned long long)depth_dropped.load(),
                        (unsigned long long)depth_read_only.load(), (unsigned long long)clears.load(),
                        (unsigned long long)gp.load_clears, (unsigned long long)gp.pass_clears,
                        (unsigned long long)gp.recorded_clears, (unsigned long long)copies.load(), (unsigned long long)copies_skipped.load(),
                        (unsigned long long)gp.submits, (unsigned long long)gp.early_submits,
                        (unsigned long long)gp.waits, (unsigned long long)gp.passes,
                        (unsigned long long)gp.barriers, gp.ring_bytes / 1048576.0,
                        (unsigned long long)gp.sets, (unsigned long long)gp.pools,
                        (unsigned long long)sets_made.load(), (unsigned long long)sets_reused.load(),
                        (unsigned long long)sets_dropped.load(),
                        (unsigned long long)constants_reused.load(),
                        (unsigned long long)ring_reused.load(), displayed);
            std::string reasons;
            for (int r = 0; r < SkipCount; ++r) {
                char b[64];
                std::snprintf(b, sizeof(b), "%s%llu %s", r ? ", " : "",
                              (unsigned long long)copy_skips[r].load(), CopySkipNames[r]);
                reasons += b;
            }
            // per second over the last 5 s: CPU time in the hooks, GPU time of our command buffers
            const u64 dn = draw_ns.load(), cn = clear_ns.load(), pn = copy_ns.load(),
                      sn = submit_ns.load(), fr = frames_asked.load(), tn = capture_ns.load(),
                      wn = capture_wait_ns.load();
            static u64 last_capture_ns = 0, last_wait_ns = 0;
            const u64 nd = d - last;
            std::printf("Native Vulkan: per second: %.1f frames shown, %.1f submits; game's thread "
                        "%.0f ms in draws (%.1f us each), %.0f ms clears, %.0f ms copies, %.0f ms "
                        "submits, of it %.0f ms waiting for the capture thread (%.0f ms busy); GPU "
                        "%.0f ms. Copies: %llu depth -> color, %llu as draws, %llu in place of the engine's, %llu never needed, %llu swapped instead, %llu read in place, %llu read from the depth target (%llu stale reads); not done: %s\n",
                        (fr - last_frames) / 5.0, (gp.submits - last_submits) / 5.0,
                        (dn - last_draw_ns) / 5e6, nd ? (dn - last_draw_ns) / 1e3 / nd : 0.0,
                        (cn - last_clear_ns) / 5e6, (pn - last_copy_ns) / 5e6,
                        (sn - last_submit_ns) / 5e6, (wn - last_wait_ns) / 5e6,
                        (tn - last_capture_ns) / 5e6, (gp.gpu_ns - last_gpu_ns) / 5e6,
                        (unsigned long long)depth_copies.load(),
                        (unsigned long long)draw_copies.load(),
                        (unsigned long long)copies_replaced.load(),
                        (unsigned long long)copies_dropped.load(),
                        (unsigned long long)copies_swapped.load(),
                        (unsigned long long)copies_in_place.load(),
                        (unsigned long long)copies_twinned.load(),
                        (unsigned long long)stale_reads.load(), reasons.c_str());
            {
                std::size_t queued = 0;
                {
                    std::lock_guard cl(compile_mutex);
                    queued = compile_queue.size();
                }
                const u64 done = compiles_done.load();
                std::printf("Native Vulkan: pipelines: %llu compiled (%.0f ms each, %llu from the "
                            "last run), %zu waiting; %llu draws left out while compiling, %llu "
                            "waited for their pipeline and %llu for their shaders (%.0f ms in all)\n",
                            (unsigned long long)done, done ? compile_ns.load() / 1e6 / done : 0.0,
                            (unsigned long long)preloaded.load(), queued,
                            (unsigned long long)skipped_compiling.load(),
                            (unsigned long long)waited_pipelines.load(),
                            (unsigned long long)waited_modules.load(), pipeline_wait_ns.load() / 1e6);
            }
            ReportTemporalInputs(5.0);
            std::vector<Gpu::WorkTime> work;
            {
                std::lock_guard g(gpu_mutex);
                work = Gpu::TakeWorkTimes();
            }
            std::string top;
            for (std::size_t i = 0; i < work.size() && i < 10; ++i) {
                char b[192];
                std::snprintf(b, sizeof(b), "%s%s %.1f ms (%.0f/s, %llu draws)", i ? "; " : "",
                              work[i].what.c_str(), work[i].ns / 5e6, work[i].count / 5.0,
                              (unsigned long long)work[i].draws);
                top += b;
            }
            std::printf("Native Vulkan: GPU per second, most first: %s\n", top.c_str());
            {
                // lab: the shaders that cost the GPU most, over every traced command buffer
                u64 all = 0, buffers = 0;
                std::vector<Gpu::WorkTime> shaders;
                {
                    std::lock_guard g(gpu_mutex);
                    shaders = Gpu::DrawTimes(all, buffers);
                }
                if (buffers && all) {
                    std::string list;
                    for (std::size_t i = 0; i < shaders.size() && i < 12; ++i) {
                        char b[192];
                        std::snprintf(b, sizeof(b), "%s%s %.1f%% (%.3f ms/draw, %llu draws)",
                                      i ? "; " : "", shaders[i].what.c_str(),
                                      100.0 * double(shaders[i].ns) / double(all),
                                      shaders[i].draws ? shaders[i].ns / 1e6 / shaders[i].draws : 0.0,
                                      (unsigned long long)shaders[i].draws);
                        list += b;
                    }
                    std::printf("Native Vulkan: shaders by GPU time over %llu traced command buffers: %s\n",
                                (unsigned long long)buffers, list.c_str());
                }
            }
            {
                static u64 last_sec[SecCount]{};
                std::string secs;
                const u64 n = d - last;
                for (int i = 0; i < SecCount; ++i) {
                    const u64 v = section_ns[i].load();
                    char b[64];
                    std::snprintf(b, sizeof(b), "%s%s %.1f", i ? ", " : "", DrawSectionNames[i],
                                  n ? (v - last_sec[i]) * TscNs() / 1e3 / n : 0.0);
                    secs += b;
                    last_sec[i] = v;
                }
                std::printf("Native Vulkan: CPU per draw (us): %s\n", secs.c_str());
            }
            last_draw_ns = dn;
            last_capture_ns = tn;
            last_wait_ns = wn;
            last_clear_ns = cn;
            last_copy_ns = pn;
            last_submit_ns = sn;
            last_gpu_ns = gp.gpu_ns;
            last_frames = fr;
            last_submits = gp.submits;
        }
        std::fflush(stdout);
        last = d;
    }
}
} // namespace

void PatchImage(unsigned char* image, std::uint64_t size) {
    const char* env = std::getenv("BB_NATIVE_VK");
    if (!env || env[0] != '1') {
        return;
    }
    image_base = reinterpret_cast<u64>(image);
    if (DeviceGlobal + 8 > size) {
        std::printf("Native Vulkan: image too small for the 1.21 layout: off\n");
        return;
    }
    // USA or EU 1.21: the hooked functions move, the engine globals and structures do not.
    const u64 shift = BbHook::EditionShift(image, size);
    if (shift == BbHook::UnknownEdition) {
        std::printf("Native Vulkan: not a USA or EU 1.21 executable: off\n");
        std::fflush(stdout);
        return;
    }
    const char* dir = std::getenv("BB_VK_SHADERS");
    shader_root = dir ? fs::path(dir) : fs::path();
    if (!dir || !LoadIndex()) {
        std::printf("Native Vulkan: no shaders.idx under BB_VK_SHADERS (%s): off. Make them with "
                    "tools/shaders/build_spirv.py\n",
                    dir ? dir : "not set");
        std::fflush(stdout);
        return;
    }
    std::printf("Native Vulkan: on (%s 1.21; shadPS4 still draws too); %zu translated shaders from %s\n",
                shift ? "EU" : "USA", shaders.size(), shader_root.string().c_str());
    BbHook::Replace(image, size, BbHook::ClearFunction - shift, BbHook::ClearPrologue,
                    reinterpret_cast<u64>(&OnClear), "Native Vulkan", "kClearRenderTarget");
    BbHook::Replace(image, size, BbHook::CopyFunction - shift, BbHook::CopyPrologue,
                    reinterpret_cast<u64>(&OnCopy), "Native Vulkan", "kCopyTexture");
    std::fflush(stdout);
    enabled = true;
    const char* live_show = std::getenv("BB_VK_SHOW");
    const char* live_draw = std::getenv("BB_VK_DRAW");
    live_patch_ready = live_show && live_show[0] == '1' && (!live_draw || live_draw[0] != '0') &&
                       BbLiveGraphics::CameraBlurAvailable({image, std::size_t(size)}) &&
                       BbLiveGraphics::UnlockPatch({image, std::size_t(size)});
    std::thread(Report).detach();
    StartTextures();
}

void Attach(const Vulkan::Instance& vulkan) {
    instance.store(&vulkan);
    StartTextures();
}

namespace {
/// A draw from the engine context at `ctx` (the capture thread's copy, or the engine's own).
// ------------------------------------------------------------------ temporal inputs
/// What a temporal upscaler (DLSS, FSR 3) needs from a frame, as vk_ctr_fsr3 finds it in the
/// shadPS4 renderer: CTR's G-buffer pass (four color targets and the scene depth) gives the
/// scene depth, the velocity target the game writes for its motion blur (color 3) and the
/// viewport; the first G-buffer draw's 528-byte vertex constants the camera (view, projection
/// and the previous frame's view at floats 32, 48 and 64). Only logged for now (capture thread).
struct TemporalInputs {
    Target* depth = nullptr;    // capture thread only
    Target* velocity = nullptr; // capture thread only
    bool in_pass = false;       // the last draw was a G-buffer draw
    bool camera_found = false;  // in this pass
    u32 pass_draws = 0;         // draws in this pass
};
TemporalInputs temporal_inputs;
/// The last G-buffer pass as the report prints it (under temporal_log_mutex).
struct TemporalLog {
    u32 depth_w = 0, depth_h = 0, vel_w = 0, vel_h = 0;
    vk::Format depth_format{}, vel_format{};
    ViewportI viewport{};
    std::array<float, 132> camera{};
    bool camera_valid = false;
    // lab (temporal inputs): the vertex constants of the pass's first draw (slot:bytes), where a
    // projection matrix was found (stage, slot, bytes, float index), the draws of recent passes
    char first_cbs[160] = {};
    char projection_at[96] = {};
    u32 recent_draws[4] = {};
    // lab: the constants holding the camera (from their start), where the projection is in
    // them, their size, and whether each recent pass drew into the previous pass's depth
    u32 camera_at = 0, camera_floats = 0;
    bool same_depth[4] = {};
    // the camera's motion of the last pass that had it: current view space -> previous clip
    // space (column-major), from the draws of still objects, and how many draws agreed
    std::array<float, 16> reproject{};
    std::array<float, 16> projection{};
    u32 reproject_votes = 0, reproject_draws = 0;
};
Target* temporal_last_depth = nullptr; // capture thread only
std::mutex temporal_log_mutex;
TemporalLog temporal_log;
std::atomic<u64> gbuffer_passes{0}, gbuffer_cameras{0};

/// A perspective projection (column-major, OpenGL style) at `m`: m[11] = -1 or 1, m[15] = 0.
bool LooksLikeProjection(const float* m);

/// 4x4 column-major helpers for the camera's motion.
using Mat4f = std::array<float, 16>;
Mat4f MulMat(const float* a, const float* b) {
    Mat4f r{};
    for (int c = 0; c < 4; ++c) {
        for (int row = 0; row < 4; ++row) {
            float v = 0.0f;
            for (int k = 0; k < 4; ++k) {
                v += a[k * 4 + row] * b[c * 4 + k];
            }
            r[c * 4 + row] = v;
        }
    }
    return r;
}
/// Inverse of an affine matrix (last row 0 0 0 1); false when singular.
bool InvertAffine(const float* m, Mat4f& out) {
    const float a = m[0], b = m[4], c = m[8], d = m[1], e = m[5], f = m[9], g = m[2], h = m[6],
                i = m[10];
    const float A = e * i - f * h, B = f * g - d * i, C = d * h - e * g;
    const float det = a * A + b * B + c * C;
    if (!std::isfinite(det) || std::abs(det) < 1e-12f) {
        return false;
    }
    const float k = 1.0f / det;
    // rows of the inverse 3x3
    const float r00 = A * k, r01 = (c * h - b * i) * k, r02 = (b * f - c * e) * k;
    const float r10 = B * k, r11 = (a * i - c * g) * k, r12 = (c * d - a * f) * k;
    const float r20 = C * k, r21 = (b * g - a * h) * k, r22 = (a * e - b * d) * k;
    const float tx = m[12], ty = m[13], tz = m[14];
    out = {r00, r10, r20, 0.0f, r01, r11, r21, 0.0f, r02, r12, r22, 0.0f,
           -(r00 * tx + r01 * ty + r02 * tz), -(r10 * tx + r11 * ty + r12 * tz),
           -(r20 * tx + r21 * ty + r22 * tz), 1.0f};
    return true;
}
bool SameMatrix(const Mat4f& a, const Mat4f& b) {
    float scale = 0.0f;
    for (int k = 0; k < 16; ++k) {
        scale = std::max(scale, std::abs(a[k]));
    }
    // rotation-sized elements and translation-sized ones: relative to their columns
    for (int k = 0; k < 16; ++k) {
        const float tol = (k >= 12 ? 1e-3f * scale : 1e-3f) + 1e-4f * std::abs(a[k]);
        if (std::abs(a[k] - b[k]) > tol) {
            return false;
        }
    }
    return true;
}

/// The camera's motion of a pass: each draw's vertex constants hold its previous
/// model-view-projection (floats 0-15), the projection (32-47) and the model-view (48-63), so
/// previous MVP * inverse(model-view) maps view space to the previous frame's clip space; it is
/// the camera's motion for still objects, which the most draws agree on.
struct ReprojectVotes {
    struct Candidate {
        Mat4f m{};
        u32 votes = 0;
    };
    std::array<Candidate, 6> candidates{};
    Mat4f projection{};
    u32 draws = 0;
    void Clear() {
        *this = {};
    }
    static bool Affine(const float* m) {
        return m[3] == 0.0f && m[7] == 0.0f && m[11] == 0.0f && std::abs(m[15] - 1.0f) < 1e-6f;
    }
    void Add(const float* f, u32 floats) {
        if (floats < 64 || draws >= 256) {
            return;
        }
        Mat4f m, inverse;
        if (LooksLikeProjection(f + 32) && Affine(f + 48)) {
            // previous MVP (0), projection (32), model-view (48)
            if (!InvertAffine(f + 48, inverse)) {
                return;
            }
            m = MulMat(f, inverse.data());
            std::memcpy(projection.data(), f + 32, sizeof(projection));
        } else if (floats >= 80 && LooksLikeProjection(f + 48) && Affine(f + 32) &&
                   Affine(f + 64)) {
            // the PS4 Pro path's 528 bytes (as vk_ctr_fsr3 reads them): view (32), projection
            // (48), the previous frame's view (64): previous projection * previous view *
            // inverse view
            if (!InvertAffine(f + 32, inverse)) {
                return;
            }
            const Mat4f prev = MulMat(f + 48, f + 64);
            m = MulMat(prev.data(), inverse.data());
            std::memcpy(projection.data(), f + 48, sizeof(projection));
        } else {
            return;
        }
        ++draws;
        Candidate* weakest = &candidates[0];
        for (Candidate& c : candidates) {
            if (c.votes && SameMatrix(c.m, m)) {
                ++c.votes;
                return;
            }
            if (c.votes < weakest->votes) {
                weakest = &c;
            }
        }
        if (weakest->votes <= 1) {
            weakest->m = m;
            weakest->votes = 1;
        }
    }
    const Candidate& Best() const {
        const Candidate* best = &candidates[0];
        for (const Candidate& c : candidates) {
            if (c.votes > best->votes) {
                best = &c;
            }
        }
        return *best;
    }
};
ReprojectVotes reproject_votes; // capture thread only

/// DLSS (capture thread): what this frame's G-buffer passes gave so far.
struct SceneFrame {
    Target* depth = nullptr;
    u32 draws = 0; // of the frame's biggest G-buffer pass
    Target* velocity = nullptr;
    bool camera = false;
    Mat4f reproject{}, projection{};
    vk::Viewport viewport{}; // of a G-buffer draw, without the jitter
    bool has_viewport = false;
};
SceneFrame scene_frame;
Target* jitter_depth = nullptr;      // the last frame's scene depth: draws into it are jittered
std::array<float, 2> scene_jitter{}; // by this much (pixels), this frame
Target* last_color = nullptr;        // the last draw's first color target (not a display buffer)
bool last_display = false;           // the last draw was into a display buffer

bool LooksLikeProjection(const float* m) {
    return std::abs(std::abs(m[11]) - 1.0f) < 1e-4f && std::abs(m[15]) < 1e-6f && m[0] > 0.05f &&
           m[0] < 20.0f && m[5] > 0.05f && m[5] < 20.0f && std::abs(m[1]) < 1e-4f &&
           std::abs(m[4]) < 1e-4f && std::isfinite(m[10]) && std::isfinite(m[14]) && m[14] != 0.0f;
}

void ProbeTemporalInputs(u64 ctx, Target* const colors[8], Target* depth) {
    TemporalInputs& t = temporal_inputs;
    u32 n = 0;
    for (int i = 0; i < 8; ++i) {
        n += colors[i] != nullptr;
    }
    const bool gbuffer = n == 4 && colors[0] && colors[3] && depth && !colors[4];
    if (!gbuffer) {
        if (t.in_pass) {
            std::lock_guard lk(temporal_log_mutex);
            auto& r = temporal_log.recent_draws;
            std::memmove(r, r + 1, sizeof(r) - sizeof(r[0]));
            r[3] = t.pass_draws;
            scene_frame.draws = std::max(scene_frame.draws, t.pass_draws);
            const auto& best = reproject_votes.Best();
            if (best.votes >= 4) {
                scene_frame.camera = true;
                scene_frame.reproject = best.m;
                scene_frame.projection = reproject_votes.projection;
            }
            if (best.votes) {
                temporal_log.reproject = best.m;
                temporal_log.projection = reproject_votes.projection;
                temporal_log.reproject_votes = best.votes;
                temporal_log.reproject_draws = reproject_votes.draws;
            }
        }
        t.in_pass = false;
        return;
    }
    const Capture* c = capturing;
    if (!t.in_pass) {
        t.in_pass = true;
        t.camera_found = false;
        t.pass_draws = 0;
        t.depth = depth;
        t.velocity = colors[3];
        scene_frame.depth = depth;
        scene_frame.velocity = colors[3];
        TemporalLog log;
        log.depth_w = depth->img.width;
        log.depth_h = depth->img.height;
        log.depth_format = depth->img.format;
        log.vel_w = colors[3]->img.width;
        log.vel_h = colors[3]->img.height;
        log.vel_format = colors[3]->img.format;
        log.viewport = R<ViewportI>(ctx + CtxViewport);
        if (c) {
            int w = 0;
            for (u32 k = 0; k < c->cb_count[0] && w < int(sizeof(log.first_cbs)) - 16; ++k) {
                w += std::snprintf(log.first_cbs + w, sizeof(log.first_cbs) - w, "%s%u:%u",
                                   k ? " " : "", c->cbs[0][k].slot, c->cbs[0][k].size);
            }
        }
        gbuffer_passes.fetch_add(1, std::memory_order_relaxed);
        std::lock_guard lk(temporal_log_mutex);
        std::memcpy(log.recent_draws, temporal_log.recent_draws, sizeof(log.recent_draws));
        std::memcpy(log.projection_at, temporal_log.projection_at, sizeof(log.projection_at));
        std::memmove(log.same_depth, temporal_log.same_depth + 1, 3);
        log.same_depth[3] = depth == temporal_last_depth;
        temporal_last_depth = depth;
        // the camera stays the last one found (the pass after it may have none)
        log.camera = temporal_log.camera;
        log.camera_valid = temporal_log.camera_valid;
        log.camera_at = temporal_log.camera_at;
        log.camera_floats = temporal_log.camera_floats;
        log.reproject = temporal_log.reproject;
        log.projection = temporal_log.projection;
        log.reproject_votes = temporal_log.reproject_votes;
        log.reproject_draws = temporal_log.reproject_draws;
        temporal_log = log;
        reproject_votes.Clear();
    }
    ++t.pass_draws;
    if (c) {
        for (u32 k = 0; k < c->cb_count[0]; ++k) {
            const Capture::Cb& cb = c->cbs[0][k];
            if (cb.slot == 0) {
                reproject_votes.Add(
                    reinterpret_cast<const float*>(c->bytes.data() + cb.offset), cb.size / 4);
            }
        }
    }
    if (t.camera_found || !c) {
        return;
    }
    // the camera: the first constants of the pass holding a projection matrix (any stage)
    for (u32 stage = 0; stage < 3 && !t.camera_found; ++stage) {
        for (u32 k = 0; k < c->cb_count[stage] && !t.camera_found; ++k) {
            const Capture::Cb& cb = c->cbs[stage][k];
            const float* f = reinterpret_cast<const float*>(c->bytes.data() + cb.offset);
            const u32 floats = cb.size / 4;
            for (u32 i = 0; i + 16 <= floats; i += 4) {
                if (!LooksLikeProjection(f + i)) {
                    continue;
                }
                t.camera_found = true;
                gbuffer_cameras.fetch_add(1, std::memory_order_relaxed);
                std::lock_guard lk(temporal_log_mutex);
                TemporalLog& log = temporal_log;
                std::snprintf(log.projection_at, sizeof(log.projection_at),
                              "stage %u slot %u (%u bytes) float %u, draw %u of the pass", stage,
                              cb.slot, cb.size, i, t.pass_draws);
                log.camera.fill(0.0f);
                log.camera_floats = std::min<u32>(floats, u32(log.camera.size()));
                std::memcpy(log.camera.data(), f, log.camera_floats * sizeof(float));
                log.camera_at = i;
                log.camera_valid = true;
                break;
            }
        }
    }
}

/// The scene images DLSS takes: 8-bit colour, or the 16-bit float scene of the game's HDR output.
bool DlssSource(vk::Format format) {
    return format == vk::Format::eR8G8B8A8Unorm || format == vk::Format::eB8G8R8A8Unorm ||
           format == vk::Format::eR16G16B16A16Sfloat;
}

/// What DLSS gets for a frame, made at the display pass's first draw (capture thread) and read
/// when that draw is recorded (a ring: the recorder is at most a few frames behind).
struct UpscaleJob {
    Target* source = nullptr; // the finished scene the display pass samples
    Target* depth = nullptr;
    Target* velocity = nullptr;
    Mat4f reproject{}, projection{};
    bool camera = false;
    float xscale = 0, yscale = 0, xoffset = 0, yoffset = 0, zscale = 0, zoffset = 0;
    std::array<float, 2> jitter{};
    bool reset = false;
    u32 out_w = 0, out_h = 0;
};
std::array<UpscaleJob, 16> upscale_jobs;
u32 upscale_job_next = 0;
std::atomic<u64> upscale_frames{0}, upscale_done{0}, upscale_no_scene{0};
// draws jittered; frames taken as a 3D scene, and as a menu (no history)
std::atomic<u64> jittered_by_depth{0}, upscale_scene{0}, upscale_menu{0};

/// Capture thread, for each draw: scene draws are jittered for DLSS, and the display pass's
/// first draw (the frame's end, before the HUD) takes this frame's inputs.
void NativeTemporal(u64 ctx, DrawPacket& d, Target* const colors[8], Target* depth, u32 count) {
    if (!Dlss::Wanted()) {
        last_display = false;
        return;
    }
    if (depth && depth == scene_frame.depth && colors[3] && colors[3] == scene_frame.velocity &&
        !scene_frame.has_viewport) {
        scene_frame.viewport = d.viewport;
        scene_frame.has_viewport = true;
    }
    // draws into the scene depth but full-screen passes (a quad: the edge column would be left);
    // not the 2D drawn into the scene image without it (menus), which DLSS would smear
    if (depth && depth == jitter_depth && count > 6) {
        jittered_by_depth.fetch_add(1, std::memory_order_relaxed);
        d.viewport.x += scene_jitter[0];
        d.viewport.y += scene_jitter[1];
    }
    u64 base = 0;
    if (const u64 h = Q(ctx + CtxColorTargets)) {
        base = u64(R<u32>(h + 0x10)) << 8;
    }
    const bool display = base && colors[0] && Vulkan::FrameCapture::IsDisplayBuffer(base);
    const bool start = display && !last_display;
    last_display = display;
    if (!display) {
        last_color = colors[0];
        return;
    }
    if (!start) {
        return;
    }
    upscale_frames.fetch_add(1, std::memory_order_relaxed);
    bool sampled = false;
    for (const Slot& slot : d.res[1].slots) {
        sampled |= last_color && slot.target == last_color;
    }
    const SceneFrame& sf = scene_frame;
    // a menu (a small 3D scene under 2D drawn into the same image: the character select, the
    // results): DLSS stays out of it, so the 2D and the waving flag leave no trails
    static const u32 menu_draws = [] {
        const char* v = std::getenv("BB_VK_DLSS_MENU_DRAWS");
        return v ? u32(std::strtoul(v, nullptr, 10)) : 100u;
    }();
    const bool menu = sf.draws < menu_draws;
    if (menu && sampled) {
        // menus are shown as the game draws them: even without history, DLSS doubled the
        // results screen's scrolling background (2026-11-10)
        upscale_menu.fetch_add(1, std::memory_order_relaxed);
    } else if (sampled && sf.depth && sf.velocity && sf.has_viewport &&
               DlssSource(last_color->img.format)) {
        UpscaleJob& j = upscale_jobs[upscale_job_next++ % upscale_jobs.size()];
        j = {};
        j.source = last_color;
        j.depth = sf.depth;
        j.velocity = sf.velocity;
        j.camera = sf.camera;
        j.reproject = sf.reproject;
        j.projection = sf.projection;
        const vk::Viewport& vp = sf.viewport;
        j.xscale = vp.width * 0.5f;
        j.yscale = vp.height * 0.5f; // negative: y flipped as drawn
        j.xoffset = vp.x + vp.width * 0.5f;
        j.yoffset = vp.y + vp.height * 0.5f;
        // OpenGL-style clip depth (-1..1; the projection's [14] is -2fn/(f-n))
        j.zscale = (vp.maxDepth - vp.minDepth) * 0.5f;
        j.zoffset = (vp.maxDepth + vp.minDepth) * 0.5f;
        const bool jittered = jitter_depth == sf.depth;
        j.jitter = jittered ? scene_jitter : std::array<float, 2>{};
        j.reset = !jittered;
        upscale_scene.fetch_add(1, std::memory_order_relaxed);
        j.out_w = colors[0]->img.width;
        j.out_h = colors[0]->img.height;
        d.upscale = &j;
    } else {
        upscale_no_scene.fetch_add(1, std::memory_order_relaxed);
    }
    // only a frame DLSS takes is jittered: its jitter is taken off again
    jitter_depth = d.upscale && !menu ? sf.depth : nullptr;
    scene_jitter = Dlss::NextJitter();
    scene_frame = {};
}

/// The image DLSS writes (recorder thread): a target of its own, sampled by the display pass
/// in place of the scene.
std::unique_ptr<Target> dlss_output;

Target* DlssOutput(u32 w, u32 h, vk::Format format, u32 comp_swap) {
    if (dlss_output && dlss_output->img.width == w && dlss_output->img.height == h &&
        dlss_output->img.format == format) {
        return dlss_output.get();
    }
    const Vulkan::Instance* inst = instance.load();
    if (!inst) {
        return nullptr;
    }
    if (dlss_output) {
        DestroyTarget(*inst, *dlss_output);
        dlss_output.reset();
    }
    using U = vk::ImageUsageFlagBits;
    const vk::ImageCreateInfo ici{
        .imageType = vk::ImageType::e2D,
        .format = format,
        .extent = {w, h, 1},
        .mipLevels = 1,
        .arrayLayers = 1,
        .samples = vk::SampleCountFlagBits::e1,
        .tiling = vk::ImageTiling::eOptimal,
        .usage = U::eStorage | U::eSampled | U::eTransferSrc | U::eTransferDst,
        .sharingMode = vk::SharingMode::eExclusive,
        .initialLayout = vk::ImageLayout::eUndefined,
    };
    VmaAllocationCreateInfo aci{};
    aci.usage = VMA_MEMORY_USAGE_AUTO_PREFER_DEVICE;
    aci.flags = VMA_ALLOCATION_CREATE_DEDICATED_MEMORY_BIT;
    VkImage image = VK_NULL_HANDLE;
    VmaAllocation allocation = nullptr;
    const VkImageCreateInfo& raw = ici;
    if (vmaCreateImage(inst->GetAllocator(), &raw, &aci, &image, &allocation, nullptr) !=
        VK_SUCCESS) {
        std::printf("Native Vulkan: DLSS: its %ux%u output could not be made\n", w, h);
        return nullptr;
    }
    auto view_of = [&](vk::ImageViewType type) {
        auto [vr, view] = inst->GetDevice().createImageView({
            .image = image,
            .viewType = type,
            .format = format,
            .subresourceRange = {vk::ImageAspectFlagBits::eColor, 0, 1, 0, 1},
        });
        return vr == vk::Result::eSuccess ? VkImageView(view) : VK_NULL_HANDLE;
    };
    dlss_output = std::make_unique<Target>();
    Target& t = *dlss_output;
    t.img.image = image;
    t.allocation = allocation;
    t.view = view_of(vk::ImageViewType::e2D);
    t.view_array = view_of(vk::ImageViewType::e2DArray);
    t.img.attach = t.view;
    t.img.width = w;
    t.img.height = h;
    t.img.format = format;
    t.img.layout = vk::ImageLayout::eUndefined;
    t.comp_swap = comp_swap;
    t.bytes = u64(w) * h * 4;
    target_bytes.fetch_add(t.bytes, std::memory_order_relaxed);
    if (!t.view || !t.view_array) {
        DestroyTarget(*inst, t);
        dlss_output.reset();
        return nullptr;
    }
    return &t;
}

/// Recorder thread: DLSS before the display pass's first draw, which then samples its output.
void UpscaleForDisplay(DrawPacket& d) {
    const UpscaleJob& j = *d.upscale;
    Target* const src = j.source;
    if (!src || !j.depth || !j.velocity || !DlssSource(src->img.format)) {
        return;
    }
    Target* const out = DlssOutput(j.out_w, j.out_h, src->img.format, src->comp_swap);
    if (!out) {
        return;
    }
    if (!pending_copies.empty()) { // copies into what DLSS reads are made first
        BeforeRead(&src->img);
        BeforeRead(&j.depth->img);
        BeforeRead(&j.velocity->img);
    }
    Dlss::Frame f;
    f.color = &src->img;
    f.color_view = src->view;
    f.hdr = src->img.format == vk::Format::eR16G16B16A16Sfloat;
    f.depth = &j.depth->img;
    f.depth_view = j.depth->view; // the depth aspect
    f.velocity = &j.velocity->img;
    f.velocity_view = j.velocity->view;
    f.reproject = j.reproject;
    f.projection = j.projection;
    f.camera = j.camera;
    f.xscale = j.xscale;
    f.yscale = j.yscale;
    f.xoffset = j.xoffset;
    f.yoffset = j.yoffset;
    f.zscale = j.zscale;
    f.zoffset = j.zoffset;
    f.jitter = j.jitter;
    f.reset = j.reset;
    f.output = &out->img;
    f.output_view = out->view;
    if (!Dlss::Upscale(f)) {
        return;
    }
    upscale_done.fetch_add(1, std::memory_order_relaxed);
    for (std::size_t stage = 0; stage < std::size(d.res); ++stage) {
        StageRes& res = d.res[stage];
        Ref& constants = d.cb[stage][13];
        auto* info = constants.data && constants.size >= sizeof(InfoCB) ?
                         reinterpret_cast<InfoCB*>(constants.data) : nullptr;
        for (std::size_t index = 0; index < std::size(res.slots); ++index) {
            Slot& slot = res.slots[index];
            if (slot.target == src) {
                slot.target = out;
                if (info) info->tscale[index] = 1.0f;
            }
        }
    }
}

/// One line every 5 seconds.
void ReportTemporalInputs(double seconds) {
    const u64 passes = gbuffer_passes.exchange(0), cams = gbuffer_cameras.exchange(0);
    TemporalLog t;
    {
        std::lock_guard lk(temporal_log_mutex);
        t = temporal_log;
    }
    if (Dlss::Wanted()) {
        const u64 frames = upscale_frames.exchange(0), done = upscale_done.exchange(0),
                  no_scene = upscale_no_scene.exchange(0), by_depth = jittered_by_depth.exchange(0),
                  scene = upscale_scene.exchange(0), menu = upscale_menu.exchange(0);
        std::printf("Native Vulkan: DLSS: %.1f frames/s, %.1f upscaled, %.1f without a scene; "
                    "%.1f as a scene, %.1f menus left as drawn; jittered draws/s %.0f\n",
                    frames / seconds, done / seconds, no_scene / seconds, scene / seconds,
                    menu / seconds, by_depth / seconds);
    }
    if (!passes) {
        std::printf("Native Vulkan: temporal inputs: no G-buffer pass\n");
        return;
    }
    float fov = 0, near_plane = 0, far_plane = 0;
    if (t.camera_valid) {
        const float* p = &t.camera[t.camera_at];
        const float a = p[10], b = p[14];
        if (p[5] > 0.0f && a != 1.0f && a != -1.0f) {
            fov = 2.0f * std::atan(1.0f / p[5]) * 57.29578f;
            near_plane = std::abs(b / (a - 1.0f));
            far_plane = std::abs(b / (a + 1.0f));
        }
    }
    std::printf("Native Vulkan: temporal inputs: %.1f G-buffer passes/s, %.1f with the camera; "
                "depth %ux%u %s, velocity %ux%u %s; viewport %d,%d %dx%d z %.2f-%.2f; camera fov "
                "%.1f deg, near %.2f, far %.0f; projection at %s; first draw's vertex constants "
                "(slot:bytes) %s; draws in the last passes %u %u %u %u\n",
                passes / seconds, cams / seconds, t.depth_w, t.depth_h,
                vk::to_string(t.depth_format).c_str(), t.vel_w, t.vel_h,
                vk::to_string(t.vel_format).c_str(), t.viewport.x, t.viewport.y, t.viewport.w,
                t.viewport.h, t.viewport.zmin, t.viewport.zmax, fov, near_plane, far_plane,
                t.projection_at[0] ? t.projection_at : "none", t.first_cbs[0] ? t.first_cbs : "none",
                t.recent_draws[0], t.recent_draws[1], t.recent_draws[2], t.recent_draws[3]);
    std::printf("Native Vulkan: temporal inputs: the passes drew into the previous one's depth: "
                "%d %d %d %d\n",
                t.same_depth[0], t.same_depth[1], t.same_depth[2], t.same_depth[3]);
    static u32 dumped_sizes[8] = {};
    const bool new_size = t.camera_valid &&
                          std::find(std::begin(dumped_sizes), std::end(dumped_sizes),
                                    t.camera_floats) == std::end(dumped_sizes);
    if (new_size) {
        if (u32* slot = std::find(std::begin(dumped_sizes), std::end(dumped_sizes), 0u);
            slot != std::end(dumped_sizes)) {
            *slot = t.camera_floats;
        }
    }
    if (t.reproject_votes) {
        // how far the camera moved: the reprojection against the projection alone
        float moved = 0.0f;
        for (int k = 0; k < 16; ++k) {
            moved = std::max(moved, std::abs(t.reproject[k] - t.projection[k]));
        }
        const auto& m = t.reproject;
        std::printf("Native Vulkan: camera motion: %u of %u draws agree; differs from the "
                    "projection by %g; rows x [%g %g %g %g] y [%g %g %g %g] w [%g %g %g %g]\n",
                    t.reproject_votes, t.reproject_draws, moved, m[0], m[4], m[8], m[12], m[1],
                    m[5], m[9], m[13], m[3], m[7], m[11], m[15]);
    }
    if (new_size) {
        // lab: the camera's constants, one row of 4 floats per line (column-major matrices)
        std::printf("Native Vulkan: camera constants (%u floats, projection at %u):\n",
                    t.camera_floats, t.camera_at);
        for (u32 row = 0; row + 4 <= t.camera_floats && row < 96; row += 4) {
            std::printf("  [%3u] %12g %12g %12g %12g\n", row, t.camera[row], t.camera[row + 1],
                        t.camera[row + 2], t.camera[row + 3]);
        }
    }
}

void DrawFrom(u64 ctx, u64 dev, bool indexed, u32 count, u64 index_addr) {
    lap.Start();
    const u64 vsh = Q(ctx + CtxVs);
    ShaderInfo* vs = Resolve(vsh, "vertex");
    const u64 psh = Q(ctx + CtxPs);
    ShaderInfo* ps = psh ? Resolve(psh, "pixel") : nullptr;
    // an export shader feeds a geometry shader (which carries its own copy VS)
    const u64 gsh = vs && vs->kind == "es" ? Q(ctx + CtxGs) : 0;
    ShaderInfo* gs = gsh ? Resolve(gsh, "geometry") : nullptr;
    if (!vs || (psh && !ps) || (gsh && !gs)) {
        missing_shader.fetch_add(1, std::memory_order_relaxed);
        return;
    }
    if ((vs->kind != "vs" && vs->kind != "es") || (ps && ps->kind != "ps") || (gs && gs->kind != "gs")) {
        wrong_stage.fetch_add(1, std::memory_order_relaxed);
        return;
    }
    // Request every stage now, even when the first one is still loading.
    bool ready = ModuleReady(*vs);
    if (ps) {
        ready &= ModuleReady(*ps);
    }
    if (gs) {
        ready &= ModuleReady(*gs);
    }
    if (!ready && !(pipeline_wait_ms && WaitForModules(vs, ps, gs))) {
        skipped_compiling.fetch_add(1, std::memory_order_relaxed);
        return;
    }
    ObserveScene(ctx, false);
    Target* colors[8]{};
    bool any_color = false;
    for (int i = 0; i < 8; ++i) {
        if (const u64 h = Q(ctx + CtxColorTargets + i * 8)) {
            colors[i] = ColorTarget(h);
            any_color |= colors[i] != nullptr;
            if (colors[i] && !missed_copies.empty()) {
                missed_copies.erase(u64(R<u32>(h + 0x10)) << 8); // drawn to: up to date again
            }
        }
    }
    const u64 dh = Q(ctx + CtxDepthTarget);
    Target* depth_target = dh ? DepthTarget(dh) : nullptr;
    if (!any_color && !depth_target) {
        no_target.fetch_add(1, std::memory_order_relaxed);
        return;
    }
    resolved.fetch_add(1, std::memory_order_relaxed);
    ProbeTemporalInputs(ctx, colors, depth_target);
    if (drawing) {
        // with a GS, the ES runs as the vertex stage and its outputs feed the GS directly (the
        // ES -> GS ring of the PS4 becomes the pipeline's own interface, as in the D3D11 port)
        Draw(ctx, dev, vsh, *vs, psh, ps, gsh, gs, colors, depth_target, indexed, count, index_addr);
        EndOp();
        return;
    }
    // stage 4: count only
    StageRes vres, pres;
    BindStage(true, *vs, ctx, dev, vres);
    if (ps) {
        BindStage(false, *ps, ctx, dev, pres);
    }
    VertexInput vi;
    FetchVertices(ctx, vsh, *vs, vi, [] { return 0u; });
}

void SubmitNow() {
    submits_seen.fetch_add(1, std::memory_order_relaxed);
    Geo::Collect();
    Tex::Collect();
    SubmitPacket& sp = Push(Op::Submit, open_batch->submits);
    sp.shown.clear();
    if (show) {
        // the display buffers the presenter asked for go to General layout for it
        std::lock_guard dl(display_mutex);
        for (const auto& [address, s] : shown) {
            const auto it = targets.find(address);
            if (it != targets.end() && !it->second->img.depth) {
                sp.shown.push_back({address, it->second.get()});
            }
        }
    }
    submits_queued.fetch_add(1, std::memory_order_release);
    Flush();
}

/// Turns the game's captures into batches, in order.
void CaptureThread() {
    BbCpu::Register("bb:NativeCapture");
#ifdef _WIN32
    SetThreadDescription(GetCurrentThread(), L"bb:VkCapture");
#endif
    for (;;) {
        Capture* c = nullptr;
        {
            std::unique_lock lk(capture_mutex);
            capture_cv.wait(lk, [] { return !capture_queue.empty(); });
            c = capture_queue.front();
            capture_queue.pop_front();
        }
        {
            Timer timer(capture_ns);
            std::lock_guard lk(mutex);
            capturing = c;
            const u64 ctx = u64(c->ctx);
            switch (c->kind) {
            case Capture::Kind::Draw:
                DrawFrom(ctx, c->dev, c->indexed, c->count, c->index_addr);
                break;
            case Capture::Kind::Clear:
                ClearFrom(ctx, c->flags, c->has_color ? c->color : nullptr, c->stencil, c->depth);
                break;
            case Capture::Kind::Copy:
                if (CopyTexture(0, c->copy_src, c->copy_dst, c->copy_p)) {
                    std::lock_guard kl(copies_known_mutex);
                    copies_known.insert(c->copy_key);
                }
                break;
            case Capture::Kind::Submit:
                SubmitNow();
                break;
            }
            capturing = nullptr;
        }
        // the game's thread is woken in batches (one wake per freed capture was ~6% of this
        // thread in the adventure hub, and the game woke and waited again for each draw), and
        // the count of captures done is notified only to a waiter
        bool wake = false;
        {
            std::lock_guard lk(capture_mutex);
            capture_free.push_back(c);
            wake = free_waiters && (capture_free.size() >= 32 || capture_queue.empty());
        }
        if (wake) {
            capture_free_cv.notify_all();
        }
        captures_done.fetch_add(1, std::memory_order_seq_cst);
        if (done_waiters.load(std::memory_order_seq_cst)) {
            captures_done.notify_all();
        }
    }
}
} // namespace

void OnDraw(bool indexed, std::uint32_t count, std::uint64_t index_addr) {
    if (!enabled) {
        return;
    }
    draws.fetch_add(1, std::memory_order_relaxed);
    const u64 dev = Q(image_base + DeviceGlobal);
    const u64 ctx = dev ? Q(dev + DevContext) : 0;
    if (!ctx) {
        no_context.fetch_add(1, std::memory_order_relaxed);
        return;
    }
    Timer timer(draw_ns);
    if (!capture_thread) {
        std::lock_guard lk(mutex);
        DrawFrom(ctx, dev, indexed, count, index_addr);
        return;
    }
    Capture& c = TakeCapture();
    c.kind = Capture::Kind::Draw;
    c.dev = dev;
    c.indexed = indexed;
    c.count = count;
    c.index_addr = index_addr;
    KeepContext(c, ctx, true, true);
    const u64 cctx = u64(c.ctx);
    const u64 vsh = Q(cctx + CtxVs);
    // the buffer resources of the streams the vertex shader reads (the others may be stale)
    if (vsh) {
        for (u32 slots = StreamSlots(cctx, vsh); slots; slots &= slots - 1) {
            const int slot = std::countr_zero(slots);
            Keep(c, CtxVertexBuffers + slot * 8, c.buffers[slot], BufferBytes);
        }
    }
    const u32 prim = R<u32>(cctx + CtxPrimType);
    if (indexed && prim != 5 && prim != 6) { // fans and quads read the indices themselves
        Keep(c, CtxIndexBuffer, c.index_buffer, BufferBytes);
    }
    KeepTextures(c, CtxVsTextures, c.tsharps[0]);
    KeepTextures(c, CtxPsTextures, c.tsharps[1]);
    CaptureConstants(c, 0, vsh);
    CaptureConstants(c, 1, Q(cctx + CtxPs));
    // only used when the vertex shader is an export shader (Crash's fur shells), which the
    // capture thread finds out: the engine's shader objects stay, so a stale one reads safely
    CaptureConstants(c, 2, Q(cctx + CtxGs));
    Hand(c);
}

/// Lab: a submission that came much later than usual (a hitch) is logged with what happened
/// since the last one: pipelines compiling, draws left out for them, the game waiting for the
/// capture thread, and the GPU time of the last finished command buffer.
void NoteHitch() {
    using Clock = std::chrono::steady_clock;
    static Clock::time_point last{};
    static double average_ms = 0;
    static u64 last_skipped = 0, last_compiled = 0, last_wait = 0, last_print_ns = 0, hitches = 0;
    static u64 last_sections[SecCount]{};
    static u64 last_made = 0, last_made_bytes = 0;
    u64 made = 0, made_bytes = 0;
    Tex::Made(&made, &made_bytes);
    u64 sections[SecCount];
    for (int i = 0; i < SecCount; ++i) {
        sections[i] = section_ns[i].load(std::memory_order_relaxed);
    }
    const auto now = Clock::now();
    const u64 skipped = skipped_compiling.load(), compiled = compiles_done.load(),
              wait = capture_wait_ns.load();
    if (last != Clock::time_point{}) {
        const double ms = std::chrono::duration<double, std::milli>(now - last).count();
        const u64 now_ns =
            u64(std::chrono::duration_cast<std::chrono::nanoseconds>(now.time_since_epoch()).count());
        if (average_ms > 0 && ms > 25.0 && ms > 2.0 * average_ms) {
            ++hitches;
            if (now_ns - last_print_ns > 500'000'000ull) { // at most two lines a second
                last_print_ns = now_ns;
                std::printf("Native Vulkan: hitch %.1f ms (usual %.1f; %llu so far): %llu pipelines "
                            "compiled, %llu draws left out compiling, game waited %.1f ms for the "
                            "capture thread, last GPU command buffer %.1f ms\n",
                            ms, average_ms, (unsigned long long)hitches,
                            (unsigned long long)(compiled - last_compiled),
                            (unsigned long long)(skipped - last_skipped), (wait - last_wait) / 1e6,
                            Gpu::LastGpuNs() / 1e6);
                std::string spent;
                for (int i = 0; i < SecCount; ++i) {
                    const double ms = (sections[i] - last_sections[i]) * TscNs() / 1e6;
                    if (ms >= 0.5) {
                        char b[64];
                        std::snprintf(b, sizeof(b), " %s %.1f ms", DrawSectionNames[i], ms);
                        spent += b;
                    }
                }
                std::printf("Native Vulkan:   hitch time by section (capture thread, then | recorder):%s\n",
                            spent.empty() ? " none over 0.5 ms" : spent.c_str());
                std::printf("Native Vulkan:   made in it: %llu textures (%.1f MiB)\n",
                            (unsigned long long)(made - last_made), (made_bytes - last_made_bytes) / 1048576.0);
            }
        }
        average_ms = average_ms > 0 ? average_ms * 0.95 + std::min(ms, 100.0) * 0.05 : ms;
    }
    last = now;
    std::copy(std::begin(sections), std::end(sections), std::begin(last_sections));
    last_made = made;
    last_made_bytes = made_bytes;
    last_skipped = skipped;
    last_compiled = compiled;
    last_wait = wait;
}

void OnSubmit() {
    if (!drawing) {
        return;
    }
    NoteHitch();
    Timer timer(submit_ns);
    if (!capture_thread) {
        std::lock_guard lk(mutex);
        SubmitNow();
        return;
    }
    // done before the submission goes on: the engine reuses the memory of its draws (vertices,
    // indices, textures) once the GPU has run the submission
    Capture& c = TakeCapture();
    c.kind = Capture::Kind::Submit;
    WaitCaptured(Hand(c));
}

namespace {
#ifdef _WIN32
/// Lab: under RenderDoc, F11 captures this renderer's next command buffers. RenderDoc's own frame
/// (present to present) misses them: they go out of step with shadPS4's presenter.
void RenderDocCapture(bool after_submit) {
    static RENDERDOC_API_1_1_2* api = [] {
        RENDERDOC_API_1_1_2* found = nullptr;
        if (HMODULE m = GetModuleHandleA("renderdoc.dll")) {
            if (auto get = reinterpret_cast<pRENDERDOC_GetAPI>(GetProcAddress(m, "RENDERDOC_GetAPI"))) {
                if (get(eRENDERDOC_API_Version_1_1_2, reinterpret_cast<void**>(&found)) != 1) {
                    found = nullptr;
                }
            }
        }
        std::printf("Native Vulkan: RenderDoc %s (F11 captures this renderer's next submissions)\n",
                    found ? "found" : "not loaded");
        return found;
    }();
    static int remaining = 0;
    static bool was_down = false;
    if (!api || !after_submit) {
        return;
    }
    if (remaining > 0 && --remaining == 0) {
        api->EndFrameCapture(nullptr, nullptr);
        std::printf("Native Vulkan: RenderDoc capture ended\n");
    }
    const bool down = (GetAsyncKeyState(VK_F11) & 0x8000) != 0;
    if (down && !was_down && remaining == 0) {
        api->StartFrameCapture(nullptr, nullptr);
        // BB_VK_RD_SUBMITS: how many submissions (default 2, about one frame)
        const char* n = std::getenv("BB_VK_RD_SUBMITS");
        remaining = n && std::atoi(n) > 0 ? std::atoi(n) : 2;
        std::printf("Native Vulkan: RenderDoc capture started\n");
    }
    was_down = down;
    // lab (scripted runs): a file logs/rd_trigger asks for RenderDoc's own whole-frame capture of
    // the next frame (as its F12 key does) and is removed
    std::error_code ec;
    if (fs::exists("logs/rd_trigger", ec)) {
        fs::remove("logs/rd_trigger", ec);
        api->TriggerCapture();
        std::printf("Native Vulkan: RenderDoc frame capture requested (logs/rd_trigger)\n");
    }
}
#else
void RenderDocCapture(bool) {}
#endif

void RunSubmit(const SubmitPacket& sp) {
    for (const auto& [address, t] : sp.shown) {
        BeforeRead(&t->img); // the presenter reads it
        Gpu::Use(t->img, vk::ImageLayout::eGeneral);
        std::lock_guard dl(display_mutex);
        shown[address] = Shown{t->img.image, t->img.format, t->img.width, t->img.height};
    }
    Gpu::Submit();
    RenderDocCapture(true);
    {
        std::lock_guard rl(recorded_mutex);
        const u64 k = submits_recorded.load(std::memory_order_relaxed) + 1;
        submit_values[k % SubmitValueRing].store(Gpu::Submitted(), std::memory_order_relaxed);
        submits_recorded.store(k, std::memory_order_release);
    }
    recorded_cv.notify_all();
}

void RunRetire(std::unique_ptr<Target>& t) {
    FlushCopiesFrom(&t->img);
    DropCopyInto(&t->img);
    Gpu::EndRendering(); // the open pass may be drawing to it
    DestroyTarget(*instance.load(), *t); // its image goes once the GPU is done with it
    t.reset();
}

/// Records a batch in order (the recorder thread, or the game's with BB_VK_RECORD_THREAD=0).
void RunBatch(Batch& b) {
    std::lock_guard g(gpu_mutex);
    recording_seq = b.seq;
    for (const auto [op, i] : b.ops) {
        switch (op) {
        case Op::Draw:
            RecordDraw(b.draws[i]);
            break;
        case Op::Clear:
            RunClear(b.clears[i]);
            break;
        case Op::Copy:
            RunCopy(b.copies[i]);
            break;
        case Op::GeoUpload: {
            GeoUploadPacket& u = b.geo_uploads[i];
            if (ToRing(u.data)) {
                const vk::BufferCopy region{.srcOffset = u.data.offset, .dstOffset = u.dst_offset,
                                            .size = u.data.size};
                Gpu::Prelude().copyBuffer(u.data.buffer, u.dst, region);
            }
            break;
        }
        case Op::TexRetire: {
            // after the draws captured before it; cached sets may hold its views
            // (a retired texture's image and views usually go back to the texture pool and are
            // not destroyed: the cached sets stay; only destroyed views drop them, then)
            Tex::Texture* t = b.tex_retired[i];
            Gpu::Defer([t] {
                // its swizzled views go first, before its image may (pooled views keep none:
                // they are made again for the next texture using them)
                std::vector<VkImageView> destroyed;
                {
                    std::lock_guard lk(swizzle_mutex);
                    TakeSwizzledLocked({t->view, t->view_array}, destroyed);
                }
                const vk::Device dev = instance.load()->GetDevice();
                for (const VkImageView v : destroyed) {
                    dev.destroyImageView(v);
                }
                Tex::Destroy(t, destroyed);
                ViewsDestroyed(destroyed);
            });
            break;
        }
        case Op::GeoFree: {
            const GeoFreePacket f = b.geo_frees[i];
            const VmaAllocator vma = instance.load()->GetAllocator();
            Gpu::Defer([vma, f] { vmaDestroyBuffer(vma, f.buffer, f.allocation); });
            break;
        }
        case Op::Retire:
            RunRetire(b.retired[i]);
            break;
        case Op::Submit:
            RunSubmit(b.submits[i]);
            break;
        }
    }
}

/// Hands the open batch to the recorder (the capture thread, under `mutex`): waits when the
/// recorder is a whole queue behind.
void Flush() {
    if (open_batch->ops.empty()) {
        return;
    }
    if (!record_thread) {
        RunBatch(*open_batch);
        open_batch->Clear();
        OpenBatch(open_batch);
        return;
    }
    std::unique_lock lk(queue_mutex);
    queued_batches.push_back(open_batch);
    queue_cv.notify_one();
    if (free_batches.empty()) {
        batch_waits.fetch_add(1, std::memory_order_relaxed);
        free_cv.wait(lk, [] { return !free_batches.empty(); });
    }
    // the batch freed last: its packets and arena are the likeliest still in the caches
    OpenBatch(free_batches.back());
    free_batches.pop_back();
}

void RecorderThread() {
    BbCpu::Register("bb:NativeRecorder");
#ifdef _WIN32
    SetThreadDescription(GetCurrentThread(), L"bb:VkRecorder");
#endif
    for (;;) {
        Batch* b = nullptr;
        {
            std::unique_lock lk(queue_mutex);
            queue_cv.wait(lk, [] { return !queued_batches.empty(); });
            b = queued_batches.front();
            queued_batches.pop_front();
        }
        RunBatch(*b);
        b->Clear();
        {
            std::lock_guard lk(queue_mutex);
            free_batches.push_back(b);
        }
        free_cv.notify_one();
    }
}

// resident geometry's uploads and frees go through the queue too (Geo::Host)
u64 GeoSerial() {
    return submits_queued.load(std::memory_order_relaxed);
}
void GeoUpload(const void* src, u64 n, VkBuffer dst, u64 dst_offset) {
    GeoUploadPacket& u = Push(Op::GeoUpload, open_batch->geo_uploads);
    u.data = Stage(n, 16);
    std::memcpy(u.data.data, src, n);
    u.dst = dst;
    u.dst_offset = dst_offset;
}
void GeoFree(VkBuffer buffer, VmaAllocation allocation) {
    Push(Op::GeoFree, open_batch->geo_frees) = GeoFreePacket{buffer, allocation};
}
void TexRetire(Tex::Texture* texture) {
    Push(Op::TexRetire, open_batch->tex_retired) = texture;
}

/// The batches and, unless BB_VK_RECORD_THREAD=0, the recorder thread (once Gpu is up).
void StartRecorder() {
    for (Batch& b : batch_pool) {
        free_batches.push_back(&b);
    }
    OpenBatch(free_batches.front());
    free_batches.pop_front();
    const char* rt = std::getenv("BB_VK_RECORD_THREAD");
    record_thread = !(rt && rt[0] == '0');
    if (record_thread) {
        std::thread(RecorderThread).detach();
    }
    for (Capture& c : capture_pool) {
        capture_free.push_back(&c);
    }
    const char* ct = std::getenv("BB_VK_CAPTURE_THREAD");
    if (!(ct && ct[0] == '0')) {
        std::thread(CaptureThread).detach();
        capture_thread = true; // under `mutex`: no draw is being captured
    }
    std::printf("Native Vulkan: draws %s\n",
                capture_thread ? "are taken on their own thread from what the game's thread keeps "
                                 "of them (BB_VK_CAPTURE_THREAD=0: on the game's thread)"
                               : "are taken on the game's thread (BB_VK_CAPTURE_THREAD=0)");
    std::printf("Native Vulkan: %s\n",
                record_thread ? "draws are captured on the game's thread and recorded on their own "
                                "thread (BB_VK_RECORD_THREAD=0: on the game's thread)"
                              : "draws are recorded on the game's thread (BB_VK_RECORD_THREAD=0)");
}
} // namespace

bool DrawsAlone() {
    return alone.load(std::memory_order_relaxed);
}

bool Drawing() {
    return drawing;
}

std::uint64_t SubmissionsQueued() {
    return submits_queued.load(std::memory_order_acquire);
}

bool WaitSubmissionDone(std::uint64_t k, std::uint64_t timeout_ns) {
    if (k == 0) {
        return true;
    }
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::nanoseconds(timeout_ns);
    u64 value;
    {
        std::unique_lock rl(recorded_mutex);
        if (!recorded_cv.wait_until(rl, deadline, [k] {
                return submits_recorded.load(std::memory_order_acquire) >= k;
            })) {
            return false;
        }
        value = submit_values[k % SubmitValueRing].load(std::memory_order_relaxed);
    }
    const auto left = deadline - std::chrono::steady_clock::now();
    return Gpu::WaitDone(value, u64(std::max<s64>(0, std::chrono::duration_cast<std::chrono::nanoseconds>(left).count())));
}

bool GpuTimeline() {
    return Gpu::HasTimeline();
}

bool Display(std::uint64_t address, std::uint32_t wanted, std::uint64_t* image,
             std::uint32_t* view_format, std::uint32_t* width, std::uint32_t* height) {
    frames_asked.fetch_add(1, std::memory_order_relaxed);
    if (!show) {
        return false;
    }
    if (record_thread) {
        // the submissions so far (this frame's among them) are recorded and on the queue first
        const u64 want = submits_queued.load(std::memory_order_acquire);
        std::unique_lock rl(recorded_mutex);
        recorded_cv.wait_for(rl, std::chrono::milliseconds(200),
                             [want] { return submits_recorded.load(std::memory_order_acquire) >= want; });
    }
    std::lock_guard lk(display_mutex);
    const Shown& s = shown[address]; // asks OnSubmit to hand this buffer over from now on
    if (!s.image) {
        return false;
    }
    vk::Format f = s.format;
    if (f == vk::Format::eR8G8B8A8Unorm || f == vk::Format::eR8G8B8A8Srgb) {
        // our image holds the shader's logical channels; view it with the presenter's sRGB-ness
        const vk::Format w = vk::Format(wanted);
        const bool srgb = w == vk::Format::eB8G8R8A8Srgb || w == vk::Format::eR8G8B8A8Srgb ||
                          w == vk::Format::eA8B8G8R8SrgbPack32;
        f = srgb ? vk::Format::eR8G8B8A8Srgb : vk::Format::eR8G8B8A8Unorm;
    }
    *image = reinterpret_cast<std::uint64_t>(s.image);
    *view_format = u32(f);
    *width = s.width;
    *height = s.height;
    return true;
}
} // namespace BbNativeVk
