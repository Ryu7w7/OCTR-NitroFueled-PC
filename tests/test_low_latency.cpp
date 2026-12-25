// SPDX-License-Identifier: GPL-2.0-or-later
// Low latency (gpu/shim/bbport_low_latency.h) on the engine's own device, presenter and swapchain: a small window, no
// game. ninja low-latency-test; run with a GPU that has NVIDIA Reflex or AMD Anti-Lag 2 ("--require": fails without).
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <mutex>
#include <thread>
#include "bbport_low_latency.h"
#include "bbport_settings.h"
#include "sdl_window.h"
#include "video_core/renderer_vulkan/vk_presenter.h"

int main(int argc, char** argv) {
#ifdef _WIN32
    _putenv_s("BB_VK_NATIVE_ONLY", "1");
#else
    setenv("BB_VK_NATIVE_ONLY", "1", 1);
#endif
    std::setvbuf(stdout, nullptr, _IONBF, 0);
    Frontend::WindowSDL window(640, 360, "low latency test");
    Vulkan::Presenter presenter(window, nullptr);
    auto& s = BbSettings::Get();
    std::printf("backend %d\n", s.low_latency_backend.load());
    if (argc > 1 && !std::strcmp(argv[1], "--require") && !s.low_latency_backend) {
        std::puts("FAIL: no backend");
        std::fflush(stdout);
        std::_Exit(1);
    }
    for (const int mode : {0, 1, 2, 1, 0}) {
        s.low_latency = mode;
        const auto start = std::chrono::steady_clock::now();
        unsigned frames = 0;
        while (std::chrono::steady_clock::now() - start < std::chrono::seconds(11)) {
            window.PollEvents();
            BbLatency::GuestFlip();
            auto* frame = presenter.PrepareBlankFrame(false);
            frame->present_id = BbLatency::FlipPrepared();
            presenter.Present(frame);
            BbLatency::GuestFrameDone();
            ++frames;
        }
        std::printf("mode %d: %u frames, %.1f FPS, measured %.2f ms\n", mode, frames, frames / 11.0,
                    BbLatency::MeasuredMs());
        std::fflush(stdout);
    }
    std::puts("OK");
    std::fflush(stdout);
    std::_Exit(0);
}
