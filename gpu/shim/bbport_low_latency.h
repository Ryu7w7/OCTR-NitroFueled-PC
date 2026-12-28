// SPDX-License-Identifier: GPL-2.0-or-later
// Low latency for the three engines: NVIDIA Reflex (VK_NV_low_latency2 with Vulkan, NVAPI with
// Direct3D 11) and AMD Anti-Lag 2 (VK_AMD_anti_lag). The driver holds the game's thread at the start of
// a frame until it wants the frame begun, so that finished frames do not wait behind a busy GPU.
// Based on bbport's render/vk_low_latency by deadinside28 (GPL-2.0-or-later, used with their
// permission); the frame numbering, the Direct3D 11 side and the measurements are this port's.
//
// A frame's ID is the number of its flip, counted twice: as the game's thread hands the flip over, and
// as the flip's picture is prepared, whichever engine does it.
#pragma once

#include <cstdint>

namespace Vulkan {
class Instance;
}

namespace BbLatency {

enum Backend : int { None = 0, Reflex = 1, AntiLag = 2, ReflexD3d11 = 3 };

// The game's threads.
void GuestFlip();        ///< a flip was handed over: the next commands belong to the next frame
void GuestFlipRefused(); ///< the flip GuestFlip counted never reached the queue
void GuestFrameDone();   ///< sceGnmSubmitDone: the driver's sleep, once a frame
std::uint64_t GuestFrame(); ///< the frame the game is submitting
bool Active();              ///< the mode is on and this GPU's driver offers it

// The renderers.
std::uint64_t PreparingFrame(); ///< the frame whose flip is prepared next
std::uint64_t FlipPrepared();   ///< that frame's last submission is out; its ID
void RenderStart(std::uint64_t id); ///< a submission of that frame (the first one is marked)
void PresentStart(std::uint64_t id);
void PresentEnd(std::uint64_t id);

// The backends.
void InitVulkan(const Vulkan::Instance& instance);
void SwapchainCreated(std::uint64_t swapchain);    // VkSwapchainKHR
void SwapchainDestroying(std::uint64_t swapchain); // VkSwapchainKHR
void InitD3d11(void* device); // ID3D11Device*, NVIDIA's adapter only

/// The measured time from a frame's start on the game's thread to the GPU's last work on it, over the
/// last seconds (ms); 0 while there is none.
float MeasuredMs();

} // namespace BbLatency
