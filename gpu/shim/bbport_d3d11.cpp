// SPDX-License-Identifier: GPL-2.0-or-later
// bbport: see bbport_d3d11.h.
#include "bbport_low_latency.h"
#include "bbport_d3d11.h"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <iterator>

#ifdef _WIN32
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>

#include <d3d11_4.h>
#include <dxgi1_5.h>
#include <mutex>
#include <wrl/client.h>

#include "bbport_hook.h"
#include "bbport_native_memory.h"
#include "bbport_overlay_d3d11.h"
#include "d3d11/gfx.h"
#include "d3d11/glue.h"
#include <string>

namespace BbOverlay {  // bbport_overlay.h (which brings Vulkan in)
void Notify(const std::string& title, const std::string& name, const std::string& detail, int kind, const void* png,
            size_t png_size);
}

using Microsoft::WRL::ComPtr;
#endif

namespace BbD3d11 {

bool On() {
#ifdef _WIN32
    static const bool on = [] {
        const char* env = std::getenv("BB_D3D11");
        return env && env[0] == '1';
    }();
    return on;
#else
    return false;
#endif
}

#ifdef _WIN32
namespace {
constexpr int UnsupportedExitCode = 24; // run.py's UNSUPPORTED_GPU_CODE
constexpr float EmptyPicture[4] = {0.02f, 0.05f, 0.12f, 1.0f};

ComPtr<ID3D11Device> device;
ComPtr<ID3D11DeviceContext> context;
ComPtr<IDXGISwapChain1> swap_chain;
ComPtr<ID3D11RenderTargetView> target;
HWND window_handle = nullptr;
UINT width = 0, height = 0, swap_flags = 0, present_flags = 0;
std::uint64_t presents = 0;
// How pictures reach the screen: 0 tearing allowed and no vblank wait, 1 no tearing and no wait, 2
// vsync. The launcher's presentation (BB_PRESENT_MODE) chooses: the Fifo ones 2, any other 1, Immediate
// too. With tearing the screen flickers black, in the menus, the videos and the races alike, though no
// picture drawn here is dark (issues #247, #251; a GTX 1650 at 120 Hz: gone without tearing on 2026-12-22,
// back with it), and it is not needed for more pictures than the screen shows: QueuePictures.
// BB_D3D11_PRESENT=tearing|flip|vsync goes before it, and Ctrl+F12 switches in play, with a notice.
int present_mode = [] {
    const char* v = std::getenv("BB_D3D11_PRESENT");
    if (v && !std::strcmp(v, "tearing")) return 0;
    if (v && !std::strcmp(v, "flip")) return 1;
    if (v && !std::strcmp(v, "vsync")) return 2;
    const char* chosen = std::getenv("BB_PRESENT_MODE");
    return chosen && !std::strncmp(chosen, "Fifo", 4) ? 2 : 1;
}();
const char* const present_mode_names[3] = {"tearing, no vblank wait", "no tearing, no vblank wait", "vsync"};
std::uint64_t last_address = 0;
std::uint32_t last_snapshot = 0; // GfxSnapshot of last_address's flip, 0 none
const char* const shaders = std::getenv("BB_D3D11_SHADERS"); // Start runs before PatchImage

// Without shaders the work is only left out: the game runs behind an empty picture.
__attribute__((sysv_abi)) bool SkipClear(std::uint64_t, std::uint32_t, const float*, std::uint32_t, float) {
    return true;
}

__attribute__((sysv_abi)) bool SkipCopy(std::uint64_t, const std::uint32_t*, const std::uint32_t*, const std::int32_t*) {
    return true;
}

/// The process ends here, its reason already in the log. Not with exit(): that destroys our own data
/// while the game's threads still use it, and their crash (code 3) was reported instead of the reason.
[[noreturn]] void End(int code) {
    std::fflush(stdout);
    std::fflush(stderr);
    TerminateProcess(GetCurrentProcess(), UINT(code)); // nor the driver's own ending: its GPU may be gone
    std::_Exit(code);
}

[[noreturn]] void Stop(const char* what, HRESULT result) {
    std::fprintf(stderr, "STOP: Direct3D 11: %s failed (0x%08lx)\n", what, (unsigned long)result);
    End(UnsupportedExitCode);
}

/// The game ends as Vulkan's does (code 23) when the GPU is gone, whichever call says it first.
void StopIfLost(HRESULT result) {
    const HRESULT reason = device->GetDeviceRemovedReason();
    if (SUCCEEDED(reason) && result != DXGI_ERROR_DEVICE_REMOVED && result != DXGI_ERROR_DEVICE_RESET &&
        result != DXGI_ERROR_DEVICE_HUNG && result != DXGI_ERROR_DRIVER_INTERNAL_ERROR) {
        return;
    }
    // scripts/perf_report.py reads this line and Stop's
    std::fprintf(stderr, "STOP: Direct3D 11: the GPU was lost (0x%08lx, reason 0x%08lx)\n", (unsigned long)result,
                 (unsigned long)reason);
    End(23);
}

// The GPU counts the flipped pictures it has drawn (PictureMark, WaitPicture), and BbSignals retires the
// game's frames by it. The game then waits for the GPU between two frames, as on the PS4, at most
// frames_ahead of it (BB_D3D11_FRAMES=1..8 for tests). Without this only a full queue held the game, in
// Present and with Direct3D's own lock taken: its next frame could not be drawn meanwhile (3.5 of every
// 7.7 ms on a GTX 1650), and the GPU ran out of work now and then.
ComPtr<ID3D11Fence> picture_fence; // none before Windows 10 1703 or in an old driver: Present waits
ComPtr<ID3D11DeviceContext4> fence_context;
std::atomic<std::uint64_t> picture_mark{0};
int frames_ahead = 1;

void FollowFrames() {
    if (const char* const frames = std::getenv("BB_D3D11_FRAMES")) {
        frames_ahead = std::clamp(std::atoi(frames), 1, 8);
    }
    ComPtr<ID3D11Device5> device5;
    if (FAILED(device.As(&device5)) || FAILED(context.As(&fence_context)) ||
        FAILED(device5->CreateFence(0, D3D11_FENCE_FLAG_NONE, IID_PPV_ARGS(&picture_fence)))) {
        picture_fence.Reset();
        std::printf("D3D11: no fences here: the game waits for the GPU in Present\n");
    }
}

/// How many pictures may wait for the screen before Present does. With vsync each one is shown, and Windows'
/// own 3 only made the controls answer later. Without tearing nor vsync only the newest is, and those before it
/// are free again at the next vblank: at more pictures than the screen shows, with room for few, a frame or two
/// a second waited for a whole one. The game does not run ahead for it (WaitPicture), where there are fences.
void QueuePictures() {
    if (ComPtr<IDXGIDevice1> queue; SUCCEEDED(device.As(&queue))) {
        queue->SetMaximumFrameLatency(present_mode == 1 && picture_fence ? 4 : 2);
    }
}

/// False when the window has no picture to draw on now: that frame is not shown, the next one tries again.
bool MakeTarget() {
    ComPtr<ID3D11Texture2D> back_buffer;
    HRESULT result = swap_chain->GetBuffer(0, IID_PPV_ARGS(&back_buffer));
    if (SUCCEEDED(result)) {
        result = device->CreateRenderTargetView(back_buffer.Get(), nullptr, &target);
    }
    if (SUCCEEDED(result)) {
        return true;
    }
    StopIfLost(result);
    target.Reset();
    static int failures = 0;
    if (failures++ % 600 == 0) {
        std::fprintf(stderr, "D3D11: no picture to draw on (0x%08lx); trying again\n", (unsigned long)result);
        std::fflush(stderr);
    }
    return false;
}

/// The swap chain follows the window, as the Vulkan swapchain does. A minimized window keeps it.
void FollowWindow() {
    RECT client{};
    if (!GetClientRect(window_handle, &client)) {
        return;
    }
    const UINT w = UINT(client.right - client.left), h = UINT(client.bottom - client.top);
    if (!w || !h || (w == width && h == height)) {
        return;
    }
    target.Reset();
    context->OMSetRenderTargets(0, nullptr, nullptr);
    context->Flush();
    const HRESULT result = swap_chain->ResizeBuffers(0, w, h, DXGI_FORMAT_UNKNOWN, swap_flags);
    if (FAILED(result)) { // the old pictures stay, stretched to the window; tried again with the next frame
        StopIfLost(result);
        static int failures = 0;
        if (failures++ % 600 == 0) {
            std::fprintf(stderr, "D3D11: resizing the swap chain to %ux%u failed (0x%08lx); trying again\n", w, h,
                         (unsigned long)result);
            std::fflush(stderr);
        }
    } else {
        width = w;
        height = h;
        static int told = 0;
        if (told++ < 8) {
            std::printf("D3D11: the picture follows the window: %ux%u\n", w, h);
        }
    }
    MakeTarget();
}

/// The adapter's name and memory, in the line run.py and the performance reports read.
void LogAdapter(IDXGIAdapter* adapter, D3D_FEATURE_LEVEL level) {
    DXGI_ADAPTER_DESC description{};
    if (FAILED(adapter->GetDesc(&description))) {
        return;
    }
    char name[256] = "";
    WideCharToMultiByte(CP_UTF8, 0, description.Description, -1, name, sizeof name, nullptr, nullptr);
    // scripts/perf_report.py reads this line: which cards and drivers the engine fails on.
    char driver[40] = "";
    if (LARGE_INTEGER v{}; SUCCEEDED(adapter->CheckInterfaceSupport(__uuidof(IDXGIDevice), &v))) {
        std::snprintf(driver, sizeof driver, "driver %u.%u.%u.%u, ", HIWORD(v.HighPart), LOWORD(v.HighPart),
                      HIWORD(v.LowPart), LOWORD(v.LowPart));
    }
    std::printf("GPU: %s, %llu MiB VRAM; %sDirect3D 11, feature level %x_%x\n", name,
                (unsigned long long)(description.DedicatedVideoMemory >> 20), driver, (unsigned)level >> 12,
                ((unsigned)level >> 8) & 0xf);
}
} // namespace

void PatchImage(unsigned char* image, std::uint64_t size) {
    if (!On()) {
        return;
    }
    const std::uint64_t shift = BbHook::EditionShift(image, size);
    if (shift == BbHook::UnknownEdition) {
        std::fprintf(stderr, "STOP: Direct3D 11: not a USA or EU 1.21 executable\n");
        End(UnsupportedExitCode);
    }
    GlueInstall(image, size);
    BbHook::Replace(image, size, BbHook::ClearFunction - shift, BbHook::ClearPrologue,
                    shaders ? reinterpret_cast<std::uint64_t>(&GfxClearHook) : reinterpret_cast<std::uint64_t>(&SkipClear),
                    "D3D11", "kClearRenderTarget");
    BbHook::Replace(image, size, BbHook::CopyFunction - shift, BbHook::CopyPrologue,
                    shaders ? reinterpret_cast<std::uint64_t>(&GfxCopyHook) : reinterpret_cast<std::uint64_t>(&SkipCopy),
                    "D3D11", "kCopyTexture");
}

void Start(void* window) {
    window_handle = static_cast<HWND>(window);
    // BB_RENDERDOC=<renderdoc.dll> (a lab aid): RenderDoc loaded before the device is made, so it
    // hooks Direct3D 11; F11 then captures one whole frame of the game (renderer.cpp GfxSnapshot)
    if (const wchar_t* rd = _wgetenv(L"BB_RENDERDOC"); rd && *rd && !GetModuleHandleW(L"renderdoc.dll")) {
        const HMODULE m = LoadLibraryW(rd);
        std::printf("D3D11: RenderDoc %s (F11 captures a frame)\n", m ? "loaded" : "not found at BB_RENDERDOC");
    }
    UINT device_flags = D3D11_CREATE_DEVICE_BGRA_SUPPORT;
    if (const char* debug = std::getenv("BB_D3D11_DEBUG"); debug && debug[0] == '1') {
        device_flags |= D3D11_CREATE_DEVICE_DEBUG;
    }
    static const D3D_FEATURE_LEVEL levels[] = {D3D_FEATURE_LEVEL_11_1, D3D_FEATURE_LEVEL_11_0};
    D3D_FEATURE_LEVEL level{};
    HRESULT result = D3D11CreateDevice(nullptr, D3D_DRIVER_TYPE_HARDWARE, nullptr, device_flags, levels,
                                       UINT(std::size(levels)), D3D11_SDK_VERSION, &device, &level, &context);
    if (result == E_INVALIDARG) { // a runtime that does not know 11_1
        result = D3D11CreateDevice(nullptr, D3D_DRIVER_TYPE_HARDWARE, nullptr, device_flags, levels + 1, 1,
                                   D3D11_SDK_VERSION, &device, &level, &context);
    }
    if (FAILED(result)) {
        Stop("creating the device (feature level 11_0 is needed)", result);
    }

    ComPtr<IDXGIDevice> dxgi_device;
    ComPtr<IDXGIAdapter> adapter;
    ComPtr<IDXGIFactory2> factory;
    result = device.As(&dxgi_device);
    if (SUCCEEDED(result)) {
        result = dxgi_device->GetAdapter(&adapter);
    }
    if (SUCCEEDED(result)) {
        result = adapter->GetParent(IID_PPV_ARGS(&factory));
    }
    if (FAILED(result)) {
        Stop("reaching the adapter", result);
    }
    LogAdapter(adapter.Get(), level);
    FollowFrames();
    QueuePictures();
    // Present runs outside GfxMutex, so that the game's draws never wait for the screen.
    ComPtr<ID3D11Multithread> protection;
    if (SUCCEEDED(context.As(&protection))) {
        protection->SetMultithreadProtected(TRUE);
    }

    // The game's own limiter paces the frames, so the swap chain must not wait for vblanks.
    ComPtr<IDXGIFactory5> factory5;
    BOOL tearing = FALSE;
    if (SUCCEEDED(factory.As(&factory5))) {
        factory5->CheckFeatureSupport(DXGI_FEATURE_PRESENT_ALLOW_TEARING, &tearing, sizeof tearing);
    }
    if (tearing) {
        swap_flags = DXGI_SWAP_CHAIN_FLAG_ALLOW_TEARING;
        present_flags = DXGI_PRESENT_ALLOW_TEARING;
    }
    DXGI_SWAP_CHAIN_DESC1 description{};
    description.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
    description.SampleDesc.Count = 1;
    description.BufferUsage = DXGI_USAGE_RENDER_TARGET_OUTPUT;
    // One on the screen, those that wait for it (QueuePictures) and one to draw to. With two in all, Present
    // waited for the next vblank whenever the window's pictures went to the screen directly: the game ran at
    // the monitor's rate at most, and a slow frame cost a whole vblank more.
    description.BufferCount = 6;
    description.Scaling = DXGI_SCALING_STRETCH;
    description.SwapEffect = DXGI_SWAP_EFFECT_FLIP_DISCARD;
    description.Flags = swap_flags;
    result = factory->CreateSwapChainForHwnd(device.Get(), window_handle, &description, nullptr, nullptr, &swap_chain);
    if (FAILED(result)) {
        Stop("creating the swap chain", result);
    }
    factory->MakeWindowAssociation(window_handle, DXGI_MWA_NO_ALT_ENTER); // SDL handles fullscreen
    swap_chain->GetDesc1(&description);
    width = description.Width;
    height = description.Height;
    if (!MakeTarget()) {
        Stop("the swap chain's picture", E_FAIL);
    }

    BbOverlay::InitD3d11(device.Get(), context.Get());
    BbLatency::InitD3d11(device.Get());
    BbMem::Install(); // no Rasterizer: as the native Vulkan renderer alone
    GfxStart(device.Get(), context.Get(), swap_chain.Get(), shaders);
    std::printf("D3D11: %s\n", shaders ? "renderer on" : "no shaders (BB_D3D11_SHADERS): the game runs behind an empty picture");
    std::fflush(stdout);
}

void NoteCrash() {
    if (On() && shaders) {
        GfxNoteCrash();
    }
}

void SetGamma(float gamma) {
    GfxSetGamma(gamma);
}

void OnDraw(bool indexed, std::uint32_t count, std::uint64_t index_addr) {
    if (shaders) {
        BbLatency::RenderStart(BbLatency::GuestFrame());
        GfxDraw(count, index_addr, indexed);
    }
}

void OnDrawOffset(std::uint32_t count, std::uint32_t index_offset) {
    if (shaders) {
        GfxDrawOffset(count, index_offset);
    }
}

void OnDrawUnsupported(const char* kind) {
    if (shaders) {
        GfxDrawUnsupported(kind);
    }
}

std::uint32_t Snapshot(std::uint64_t address) {
    if (!swap_chain || !shaders) {
        return 0;
    }
    const std::uint32_t snapshot = GfxSnapshot(address);
    if (picture_fence) {
        std::scoped_lock lock{GfxMutex()};
        const std::uint64_t mark = picture_mark.load(std::memory_order_relaxed) + 1;
        fence_context->Signal(picture_fence.Get(), mark);
        context->Flush(); // the GPU starts on it now, whenever its turn on the screen comes
        picture_mark.store(mark, std::memory_order_release);
    }
    return snapshot;
}

std::uint64_t PictureMark() {
    return picture_mark.load(std::memory_order_acquire);
}

void WaitPicture(std::uint64_t mark) {
    static const HANDLE done = CreateEventW(nullptr, FALSE, FALSE, nullptr); // one thread waits (BbSignals)
    const std::uint64_t before = std::uint64_t(frames_ahead) - 1;
    if (!picture_fence || !done || mark <= before) {
        return;
    }
    // A lost GPU counts as done (the value is then the largest there is), and no wait lasts for ever.
    for (int tries = 0; picture_fence->GetCompletedValue() < mark - before && tries < 5; ++tries) {
        if (FAILED(picture_fence->SetEventOnCompletion(mark - before, done))) {
            return;
        }
        WaitForSingleObject(done, 1000);
    }
}

void Present(std::uint64_t address, std::uint32_t snapshot, std::uint64_t present_id) {
    if (!swap_chain) {
        return;
    }
    if (address) {
        last_address = address;
        last_snapshot = snapshot;
    }
    std::unique_lock lock{GfxMutex()};
    FollowWindow();
    if (!target && !MakeTarget()) {
        return;
    }
    ID3D11RenderTargetView* const view = target.Get();
    if (shaders) {
        GfxPresent(last_address, view, last_snapshot);
    } else {
        context->ClearRenderTargetView(view, EmptyPicture);
    }
    context->OMSetRenderTargets(1, &view, nullptr);
    const D3D11_VIEWPORT viewport{0.0f, 0.0f, float(width), float(height), 0.0f, 1.0f};
    context->RSSetViewports(1, &viewport);
    BbOverlay::RenderD3d11(width, height);
    if (shaders) {  // Shift+F12's glitch trap: the picture as it is presented, overlay included
        Microsoft::WRL::ComPtr<ID3D11Resource> resource;
        view->GetResource(&resource);
        Microsoft::WRL::ComPtr<ID3D11Texture2D> back;
        if (resource && SUCCEEDED(resource.As(&back))) GfxTrapFinal(back.Get());
    }
    GfxForgetState();
    lock.unlock();
    {
        static bool held = false;
        DWORD pid = 0;
        GetWindowThreadProcessId(GetForegroundWindow(), &pid);
        const bool down = pid == GetCurrentProcessId() && (GetAsyncKeyState(VK_F12) & 0x8000) &&
                          (GetAsyncKeyState(VK_CONTROL) & 0x8000);
        if (down && !held) {
            present_mode = (present_mode + 1) % 3;
            QueuePictures();
            std::printf("D3D11: presenting with %s (Ctrl+F12)\n", present_mode_names[present_mode]);
            std::fflush(stdout);
            BbOverlay::Notify("Direct3D 11", present_mode_names[present_mode], "Ctrl+F12", 7, nullptr, 0);
        }
        held = down;
        static bool told = false;
        if (!told) {
            told = true;
            std::printf("D3D11: presenting with %s (Ctrl+F12 switches)\n", present_mode_names[present_mode]);
        }
    }
    BbLatency::PresentStart(present_id);
    const auto present_start = std::chrono::steady_clock::now();
    const HRESULT result = swap_chain->Present(present_mode == 2 ? 1 : 0, present_mode == 0 ? present_flags : 0);
    BbLatency::PresentEnd(present_id);
    GfxNotePresent(std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - present_start).count());
    if (FAILED(result)) {
        StopIfLost(result); // anything else: that picture was not shown
    }
    if (++presents % 600 == 0) {
        std::printf("D3D11: %llu pictures presented\n", (unsigned long long)presents);
        std::fflush(stdout);
    }
}
#else
void PatchImage(unsigned char*, std::uint64_t) {}
void Start(void*) {}
void NoteCrash() {}
void SetGamma(float) {}
void OnDraw(bool, std::uint32_t, std::uint64_t) {}
void OnDrawOffset(std::uint32_t, std::uint32_t) {}
void OnDrawUnsupported(const char*) {}
std::uint32_t Snapshot(std::uint64_t) {
    return 0;
}
std::uint64_t PictureMark() {
    return 0;
}
void WaitPicture(std::uint64_t) {}
void Present(std::uint64_t, std::uint32_t, std::uint64_t) {}
#endif

} // namespace BbD3d11
