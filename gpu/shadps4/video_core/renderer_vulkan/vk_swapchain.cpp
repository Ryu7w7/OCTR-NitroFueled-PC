// SPDX-FileCopyrightText: Copyright 2024-2026 shadPS4 Emulator Project
// SPDX-License-Identifier: GPL-2.0-or-later

#include <algorithm>
#include <limits>
#include "bbport_low_latency.h"
#include "common/assert.h"
#include "common/logging/log.h"
#include "core/emulator_settings.h"
#include "imgui/renderer/imgui_core.h"
#include "sdl_window.h"
#include "video_core/renderer_vulkan/vk_breadcrumbs.h"
#include "video_core/renderer_vulkan/vk_instance.h"
#include "video_core/renderer_vulkan/vk_swapchain.h"

namespace Vulkan {

static constexpr vk::SurfaceFormatKHR SURFACE_FORMAT_HDR = {
    .format = vk::Format::eA2B10G10R10UnormPack32,
    .colorSpace = vk::ColorSpaceKHR::eHdr10St2084EXT,
};

namespace {
u64 Handle(vk::SwapchainKHR swapchain) {
    return reinterpret_cast<u64>(static_cast<VkSwapchainKHR>(swapchain));
}
} // namespace

Swapchain::Swapchain(const Instance& instance_, const Frontend::WindowSDL& window_)
    : instance{instance_}, window{window_}, surface{CreateSurface(instance.GetInstance(), window)} {
    FindPresentFormat();
    FindPresentMode();

    Create(window.GetWidth(), window.GetHeight());
    ASSERT_MSG(swapchain || zero_extent, "Failed to create the first swapchain");
    ImGui::Core::Initialize(instance, window, image_count, surface_format.format);
}

Swapchain::~Swapchain() {
    Destroy();
    instance.GetInstance().destroySurfaceKHR(surface);
}

void Swapchain::Create(u32 width_, u32 height_) {
    width = width_;
    height = height_;
    needs_recreation = false;

    // bbport: a minimised window has a 0x0 surface (issue #31); no swapchain can have that extent.
    // The old one stays (presents are skipped) until the window is back.
    // SacredFire: a lost surface (a display mode change, the driver restarted, a compositor gone)
    // is made again for the same window. While there is none, or its swapchain cannot be made, the
    // frames are not shown and the next one tries again: the game goes on.
    if (surface_lost) {
        RecreateSurface();
    }
    if (!SetSurfaceProperties()) {
        if (surface_lost) {
            RecreateSurface();
        }
        if (!SetSurfaceProperties()) {
            DropSwapchain();
            return;
        }
    }
    if (extent.width == 0 || extent.height == 0) {
        zero_extent = true;
        needs_recreation = true;
        return;
    }
    zero_extent = false;

    // bbport: the old swapchain is retired through oldSwapchain instead of destroyed first.
    // NVIDIA's Wayland WSI keeps a wp_tearing_control per swapchain; a fresh swapchain on the
    // same surface was rejected ("Surface already has a tearing controller", SurfaceLost).
    const vk::SwapchainKHR old_swapchain = swapchain;
    swapchain = nullptr;
    Destroy();

    const std::array queue_family_indices = {
        instance.GetGraphicsQueueFamilyIndex(),
        instance.GetPresentQueueFamilyIndex(),
    };

    const bool exclusive = queue_family_indices[0] == queue_family_indices[1];
    const u32 queue_family_indices_count = exclusive ? 1u : 2u;
    const vk::SharingMode sharing_mode =
        exclusive ? vk::SharingMode::eExclusive : vk::SharingMode::eConcurrent;
    const auto format = needs_hdr ? SURFACE_FORMAT_HDR : surface_format;
    const vk::SwapchainLatencyCreateInfoNV latency_info{.latencyModeEnable = true};
    const vk::SwapchainCreateInfoKHR swapchain_info = {
        .pNext = instance.HasLowLatency() ? &latency_info : nullptr,
        .surface = surface,
        .minImageCount = image_count,
        .imageFormat = format.format,
        .imageColorSpace = format.colorSpace,
        .imageExtent = extent,
        .imageArrayLayers = 1,
        .imageUsage = vk::ImageUsageFlagBits::eColorAttachment |
                      vk::ImageUsageFlagBits::eTransferSrc | vk::ImageUsageFlagBits::eTransferDst,
        .imageSharingMode = sharing_mode,
        .queueFamilyIndexCount = queue_family_indices_count,
        .pQueueFamilyIndices = queue_family_indices.data(),
        .preTransform = transform,
        .compositeAlpha = composite_alpha,
        .presentMode = present_mode,
        .clipped = true,
        .oldSwapchain = old_swapchain,
    };

    auto [swapchain_result, chain] = instance.GetDevice().createSwapchainKHR(swapchain_info);
    if (old_swapchain) { // retired by the new one, made or not
        BbLatency::SwapchainDestroying(Handle(old_swapchain));
        instance.GetDevice().destroySwapchainKHR(old_swapchain);
    }
    if (swapchain_result != vk::Result::eSuccess) {
        Failed("making the swapchain", swapchain_result);
        return;
    }
    swapchain = chain;
    failures = 0;
    BbLatency::SwapchainCreated(Handle(swapchain));

    SetupImages();
    RefreshSemaphores();
}

void Swapchain::Recreate(u32 width_, u32 height_) {
    LOG_DEBUG(Render_Vulkan, "Recreate the swapchain: width={} height={} HDR={}", width_, height_,
              needs_hdr);
    Create(width_, height_);
}

void Swapchain::SetHDR(bool hdr) {
    if (needs_hdr == hdr) {
        return;
    }

    auto result = instance.GetDevice().waitIdle();
    if (result != vk::Result::eSuccess) {
        LOG_WARNING(ImGui, "Failed to wait for Vulkan device idle on mode change: {}",
                    vk::to_string(result));
    }

    needs_hdr = hdr;
    Recreate(width, height);
    ImGui::Core::OnSurfaceFormatChange(needs_hdr ? SURFACE_FORMAT_HDR.format
                                                 : surface_format.format);
}

void Swapchain::RecreateSurface() {
    DropSwapchain();
    instance.GetInstance().destroySurfaceKHR(surface);
    surface = CreateSurface(instance.GetInstance(), window);
    surface_lost = false;
    LOG_WARNING(Render_Vulkan, "The window's surface was lost: made again");
}

void Swapchain::DropSwapchain() {
    Destroy();
    swapchain = nullptr;
    needs_recreation = true;
}

void Swapchain::Failed(const char* what, vk::Result result) {
    if (result == vk::Result::eErrorDeviceLost) {
        Breadcrumbs::ReportDeviceLost(what);
        ASSERT_MSG(false, "Device lost while {}", what);
    }
    surface_lost |= result == vk::Result::eErrorSurfaceLostKHR;
    needs_recreation = true;
    if (failures++ % 600 == 0) {
        LOG_WARNING(Render_Vulkan, "Swapchain: {} failed: {}; trying again", what,
                    vk::to_string(result));
    }
}

bool Swapchain::AcquireNextImage() {
    // SacredFire: not without end. A compositor that takes no pictures from a hidden window would
    // stop the game here.
    static constexpr u64 AcquireTimeout = 1'000'000'000;
    const vk::Device device = instance.GetDevice();
    const vk::Fence fence = acquire_fences[frame_index];
    if (acquire_pending[frame_index]) {
        vk::Result waited = device.waitForFences(fence, true, AcquireTimeout);
        if (waited == vk::Result::eSuccess) {
            waited = device.resetFences(fence);
        }
        if (waited != vk::Result::eSuccess) {
            Failed("waiting for a picture", waited);
            return false;
        }
        acquire_pending[frame_index] = 0;
    }
    const vk::Result result = device.acquireNextImageKHR(
        swapchain, AcquireTimeout, image_acquired[frame_index], fence, &image_index);
    if (result == vk::Result::eSuccess || result == vk::Result::eSuboptimalKHR) {
        acquire_pending[frame_index] = 1;
    }

    switch (result) {
    case vk::Result::eSuccess:
    case vk::Result::eSuboptimalKHR: // the picture is ours all the same; Present looks at the size
        return true;
    case vk::Result::eErrorOutOfDateKHR:
        needs_recreation = true;
        return false;
    default:
        Failed("taking a picture", result);
        return false;
    }
}

bool Swapchain::Present(u64 present_id) {
    const vk::PresentIdKHR id_info{.swapchainCount = 1, .pPresentIds = &present_id};
    const vk::PresentInfoKHR present_info = {
        .pNext = present_id && instance.HasLowLatency() ? &id_info : nullptr,
        .waitSemaphoreCount = 1,
        .pWaitSemaphores = &present_ready[image_index],
        .swapchainCount = 1,
        .pSwapchains = &swapchain,
        .pImageIndices = &image_index,
    };

    auto result = instance.GetPresentQueue().presentKHR(present_info);
    if (result == vk::Result::eErrorOutOfDateKHR) {
        needs_recreation = true;
    } else if (result == vk::Result::eSuboptimalKHR) {
        // SacredFire: shown, though not the best way. Some windows answer it to every picture: the
        // swapchain is made again for a new size, and otherwise once every few seconds at most.
        const auto [capabilities_result, capabilities] =
            instance.GetPhysicalDevice().getSurfaceCapabilitiesKHR(surface);
        const vk::Extent2D now = capabilities.currentExtent;
        const bool resized = capabilities_result == vk::Result::eSuccess &&
                             now.width != std::numeric_limits<u32>::max() && now != extent;
        const auto time = std::chrono::steady_clock::now();
        if (resized || time >= next_suboptimal) {
            next_suboptimal = time + std::chrono::seconds(5);
            needs_recreation = true;
        }
    } else if (result != vk::Result::eSuccess) {
        Failed("showing a picture", result);
    }

    frame_index = (frame_index + 1) % static_cast<u32>(image_acquired.size());

    return !needs_recreation;
}

void Swapchain::FindPresentFormat() {
    const auto [formats_result, formats] =
        instance.GetPhysicalDevice().getSurfaceFormatsKHR(surface);
    ASSERT_MSG(formats_result == vk::Result::eSuccess, "Failed to query surface formats: {}",
               vk::to_string(formats_result));

    // Check if the device supports HDR formats. Here we care of Rec.2020 PQ only as it is expected
    // game output. Other variants as e.g. linear Rec.2020 will require additional color space
    // rotation
    supports_hdr =
        std::find_if(formats.begin(), formats.end(), [](const vk::SurfaceFormatKHR& format) {
            return format == SURFACE_FORMAT_HDR;
        }) != formats.end();
    // Also make sure that user allowed us to use HDR
    supports_hdr &= EmulatorSettings.IsHdrAllowed();

    // If there is a single undefined surface format, the device doesn't care, so we'll just use
    // RGBA sRGB.
    if (formats[0].format == vk::Format::eUndefined) {
        surface_format.format = vk::Format::eR8G8B8A8Unorm;
        surface_format.colorSpace = vk::ColorSpaceKHR::eSrgbNonlinear;
        return;
    }

    // Try to find a suitable format.
    for (const vk::SurfaceFormatKHR& sformat : formats) {
        vk::Format format = sformat.format;
        if (format != vk::Format::eR8G8B8A8Unorm && format != vk::Format::eB8G8R8A8Unorm) {
            continue;
        }

        surface_format.format = format;
        surface_format.colorSpace = sformat.colorSpace;
        return;
    }

    UNREACHABLE_MSG("Unable to find required swapchain format!");
}

void Swapchain::FindPresentMode() {
    const auto [modes_result, modes] =
        instance.GetPhysicalDevice().getSurfacePresentModesKHR(surface);
    if (modes_result != vk::Result::eSuccess) {
        LOG_ERROR(Render, "Failed to query available present modes, falling back to Fifo as "
                          "guaranteed supported option.");
        present_mode = vk::PresentModeKHR::eFifo;
        return;
    }

    const auto requested_mode = EmulatorSettings.GetPresentMode();
    if (requested_mode == "Mailbox") {
        present_mode = vk::PresentModeKHR::eMailbox;
    } else if (requested_mode == "Fifo") {
        present_mode = vk::PresentModeKHR::eFifo;
    } else if (requested_mode == "Immediate") {
        present_mode = vk::PresentModeKHR::eImmediate;
    } else {
        LOG_ERROR(Render_Vulkan, "Unknown present mode {}, defaulting to Mailbox.",
                  EmulatorSettings.GetPresentMode());
        present_mode = vk::PresentModeKHR::eMailbox;
    }

    if (std::ranges::find(modes, present_mode) == modes.cend()) {
        // FIFO is guaranteed to be supported by the Vulkan spec.
        constexpr auto fallback = vk::PresentModeKHR::eFifo;
        LOG_WARNING(Render, "Requested present mode {} is not supported, falling back to {}.",
                    vk::to_string(present_mode), vk::to_string(fallback));
        present_mode = fallback;
    }
}

bool Swapchain::SetSurfaceProperties() {
    const auto [capabilities_result, capabilities] =
        instance.GetPhysicalDevice().getSurfaceCapabilitiesKHR(surface);
    if (capabilities_result != vk::Result::eSuccess) {
        Failed("asking for the window's surface", capabilities_result);
        return false;
    }

    extent = capabilities.currentExtent;
    if (capabilities.currentExtent.width == std::numeric_limits<u32>::max()) {
        extent.width = std::max(capabilities.minImageExtent.width,
                                std::min(capabilities.maxImageExtent.width, width));
        extent.height = std::max(capabilities.minImageExtent.height,
                                 std::min(capabilities.maxImageExtent.height, height));
    }

    // Select number of images in swap chain, we prefer one buffer in the background to work on
    image_count = capabilities.minImageCount + 1;
    if (capabilities.maxImageCount > 0) {
        image_count = std::min(image_count, capabilities.maxImageCount);
    }

    // Prefer identity transform if possible
    transform = vk::SurfaceTransformFlagBitsKHR::eIdentity;
    if (!(capabilities.supportedTransforms & transform)) {
        transform = capabilities.currentTransform;
    }

    // Opaque is not supported everywhere.
    composite_alpha = vk::CompositeAlphaFlagBitsKHR::eOpaque;
    if (!(capabilities.supportedCompositeAlpha & vk::CompositeAlphaFlagBitsKHR::eOpaque)) {
        composite_alpha = vk::CompositeAlphaFlagBitsKHR::eInherit;
    }
    return true;
}

void Swapchain::Destroy() {
    vk::Device device = instance.GetDevice();
    const auto wait_result = device.waitIdle();
    if (wait_result != vk::Result::eSuccess) {
        LOG_WARNING(Render_Vulkan, "Failed to wait for device to become idle: {}",
                    vk::to_string(wait_result));
    }

    for (auto& image_view : images_view) {
        device.destroyImageView(image_view);
    }
    images_view.clear();

    if (swapchain) {
        BbLatency::SwapchainDestroying(Handle(swapchain));
        device.destroySwapchainKHR(swapchain);
    }

    for (const auto& sem : image_acquired) {
        device.destroySemaphore(sem);
    }
    for (const auto& sem : present_ready) {
        device.destroySemaphore(sem);
    }
    for (const auto& fence : acquire_fences) {
        device.destroyFence(fence);
    }

    image_acquired.clear();
    acquire_fences.clear();
    acquire_pending.clear();
    present_ready.clear();
}

void Swapchain::RefreshSemaphores() {
    const vk::Device device = instance.GetDevice();
    // SacredFire: a semaphore to acquire with is free again once its frame's fence is: never fewer of
    // them than the frames that can be on their way (the first swapchain's images), though a new
    // swapchain may have fewer images. The next one is the first again: the old place may not exist.
    acquire_slots = std::max(acquire_slots, image_count + 1);
    frame_index = 0;
    image_acquired.resize(acquire_slots);
    present_ready.resize(image_count);

    for (vk::Semaphore& semaphore : image_acquired) {
        auto [semaphore_result, sem] = device.createSemaphore({});
        ASSERT_MSG(semaphore_result == vk::Result::eSuccess,
                   "Failed to create image acquired semaphore: {}",
                   vk::to_string(semaphore_result));
        semaphore = sem;
    }
    acquire_fences.resize(acquire_slots);
    acquire_pending.assign(acquire_slots, 0);
    for (vk::Fence& fence : acquire_fences) {
        auto [fence_result, made] = device.createFence({});
        ASSERT_MSG(fence_result == vk::Result::eSuccess, "Failed to create acquire fence: {}",
                   vk::to_string(fence_result));
        fence = made;
    }
    for (vk::Semaphore& semaphore : present_ready) {
        auto [semaphore_result, sem] = device.createSemaphore({});
        ASSERT_MSG(semaphore_result == vk::Result::eSuccess,
                   "Failed to create present ready semaphore: {}", vk::to_string(semaphore_result));
        semaphore = sem;
    }

    for (u32 i = 0; i < acquire_slots; ++i) {
        SetObjectName(device, image_acquired[i], "Swapchain Semaphore: image_acquired {}", i);
    }
    for (u32 i = 0; i < image_count; ++i) {
        SetObjectName(device, present_ready[i], "Swapchain Semaphore: present_ready {}", i);
    }
}

void Swapchain::SetupImages() {
    vk::Device device = instance.GetDevice();
    auto [images_result, imgs] = device.getSwapchainImagesKHR(swapchain);
    ASSERT_MSG(images_result == vk::Result::eSuccess, "Failed to create swapchain images: {}",
               vk::to_string(images_result));
    images = std::move(imgs);
    image_count = static_cast<u32>(images.size());
    images_view.resize(image_count);
    for (u32 i = 0; i < image_count; ++i) {
        if (images_view[i]) {
            device.destroyImageView(images_view[i]);
        }
        auto [im_view_result, im_view] = device.createImageView(vk::ImageViewCreateInfo{
            .image = images[i],
            .viewType = vk::ImageViewType::e2D,
            .format = needs_hdr ? SURFACE_FORMAT_HDR.format : surface_format.format,
            .subresourceRange =
                {
                    .aspectMask = vk::ImageAspectFlagBits::eColor,
                    .levelCount = 1,
                    .layerCount = 1,
                },
        });
        ASSERT_MSG(im_view_result == vk::Result::eSuccess, "Failed to create image view: {}",
                   vk::to_string(im_view_result));
        images_view[i] = im_view;
    }

    for (u32 i = 0; i < image_count; ++i) {
        SetObjectName(device, images[i], "Swapchain Image {}", i);
        SetObjectName(device, images_view[i], "Swapchain ImageView {}", i);
    }
}

} // namespace Vulkan
