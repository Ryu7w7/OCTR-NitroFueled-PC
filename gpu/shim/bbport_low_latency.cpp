// SPDX-License-Identifier: GPL-2.0-or-later
#include "bbport_low_latency.h"

#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <memory>
#include <mutex>

#ifdef _WIN32
#include <windows.h>
#endif

#include "bbport_d3d11.h"
#include "bbport_native_signals.h"
#include "bbport_settings.h"
#include "video_core/renderer_vulkan/vk_common.h"
#include "video_core/renderer_vulkan/vk_instance.h"

namespace BbLatency {
namespace {
using Clock = std::chrono::steady_clock;
using u64 = std::uint64_t;
using u32 = std::uint32_t;

// VkLatencyMarkerNV and NVAPI's NV_LATENCY_MARKER_TYPE share these values.
enum Marker : u32 { SimStart = 0, SimEnd = 1, SubmitStart = 2, SubmitEnd = 3, PresentBegin = 4, PresentDone = 5 };

std::atomic<int> backend{None};
std::atomic<u64> guest_frame{1}, prepared{0}, render_started{0}, render_ended{0}, presented{0};
std::atomic<float> measured_ms{0.0f};
std::mutex mutex; // the swapchain, the mode set and every driver call on them
int applied_mode = -1;

// the game's thread only
u64 slept_frame = 0, slept_ns = 0, slept_frames = 0;
Clock::time_point slept_report{};

vk::Device device{};
vk::SwapchainKHR swapchain{};
vk::Semaphore sleep_semaphore{};
u64 sleep_value = 0;

const char* ModeName(int mode) {
    return mode == 2 ? "on + boost" : mode == 1 ? "on" : "off";
}

int WantedMode() {
    return std::clamp(BbSettings::Get().low_latency.load(std::memory_order_relaxed), 0, 2);
}

/// True for the caller that moves `last` up to `id`: one marker of a kind for each frame.
bool First(std::atomic<u64>& last, u64 id) {
    u64 seen = last.load(std::memory_order_relaxed);
    while (seen < id) {
        if (last.compare_exchange_weak(seen, id, std::memory_order_relaxed)) {
            return true;
        }
    }
    return false;
}

#ifdef _WIN32
// NVAPI (NVIDIA's public nvapi.h, MIT): only what Reflex needs, found through nvapi64.dll's one export.
namespace Nv {
constexpr u32 Initialize = 0x0150e828, SetSleepMode = 0xac1ca9e0, Sleep = 0x852cd1d2,
              GetLatency = 0x1a587f9c, SetMarker = 0xd9984c05;
struct SleepMode {
    u32 version;
    std::uint8_t low_latency, boost;
    u32 minimum_interval_us;
    std::uint8_t use_markers, use_min_queue_time, reserved[30];
};
static_assert(sizeof(SleepMode) == 44);
struct MarkerParams {
    u32 version;
    u64 frame;
    u32 type;
    u64 reserved0;
    std::uint8_t reserved[56];
};
static_assert(sizeof(MarkerParams) == 88);
struct FrameReport {
    u64 frame, input, sim_start, sim_end, submit_start, submit_end, present_start, present_end, driver_start,
        driver_end, queue_start, queue_end, gpu_start, gpu_end;
    u32 gpu_active_us, gpu_frame_us;
    u64 camera;
    u32 cross_adapter_us, ai_us;
    std::uint8_t reserved[104];
};
static_assert(sizeof(FrameReport) == 240);
struct Latency {
    u32 version;
    FrameReport frames[64];
    std::uint8_t reserved[32];
};
template <typename T>
constexpr u32 Version = u32(sizeof(T)) | (1u << 16);
int (*set_sleep_mode)(void*, SleepMode*);
int (*sleep)(void*);
int (*get_latency)(void*, Latency*);
int (*set_marker)(void*, MarkerParams*);
void* d3d_device;
} // namespace Nv
#endif

void Note(Marker marker, u64 id) {
    const int kind = backend.load(std::memory_order_relaxed);
    if (kind == Reflex) {
        std::scoped_lock lock{mutex};
        if (swapchain) {
            const vk::SetLatencyMarkerInfoNV info{.presentID = id, .marker = vk::LatencyMarkerNV(marker)};
            device.setLatencyMarkerNV(swapchain, info);
        }
#ifdef _WIN32
    } else if (kind == ReflexD3d11) {
        Nv::MarkerParams info{};
        info.version = Nv::Version<Nv::MarkerParams>;
        info.frame = id;
        info.type = marker;
        Nv::set_marker(Nv::d3d_device, &info);
#endif
    }
}

/// The menu's mode to the driver; nothing while it is unchanged.
void ApplyMode(int mode) {
    std::scoped_lock lock{mutex};
    if (mode == applied_mode) {
        return;
    }
    bool ok = true;
    switch (backend.load(std::memory_order_relaxed)) {
    case Reflex: {
        if (!swapchain) {
            return;
        }
        const vk::LatencySleepModeInfoNV info{.lowLatencyMode = mode != 0, .lowLatencyBoost = mode == 2};
        ok = device.setLatencySleepModeNV(swapchain, info) == vk::Result::eSuccess;
        break;
    }
    case AntiLag:
        if (mode == 0) {
            device.antiLagUpdateAMD(vk::AntiLagDataAMD{.mode = vk::AntiLagModeAMD::eOff});
        }
        break;
#ifdef _WIN32
    case ReflexD3d11: {
        Nv::SleepMode info{};
        info.version = Nv::Version<Nv::SleepMode>;
        info.low_latency = mode != 0;
        info.boost = mode == 2;
        info.use_markers = true; // paced by Note's marks: 107 FPS where the driver's own guess gave 100
        ok = Nv::set_sleep_mode(Nv::d3d_device, &info) == 0;
        break;
    }
#endif
    default:
        return;
    }
    applied_mode = mode; // refused: not asked for again until the mode or the swapchain changes
    std::printf("Low latency: %s%s\n", ModeName(mode), ok ? "" : " refused by the driver");
    std::fflush(stdout);
}

void AntiLagStage(vk::AntiLagStageAMD stage, u64 id) {
    const vk::AntiLagPresentationInfoAMD presentation{.stage = stage, .frameIndex = id};
    device.antiLagUpdateAMD(
        vk::AntiLagDataAMD{.mode = vk::AntiLagModeAMD::eOn, .pPresentationInfo = &presentation});
}

/// The driver's wait before the game's next frame. Never long: without an answer the game goes on.
void Hold(u64 id) {
    switch (backend.load(std::memory_order_relaxed)) {
    case Reflex: {
        vk::Semaphore semaphore;
        u64 value;
        {
            std::scoped_lock lock{mutex};
            if (!swapchain || applied_mode <= 0) {
                return;
            }
            semaphore = sleep_semaphore;
            value = sleep_value + 1;
            const vk::LatencySleepInfoNV info{.signalSemaphore = semaphore, .value = value};
            if (device.latencySleepNV(swapchain, info) != vk::Result::eSuccess) {
                return;
            }
            sleep_value = value;
        }
        (void)device.waitSemaphores(
            vk::SemaphoreWaitInfo{.semaphoreCount = 1, .pSemaphores = &semaphore, .pValues = &value}, 50'000'000);
        break;
    }
    case AntiLag:
        AntiLagStage(vk::AntiLagStageAMD::eInput, id);
        break;
#ifdef _WIN32
    case ReflexD3d11:
        Nv::sleep(Nv::d3d_device);
        break;
#endif
    default:
        break;
    }
}

/// The driver's times of one frame, in microseconds: its number, then every start and end in the order
/// both APIs give them (game, submission, present, driver, queue, GPU).
struct FrameTimes {
    u64 id, sim_start, sim_end, submit_start, submit_end, present_start, present_end, driver_start, driver_end,
        queue_start, queue_end, gpu_start, gpu_end;
};

/// The driver's own times of the last frames: from the game's start of a frame to the GPU's end of it.
/// BB_FRAME_TIMES=<file.csv> (a lab aid) writes every one of them.
void Measure(double& total_ms, double& queue_ms, double& gpu_ms, double& before_ms, u32& count) {
    const auto add = [&](const FrameTimes& f) {
        static u64 seen = 0; // the game's thread only
        if (f.id <= seen || !f.sim_start || f.gpu_end <= f.sim_start || f.gpu_end - f.sim_start > 500'000) {
            return;
        }
        seen = f.id;
        total_ms += double(f.gpu_end - f.sim_start) / 1e3;
        queue_ms += f.gpu_start > f.queue_start && f.queue_start ? double(f.gpu_start - f.queue_start) / 1e3 : 0.0;
        gpu_ms += f.gpu_end > f.gpu_start && f.gpu_start ? double(f.gpu_end - f.gpu_start) / 1e3 : 0.0;
        before_ms += f.submit_start && f.gpu_start > f.submit_start ? double(f.gpu_start - f.submit_start) / 1e3 : 0.0;
        ++count;
        static std::FILE* const csv = [] {
            const char* path = std::getenv("BB_FRAME_TIMES");
            return path && *path ? std::fopen(path, "w") : nullptr;
        }();
        if (csv) {
            const u64* const t = &f.id;
            for (std::size_t i = 0; i < sizeof f / sizeof *t; ++i) {
                std::fprintf(csv, i ? ",%llu" : "%llu", (unsigned long long)t[i]);
            }
            std::fputc('\n', csv);
            std::fflush(csv);
        }
    };
    switch (backend.load(std::memory_order_relaxed)) {
    case Reflex: {
        std::array<VkLatencyTimingsFrameReportNV, 64> reports{};
        for (auto& r : reports) {
            r.sType = VK_STRUCTURE_TYPE_LATENCY_TIMINGS_FRAME_REPORT_NV;
        }
        VkGetLatencyMarkerInfoNV info{.sType = VK_STRUCTURE_TYPE_GET_LATENCY_MARKER_INFO_NV,
                                      .timingCount = u32(reports.size()),
                                      .pTimings = reports.data()};
        {
            std::scoped_lock lock{mutex};
            const auto get = VULKAN_HPP_DEFAULT_DISPATCHER.vkGetLatencyTimingsNV;
            if (!swapchain || !get) {
                return;
            }
            get(device, swapchain, &info);
        }
        for (u32 i = 0; i < std::min<u32>(info.timingCount, u32(reports.size())); ++i) {
            const auto& r = reports[i];
            add({r.presentID, r.simStartTimeUs, r.simEndTimeUs, r.renderSubmitStartTimeUs, r.renderSubmitEndTimeUs,
                 r.presentStartTimeUs, r.presentEndTimeUs, r.driverStartTimeUs, r.driverEndTimeUs,
                 r.osRenderQueueStartTimeUs, r.osRenderQueueEndTimeUs, r.gpuRenderStartTimeUs, r.gpuRenderEndTimeUs});
        }
        break;
    }
#ifdef _WIN32
    case ReflexD3d11: {
        const auto info = std::make_unique<Nv::Latency>();
        info->version = Nv::Version<Nv::Latency>;
        if (Nv::get_latency(Nv::d3d_device, info.get()) != 0) {
            return;
        }
        for (const auto& r : info->frames) {
            add({r.frame, r.sim_start, r.sim_end, r.submit_start, r.submit_end, r.present_start, r.present_end,
                 r.driver_start, r.driver_end, r.queue_start, r.queue_end, r.gpu_start, r.gpu_end});
        }
        break;
    }
#endif
    default:
        break;
    }
}

void Report(Clock::time_point now) {
    static double total = 0, queued = 0, gpu = 0, before = 0;
    static u32 count = 0;
    static Clock::time_point measured{};
    if (now - measured >= std::chrono::milliseconds(400)) { // the driver keeps the last 64 frames
        measured = now;
        Measure(total, queued, gpu, before, count);
    }
    if (now - slept_report < std::chrono::seconds(10)) {
        return;
    }
    if (slept_report != Clock::time_point{} && slept_frames) {
        measured_ms = count ? float(total / count) : 0.0f;
        std::printf("Low latency: %s, held the game %.2f ms a frame (%llu frames)", ModeName(applied_mode),
                    double(slept_ns) / 1e6 / double(slept_frames), (unsigned long long)slept_frames);
        if (count) {
            std::printf("; frame start to GPU end %.1f ms, %.1f ms of it waiting for the GPU (%u measured); "
                        "first draw to GPU start %.1f ms, GPU start to end %.1f ms",
                        total / count, queued / count, count, before / count, gpu / count);
        }
        std::printf("\n");
        std::fflush(stdout);
    }
    slept_report = now;
    slept_ns = slept_frames = 0;
    total = queued = gpu = before = 0;
    count = 0;
}
} // namespace

void GuestFlip() {
    const u64 id = guest_frame.load(std::memory_order_relaxed);
    if (backend.load(std::memory_order_relaxed) != None) {
        Note(SimEnd, id);
        // These engines have submitted the whole frame by now; shadPS4's follows on its own thread and
        // ends it in FlipPrepared.
        if ((BbD3d11::On() || BbSignals::OwnPresent()) && First(render_ended, id)) {
            RenderStart(id);
            Note(SubmitEnd, id);
        }
    }
    guest_frame.store(id + 1, std::memory_order_relaxed);
}

void GuestFlipRefused() {
    prepared.fetch_add(1, std::memory_order_relaxed);
}

void GuestFrameDone() {
    if (backend.load(std::memory_order_relaxed) == None) {
        return;
    }
    const u64 id = guest_frame.load(std::memory_order_relaxed);
    if (id == slept_frame) {
        return; // no flip since the last one
    }
    slept_frame = id;
    const int mode = WantedMode();
    ApplyMode(mode);
    const auto start = Clock::now();
    // Frames that are not shown (a minimised window, a swapchain being made) give the driver no presents
    // to pace by.
    if (mode != 0 && id - presented.load(std::memory_order_relaxed) < 8) {
        Hold(id);
    }
    const auto now = Clock::now();
    slept_ns += u64(std::chrono::duration_cast<std::chrono::nanoseconds>(now - start).count());
    ++slept_frames;
    Note(SimStart, id);
    Report(now);
}

u64 GuestFrame() {
    return guest_frame.load(std::memory_order_relaxed);
}

bool Active() {
    return backend.load(std::memory_order_relaxed) != None && WantedMode() != 0;
}

u64 PreparingFrame() {
    return prepared.load(std::memory_order_relaxed) + 1;
}

u64 FlipPrepared() {
    const u64 id = prepared.fetch_add(1, std::memory_order_relaxed) + 1;
    if (backend.load(std::memory_order_relaxed) != None) {
        RenderStart(id);
        if (First(render_ended, id)) {
            Note(SubmitEnd, id);
        }
    }
    return id;
}

void RenderStart(u64 id) {
    if (id > render_started.load(std::memory_order_relaxed) && backend.load(std::memory_order_relaxed) != None &&
        First(render_started, id)) {
        Note(SubmitStart, id);
    }
}

void PresentStart(u64 id) {
    if (!id) {
        return;
    }
    presented.store(id, std::memory_order_relaxed);
    const int kind = backend.load(std::memory_order_relaxed);
    if (kind == AntiLag) {
        if (applied_mode > 0) {
            AntiLagStage(vk::AntiLagStageAMD::ePresent, id);
        }
    } else if (kind != None) {
        Note(PresentBegin, id);
    }
}

void PresentEnd(u64 id) {
    if (id && backend.load(std::memory_order_relaxed) != None) {
        Note(PresentDone, id);
    }
}

float MeasuredMs() {
    return measured_ms.load(std::memory_order_relaxed);
}

void InitVulkan(const Vulkan::Instance& instance) {
    device = instance.GetDevice();
    int kind = instance.HasLowLatency() ? Reflex : instance.HasAntiLag() ? AntiLag : None;
    if (kind == Reflex) {
        const vk::SemaphoreTypeCreateInfo timeline{.semaphoreType = vk::SemaphoreType::eTimeline};
        const auto [result, semaphore] = device.createSemaphore({.pNext = &timeline});
        if (result != vk::Result::eSuccess) {
            kind = None;
        }
        sleep_semaphore = semaphore;
    }
    std::printf("Low latency: %s\n",
                kind == Reflex    ? "NVIDIA Reflex (VK_NV_low_latency2) available"
                : kind == AntiLag ? "AMD Anti-Lag 2 (VK_AMD_anti_lag) available"
                                  : "not offered by this GPU's driver (NVIDIA Reflex, AMD Anti-Lag 2)");
    BbSettings::Get().low_latency_backend = kind;
    backend = kind;
}

void SwapchainCreated(u64 created) {
    std::scoped_lock lock{mutex};
    swapchain = vk::SwapchainKHR{reinterpret_cast<VkSwapchainKHR>(created)};
    applied_mode = -1;
}

void SwapchainDestroying(u64 destroying) {
    std::scoped_lock lock{mutex};
    if (!swapchain || u64(reinterpret_cast<std::uintptr_t>(static_cast<VkSwapchainKHR>(swapchain))) != destroying) {
        return;
    }
    if (sleep_value) { // the driver signals it through this swapchain
        (void)device.waitSemaphores(vk::SemaphoreWaitInfo{.semaphoreCount = 1,
                                                          .pSemaphores = &sleep_semaphore,
                                                          .pValues = &sleep_value},
                                    100'000'000);
    }
    swapchain = nullptr;
    applied_mode = -1;
}

void InitD3d11([[maybe_unused]] void* d3d_device) {
#ifdef _WIN32
    const char* const off = std::getenv("BB_LOW_LATENCY");
    if (off && !std::strcmp(off, "disabled")) {
        return;
    }
    const HMODULE nvapi = LoadLibraryExW(L"nvapi64.dll", nullptr, LOAD_LIBRARY_SEARCH_SYSTEM32);
    const auto query = nvapi ? reinterpret_cast<void* (*)(u32)>(GetProcAddress(nvapi, "nvapi_QueryInterface"))
                             : nullptr;
    const auto find = [&]<typename F>(F& function, u32 id) {
        function = reinterpret_cast<F>(query(id));
        return function != nullptr;
    };
    int (*initialize)() = nullptr;
    bool ok = query && find(initialize, Nv::Initialize) && find(Nv::set_sleep_mode, Nv::SetSleepMode) &&
              find(Nv::sleep, Nv::Sleep) && find(Nv::get_latency, Nv::GetLatency) &&
              find(Nv::set_marker, Nv::SetMarker) && initialize() == 0;
    if (ok) { // asked once, switched off: a device of another vendor, or an older GPU, is refused here
        Nv::SleepMode info{};
        info.version = Nv::Version<Nv::SleepMode>;
        ok = Nv::set_sleep_mode(d3d_device, &info) == 0;
    }
    std::printf("Low latency: %s\n", ok ? "NVIDIA Reflex (Direct3D 11) available"
                                        : "NVIDIA Reflex is not offered for this GPU (Direct3D 11)");
    if (ok) {
        Nv::d3d_device = d3d_device;
        BbSettings::Get().low_latency_backend = ReflexD3d11;
        backend = ReflexD3d11;
    }
#endif
}

} // namespace BbLatency
