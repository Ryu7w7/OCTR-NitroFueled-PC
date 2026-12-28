// SPDX-License-Identifier: GPL-2.0-or-later
#include "bbport_native_vk_texture.h"
#include "bbport_thread_cpu.h"

#include <algorithm>
#include <atomic>
#include <bit>
#include <chrono>
#include <condition_variable>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <map>
#include <memory>
#include <mutex>
#include <thread>
#include <unordered_map>
#include <unordered_set>
#include <vector>

#include "video_core/renderer_vulkan/vk_instance.h" // first: sets up the Vulkan headers
#include "video_core/renderer_vulkan/vk_scheduler.h"

#include <vk_mem_alloc.h>

#include "core/memory.h"
#include "video_core/amdgpu/tiling.h"
#include "video_core/renderer_vulkan/vk_rasterizer.h"
#include "bbport_native_memory.h"
#include "video_core/texture_cache/tile.h"

#ifdef _WIN32
#include <windows.h>
#else
#include <sys/uio.h>
#include <unistd.h>
#endif

extern "C" int runtime_memory_is_mapped(uintptr_t address, uint64_t size);

namespace BbNativeVk::Tex {
namespace {
using u8 = std::uint8_t;
using u32 = std::uint32_t;
using u64 = std::uint64_t;

/// Past this much texture memory (BB_VK_TEXTURE_MB; by itself 1024, or two fifths of what a graphics
/// card of its own has free, 3072 at most) the textures unused longest are evicted before one is made;
/// with none old enough it is made anyway. A race over several tracks (runtime_crossworld.c) filled the
/// 1024 with the first one, and each track after it came in as textures went and came back.
u64 budget = 1024ull << 20;
void SetBudget(const Vulkan::Instance& vulkan) {
    const char* env = std::getenv("BB_VK_TEXTURE_MB");
    const long mb = env ? std::strtol(env, nullptr, 10) : 0;
    if (mb > 0) {
        budget = u64(mb) << 20;
    } else if (!vulkan.IsIntegrated()) {
        budget = std::clamp<u64>(vulkan.GetTotalMemoryBudget() / 5 * 2, 1024ull << 20, 3072ull << 20);
    }
    std::printf("Native Vulkan: up to %llu MiB of textures\n", (unsigned long long)(budget >> 20));
}
constexpr u64 MaxTextureBytes = 256ull << 20; // a single guest image larger than this is skipped
constexpr u64 EvictAfter = 300;                // submissions unused before a texture may go
constexpr u64 EvictRoom = 8ull << 20;          // room made at once for the textures that come after
constexpr u64 AheadAfter = 1500;               // submissions unused before one goes ahead of need...
constexpr u64 AheadEvery = 64;                 // ...looked for this often (submissions)
constexpr u64 PageBits = 12;                   // the page manager's pages

const Vulkan::Instance* instance = nullptr;
bool anisotropy = false, mirror_clamp = false;

std::unordered_map<u64, std::unique_ptr<Texture>> textures; // FNV-1a of the T#'s first 6 dwords
std::unordered_map<u64, std::unique_ptr<Texture>> replacements;
Host host{}; // none: textures are kept as first made

// Watched textures by guest base, and the page manager's watch on each of their pages (one for
// all the textures on a page). The write hook comes from any thread.
struct PageWatch {
    u32 textures = 0;    // watched textures and targets on the page
    bool watched = false; // our watch is on (a write takes it off; the textures there go stale)
};
std::mutex watch_mutex;
std::multimap<u64, Texture*> by_base;
std::unordered_map<u64, PageWatch> page_watches;
u64 largest = 0; // the largest watched texture (how far below a write to look)
// watched render targets: base and size by flag, and the flags by base
struct TargetWatch {
    u64 base, size;
};
std::unordered_map<std::atomic<bool>*, TargetWatch> target_watches;
std::multimap<u64, std::atomic<bool>*> targets_by_base;
u64 largest_target = 0;
std::atomic<bool> any_watched{false};
Vulkan::Rasterizer* rasterizer = nullptr;
std::unordered_map<u64, VkSampler> samplers;
std::unordered_set<u64> warned;             // T# keys logged as not converted

std::atomic<u64> total_bytes{0}, uploads_done{0}, uploads_pending{0}, upload_batches{0};
std::atomic<u64> made{0}, made_bytes{0}; // since the start
std::atomic<u64> unsupported{0}, unreadable{0}, over_budget{0}, failed{0}, evicted{0}, remade{0};

bool Read(u64 address, void* out, std::size_t size) {
    if (address < 0x10000) {
        return false;
    }
    // mapped guest memory is read directly (a system call per texture made, every frame of a
    // video, otherwise)
    if (runtime_memory_is_mapped(uintptr_t(address), size)) {
        std::memcpy(out, reinterpret_cast<const void*>(address), size);
        return true;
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

u64 Fnv(const u8* p, std::size_t n) {
    u64 h = 0xcbf29ce484222325ull;
    for (std::size_t i = 0; i < n; ++i) {
        h = (h ^ p[i]) * 0x100000001b3ull;
    }
    return h;
}

u32 Align(u32 v, u32 a) {
    return (v + a - 1) / a * a;
}

/// Decoded T# (8 dwords), as the D3D11 port's DecodeTSharp (port/src/gfx/formats.cpp).
struct TSharp {
    u64 base;
    u32 dfmt, nfmt, width, height, pitch, dst_sel, base_level, last_level, tiling, type;
    u32 base_array, last_array;
    bool pow2pad;
};

TSharp Decode(const u32* t) {
    TSharp s{};
    s.base = (u64(t[0]) << 8) | (u64(t[1] & 0xff) << 40);
    s.dfmt = (t[1] >> 20) & 0x3f;
    s.nfmt = (t[1] >> 26) & 0xf;
    s.width = (t[2] & 0x3fff) + 1;
    s.height = ((t[2] >> 14) & 0x3fff) + 1;
    s.dst_sel = t[3] & 0xfff;
    s.base_level = (t[3] >> 12) & 0xf;
    s.last_level = (t[3] >> 16) & 0xf;
    s.tiling = (t[3] >> 20) & 0x1f;
    s.pow2pad = (t[3] >> 25) & 1;
    s.type = (t[3] >> 28) & 0xf;
    s.pitch = ((t[4] >> 13) & 0x3fff) + 1;
    s.base_array = t[5] & 0x1fff;
    s.last_array = (t[5] >> 13) & 0x1fff;
    return s;
}

/// T# DATA_FORMAT / NUM_FORMAT (0 unorm, 1 snorm, 4 uint, 5 sint, 7 float, 9 srgb) -> Vulkan.
/// The channel order (dst_sel) is applied in the translated shaders, as in the D3D11 port.
vk::Format TextureFormat(u32 dfmt, u32 nfmt) {
    using F = vk::Format;
    const bool sn = nfmt == 1, ui = nfmt == 4, fl = nfmt == 7, srgb = nfmt == 9;
    switch (dfmt) {
    case 1: // 8
        return sn ? F::eR8Snorm : ui ? F::eR8Uint : F::eR8Unorm;
    case 2: // 16
        return fl ? F::eR16Sfloat : ui ? F::eR16Uint : sn ? F::eR16Snorm : F::eR16Unorm;
    case 3: // 8_8
        return sn ? F::eR8G8Snorm : F::eR8G8Unorm;
    case 4: // 32
        return fl ? F::eR32Sfloat : F::eR32Uint;
    case 5: // 16_16
        return fl ? F::eR16G16Sfloat : sn ? F::eR16G16Snorm : F::eR16G16Unorm;
    case 6: // 10_11_11
    case 7: // 11_11_10
        return F::eB10G11R11UfloatPack32;
    case 8: // 10_10_10_2
    case 9: // 2_10_10_10
        return F::eA2B10G10R10UnormPack32;
    case 10: // 8_8_8_8
        return sn ? F::eR8G8B8A8Snorm : ui ? F::eR8G8B8A8Uint : srgb ? F::eR8G8B8A8Srgb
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
    case 17: // 1_5_5_5
    case 18: // 5_5_5_1
        return F::eA1R5G5B5UnormPack16;
    case 19: // 4_4_4_4
        return F::eA4R4G4B4UnormPack16;
    case 35:
        return srgb ? F::eBc1RgbaSrgbBlock : F::eBc1RgbaUnormBlock;
    case 36:
        return srgb ? F::eBc2SrgbBlock : F::eBc2UnormBlock;
    case 37:
        return srgb ? F::eBc3SrgbBlock : F::eBc3UnormBlock;
    case 38:
        return sn ? F::eBc4SnormBlock : F::eBc4UnormBlock;
    case 39:
        return sn ? F::eBc5SnormBlock : F::eBc5UnormBlock;
    case 40:
        return sn ? F::eBc6HSfloatBlock : F::eBc6HUfloatBlock;
    case 41:
        return srgb ? F::eBc7SrgbBlock : F::eBc7UnormBlock;
    default:
        return F::eUndefined; // includes 32_32_32: rarely sampleable in Vulkan
    }
}

/// Bytes per element (a texel, or a 4x4 block for BC formats).
u32 ElementBytes(u32 dfmt, bool* block) {
    *block = dfmt >= 35 && dfmt <= 41;
    switch (dfmt) {
    case 1:
        return 1;
    case 2:
    case 3:
    case 16:
    case 17:
    case 18:
    case 19:
        return 2;
    case 11:
    case 12:
    case 35:
    case 38:
        return 8;
    case 14:
    case 36:
    case 37:
    case 39:
    case 40:
    case 41:
        return 16;
    default:
        return 4;
    }
}

struct Mip {
    u32 ew, eh;       // elements to copy (texels or 4x4 blocks)
    u32 row_e;        // tiled pitch in elements
    u64 offset;       // byte offset of the level (all slices)
    u64 slice_bytes;  // bytes per slice of this level
};

/// Guest memory layout of a T#'s image (GCN addrlib rules; the D3D11 port's GetLayout).
struct Layout {
    vk::Format format;
    u32 eb, bw; // element bytes, block width (1 or 4)
    u32 slices, levels;
    bool cube;
    bool macro; // 2D thin macro tiling (one level, one slice: MacroAddress)
    u32 width0, height0;
    u32 macro_height; // the macro-tile-aligned height of level 0
    Mip mips[16];
    u64 total;
};

bool TilingSupported(u32 tiling) {
    // 8: linear aligned; 5, 9, 13: 1D thin micro tiling
    return tiling == 8 || tiling == 5 || tiling == 9 || tiling == 13;
}

/// 2D thin macro tiling (the GPU's render target tiling: tiling 14 and the other 2D thin modes),
/// read here for one-level, one-slice textures written outside our renderer (video frames).
bool MacroTilingSupported(u32 tiling) {
    if (tiling > 26) {
        return false;
    }
    return AmdGpu::GetArrayMode(AmdGpu::TileMode(tiling)) == AmdGpu::ArrayMode::Array2DTiledThin1;
}

/// The byte offset of element (x, y) of a 2D thin macro tiled surface: GCN addrlib's
/// ComputeSurfaceAddrFromCoordMacroTiled, as shadPS4's tiling.comp does it on the GPU (one
/// sample, thickness 1, slice 0, bank swizzle 0 as shadPS4 uses outside PS4 Pro mode).
struct MacroTiling {
    u32 bpp, micro_mode, pipe_config, num_pipes, pipe_bits, bank_w, bank_h, banks, bank_bits,
        tile_split, aspect;

    MacroTiling(u32 tiling, u32 element_bytes) {
        const auto tile_mode = AmdGpu::TileMode(tiling);
        const auto array_mode = AmdGpu::GetArrayMode(tile_mode);
        const auto micro = AmdGpu::GetMicroTileMode(tile_mode);
        bpp = element_bytes * 8;
        micro_mode = u32(micro);
        pipe_config = u32(AmdGpu::GetPipeConfig(tile_mode));
        num_pipes = pipe_config == 0 ? 2 : 8;
        pipe_bits = pipe_config == 0 ? 1 : 3;
        const auto macro_mode = AmdGpu::CalculateMacrotileMode(tile_mode, bpp, 1);
        bank_w = AmdGpu::GetBankWidth(macro_mode);
        bank_h = AmdGpu::GetBankHeight(macro_mode);
        banks = AmdGpu::GetNumBanks(macro_mode);
        bank_bits = std::bit_width(banks) - 1;
        tile_split = AmdGpu::CalculateTileSplit(tile_mode, array_mode, micro, bpp);
        aspect = AmdGpu::GetMacrotileAspect(macro_mode);
    }

    static u32 Bit(u32 v, u32 b) {
        return (v >> b) & 1;
    }

    u32 PixelIndex(u32 x, u32 y) const {
        u32 p[6];
        const u32 x0 = Bit(x, 0), x1 = Bit(x, 1), x2 = Bit(x, 2);
        const u32 y0 = Bit(y, 0), y1 = Bit(y, 1), y2 = Bit(y, 2);
        if (micro_mode == 0) { // display micro tiling: by element size
            switch (bpp) {
            case 8: p[0] = x0; p[1] = x1; p[2] = x2; p[3] = y1; p[4] = y0; p[5] = y2; break;
            case 16: p[0] = x0; p[1] = x1; p[2] = x2; p[3] = y0; p[4] = y1; p[5] = y2; break;
            case 32: p[0] = x0; p[1] = x1; p[2] = y0; p[3] = x2; p[4] = y1; p[5] = y2; break;
            case 64: p[0] = x0; p[1] = y0; p[2] = x1; p[3] = x2; p[4] = y1; p[5] = y2; break;
            default: p[0] = x0; p[1] = y0; p[2] = x1; p[3] = y1; p[4] = x2; p[5] = y2; break;
            }
        } else { // thin and depth micro tiling (rotated is not used by these textures)
            p[0] = x0; p[1] = y0; p[2] = x1; p[3] = y1; p[4] = x2; p[5] = y2;
        }
        return p[0] | (p[1] << 1) | (p[2] << 2) | (p[3] << 3) | (p[4] << 4) | (p[5] << 5);
    }

    u32 Pipe(u32 x, u32 y) const {
        const u32 tx = x / 8, ty = y / 8;
        const u32 x3 = Bit(tx, 0), x4 = Bit(tx, 1), x5 = Bit(tx, 2);
        const u32 y3 = Bit(ty, 0), y4 = Bit(ty, 1), y5 = Bit(ty, 2);
        u32 p0 = 0, p1 = 0, p2 = 0;
        if (pipe_config == 0) { // P2
            p0 = x3 ^ y3;
        } else if (pipe_config == 10) { // P8_32x32_8x16
            p0 = x4 ^ y3 ^ x5;
            p1 = x3 ^ y4;
            p2 = x5 ^ y5;
        } else if (pipe_config == 12) { // P8_32x32_16x16
            p0 = x3 ^ y3 ^ x4;
            p1 = x4 ^ y4;
            p2 = x5 ^ y5;
        }
        return (p0 | (p1 << 1) | (p2 << 2)) & (num_pipes - 1);
    }

    u32 Bank(u32 x, u32 y, u32 tile_split_slice) const {
        const u32 tx = x / 8 / (bank_w * num_pipes), ty = y / 8 / bank_h;
        const u32 x3 = Bit(tx, 0), x4 = Bit(tx, 1), x5 = Bit(tx, 2), x6 = Bit(tx, 3);
        const u32 y3 = Bit(ty, 0), y4 = Bit(ty, 1), y5 = Bit(ty, 2), y6 = Bit(ty, 3);
        u32 b0 = 0, b1 = 0, b2 = 0, b3 = 0;
        if (banks == 16) {
            b0 = x3 ^ y6;
            b1 = x4 ^ y5 ^ y6;
            b2 = x5 ^ y4;
            b3 = x6 ^ y3;
        } else if (banks == 8) {
            b0 = x3 ^ y5;
            b1 = x4 ^ y4 ^ y5;
            b2 = x5 ^ y3;
        } else if (banks == 4) {
            b0 = x3 ^ y4;
            b1 = x4 ^ y3;
        } else if (banks == 2) {
            b0 = x3 ^ y3;
        }
        u32 bank = b0 | (b1 << 1) | (b2 << 2) | (b3 << 3);
        bank ^= ((banks / 2) + 1) * tile_split_slice; // 2D thin: tile split rotation
        return bank & (banks - 1);
    }

    u64 Address(u32 x, u32 y, u32 pitch, u32 height) const {
        u32 element_offset = PixelIndex(x, y) * bpp / 8;
        const u32 micro_tile_bytes_full = 64 * bpp / 8;
        u32 micro_tile_bytes = micro_tile_bytes_full;
        u32 slices_per_tile = 1, tile_split_slice = 0;
        if (micro_tile_bytes_full > tile_split) {
            slices_per_tile = micro_tile_bytes_full / tile_split;
            tile_split_slice = element_offset / tile_split;
            element_offset %= tile_split;
            micro_tile_bytes = tile_split;
        }
        const u32 macro_pitch = 8 * bank_w * num_pipes * aspect;
        const u32 macro_height = 8 * bank_h * banks / aspect;
        const u64 macro_bytes =
            u64(micro_tile_bytes) * (macro_pitch / 8) * (macro_height / 8) / (num_pipes * banks);
        const u32 macro_per_row = pitch / macro_pitch;
        const u64 macro_offset = (u64(y / macro_height) * macro_per_row + x / macro_pitch) * macro_bytes;
        const u64 macro_per_slice = u64(macro_per_row) * (height / macro_height);
        const u64 slice_offset = macro_per_slice * macro_bytes * tile_split_slice;
        const u32 tile_row = (y / 8) % bank_h;
        const u32 tile_column = ((x / 8) / num_pipes) % bank_w;
        const u64 tile_offset = u64(tile_row * bank_w + tile_column) * micro_tile_bytes;
        const u64 total = slice_offset + macro_offset + element_offset + tile_offset;
        (void)slices_per_tile;
        const u64 interleave = total & 0xff; // 256-byte pipe interleave
        const u64 rest = total >> 8;
        return interleave | (u64(Pipe(x, y)) << 8) | (u64(Bank(x, y, tile_split_slice)) << (8 + pipe_bits)) |
               (rest << (8 + pipe_bits + bank_bits));
    }
};

bool GetLayout(const TSharp& t, Layout* l) {
    l->format = TextureFormat(t.dfmt, t.nfmt);
    l->macro = !TilingSupported(t.tiling) && MacroTilingSupported(t.tiling);
    if (l->format == vk::Format::eUndefined || !(TilingSupported(t.tiling) || l->macro)) {
        return false;
    }
    if (l->macro) {
        // one level of one 2D slice (video frames, menu layers): mips and slices of macro tiled
        // images have their own rules, not done here yet
        const bool flat = (t.type == 9 || t.type == 8) && t.last_level == 0 && t.base_level == 0;
        if (!flat) {
            return false;
        }
    }
    bool bc = false;
    l->eb = ElementBytes(t.dfmt, &bc);
    l->bw = bc ? 4 : 1;
    l->cube = t.type == 11;
    const bool array = t.type == 12 || t.type == 13 || l->cube;
    l->slices = l->cube ? 6 : array ? (t.last_array - t.base_array + 1) : 1;
    if (t.type == 10) {
        l->slices = 1; // 3D textures: only the first slice for now
    }
    l->levels = std::min<u32>(t.last_level + 1, 16);
    // lab: BB_VK_TEX_MIP0=1 makes only the first level (to tell a wrong mip layout from the rest)
    static const bool mip0_only = [] {
        const char* v = std::getenv("BB_VK_TEX_MIP0");
        return v && v[0] == '1';
    }();
    if (mip0_only) {
        l->levels = 1;
    }
    l->width0 = bc ? Align(t.width, 4) : t.width;
    l->height0 = bc ? Align(t.height, 4) : t.height;
    // each level holds all slices; with pow2pad the slice count in memory is a power of two too
    // (a cube map with mips has 8 slices per level, as shadPS4's NumLayers)
    const u32 stored_slices = t.pow2pad ? std::bit_ceil(l->slices) : l->slices;
    u64 offset = 0;
    for (u32 m = 0; m < l->levels; ++m) {
        Mip& mp = l->mips[m];
        const u32 w = std::max(1u, l->width0 >> m), h = std::max(1u, l->height0 >> m);
        mp.ew = (w + l->bw - 1) / l->bw;
        mp.eh = (h + l->bw - 1) / l->bw;
        u32 pw = std::max(1u, t.pitch >> m), ph = std::max(1u, t.height >> m);
        pw = (pw + l->bw - 1) / l->bw;
        ph = (ph + l->bw - 1) / l->bw;
        if (t.pow2pad) {
            pw = std::bit_ceil(pw);
            ph = std::bit_ceil(ph);
        }
        if (l->macro) {
            // pitch and height aligned to whole macro tiles (shadPS4's ImageSizeMacroTiled)
            const auto [pa, ha, bytes] = VideoCore::ImageSizeMacroTiled(
                pw, ph, l->eb * 8, 1, AmdGpu::TileMode(t.tiling), false);
            mp.row_e = pa;
            l->macro_height = ha;
            mp.slice_bytes = bytes;
        } else if (t.tiling == 8) {
            const u32 pitch_align = std::max(8u, 64u / l->eb);
            u32 row = Align(pw, pitch_align);
            const u32 slice_align = std::max(64u, 256u / l->eb);
            while ((u64(row) * ph) % slice_align) {
                row += pitch_align;
            }
            mp.row_e = row;
            mp.slice_bytes = u64(row) * ph * l->eb;
        } else {
            u32 row = Align(pw, 8);
            const u32 rows = Align(ph, 8);
            while ((u64(row) * rows * l->eb) % 256) {
                row += 8;
            }
            mp.row_e = row;
            mp.slice_bytes = u64(row) * rows * l->eb;
        }
        mp.ew = std::min(mp.ew, mp.row_e);
        mp.offset = offset;
        offset += mp.slice_bytes * stored_slices;
    }
    l->total = offset;
    return true;
}

u32 MortonInTile(u32 x, u32 y) {
    return (x & 1) | ((y & 1) << 1) | ((x & 2) << 1) | ((y & 2) << 2) | ((x & 4) << 2) |
           ((y & 4) << 3);
}

/// The 64 elements of one 8x8 micro tile (contiguous at `tile`, element i of the tile at
/// index[y * 8 + x]) into rows of `dst` (row_bytes apart), clipped to w x h.
template <u32 EB>
void CopyMicroTile(const u8* tile, const u8* index, u8* dst, std::size_t row_bytes, u32 w, u32 h) {
    for (u32 y = 0; y < h; ++y) {
        u8* d = dst + y * row_bytes;
        const u8* ix = index + y * 8;
        for (u32 x = 0; x < w; ++x) {
            std::memcpy(d + x * EB, tile + u32(ix[x]) * EB, EB);
        }
    }
}

void CopyMicroTileAny(u32 eb, const u8* tile, const u8* index, u8* dst, std::size_t row_bytes, u32 w,
                      u32 h) {
    switch (eb) {
    case 1: return CopyMicroTile<1>(tile, index, dst, row_bytes, w, h);
    case 2: return CopyMicroTile<2>(tile, index, dst, row_bytes, w, h);
    case 4: return CopyMicroTile<4>(tile, index, dst, row_bytes, w, h);
    case 8: return CopyMicroTile<8>(tile, index, dst, row_bytes, w, h);
    case 16: return CopyMicroTile<16>(tile, index, dst, row_bytes, w, h);
    default:
        for (u32 y = 0; y < h; ++y) {
            for (u32 x = 0; x < w; ++x) {
                std::memcpy(dst + y * row_bytes + x * eb, tile + u32(index[y * 8 + x]) * eb, eb);
            }
        }
    }
}

/// One level of one slice into tightly packed rows (8x8-element micro tiles stored row-major,
/// elements in Morton order inside a tile).
void DetileLevel(const TSharp& t, const Layout& l, const u8* guest, u32 m, u32 s, u8* dst) {
    const Mip& mp = l.mips[m];
    const u8* sb = guest + mp.offset + s * mp.slice_bytes;
    const std::size_t row_bytes = std::size_t(mp.ew) * l.eb;
    if (l.macro) {
        const MacroTiling mt(t.tiling, l.eb);
        // A micro tile of at most 256 bytes and no tile split lies whole inside one 256-byte
        // pipe interleave: its address is the tile's first element's plus the element's index,
        // so it is worked out once per tile instead of per element (a video frame's planes,
        // 6 MB, held every frame of the track select's preview videos back)
        const u32 micro_bytes = 64 * l.eb;
        if (micro_bytes <= 256 && micro_bytes <= mt.tile_split) {
            u8 index[64];
            for (u32 y = 0; y < 8; ++y) {
                for (u32 x = 0; x < 8; ++x) {
                    index[y * 8 + x] = u8(mt.PixelIndex(x, y));
                }
            }
            for (u32 ty = 0; ty * 8 < mp.eh; ++ty) {
                for (u32 tx = 0; tx * 8 < mp.ew; ++tx) {
                    const u64 base = mt.Address(tx * 8, ty * 8, mp.row_e, l.macro_height);
                    if (base + micro_bytes > mp.slice_bytes) {
                        continue;
                    }
                    CopyMicroTileAny(l.eb, sb + base, index,
                                     dst + std::size_t(ty) * 8 * row_bytes + std::size_t(tx) * 8 * l.eb,
                                     row_bytes, std::min(8u, mp.ew - tx * 8), std::min(8u, mp.eh - ty * 8));
                }
            }
            // lab BB_VK_DETILE_CHECK=1: the first textures compared with the per-element path
            static const bool check = [] {
                const char* v = std::getenv("BB_VK_DETILE_CHECK");
                return v && v[0] == '1';
            }();
            static std::atomic<int> checked{0};
            if (check && checked.fetch_add(1) < 40) {
                std::size_t wrong = 0;
                for (u32 y = 0; y < mp.eh; ++y) {
                    for (u32 x = 0; x < mp.ew; ++x) {
                        const u64 off = mt.Address(x, y, mp.row_e, l.macro_height);
                        if (off + l.eb <= mp.slice_bytes &&
                            std::memcmp(dst + y * row_bytes + std::size_t(x) * l.eb, sb + off, l.eb) != 0) {
                            ++wrong;
                        }
                    }
                }
                std::printf("Native Vulkan: detile check %llx %ux%u eb %u tiling %u: %zu elements differ\n",
                            (unsigned long long)t.base, mp.ew, mp.eh, l.eb, t.tiling, wrong);
            }
            return;
        }
        for (u32 y = 0; y < mp.eh; ++y) {
            u8* drow = dst + y * row_bytes;
            for (u32 x = 0; x < mp.ew; ++x) {
                const u64 off = mt.Address(x, y, mp.row_e, l.macro_height);
                if (off + l.eb <= mp.slice_bytes) {
                    std::memcpy(drow + std::size_t(x) * l.eb, sb + off, l.eb);
                }
            }
        }
        return;
    }
    if (t.tiling == 8) {
        for (u32 y = 0; y < mp.eh; ++y) {
            std::memcpy(dst + y * row_bytes, sb + u64(y) * mp.row_e * l.eb, row_bytes);
        }
        return;
    }
    // 1D thin: whole 8x8 micro tiles one after another, elements in Morton order inside
    static const std::array<u8, 64> morton = [] {
        std::array<u8, 64> m{};
        for (u32 y = 0; y < 8; ++y) {
            for (u32 x = 0; x < 8; ++x) {
                m[y * 8 + x] = u8(MortonInTile(x, y));
            }
        }
        return m;
    }();
    for (u32 ty = 0; ty * 8 < mp.eh; ++ty) {
        const u64 tile_row = u64(ty) * (mp.row_e >> 3);
        for (u32 tx = 0; tx * 8 < mp.ew; ++tx) {
            CopyMicroTileAny(l.eb, sb + (tile_row + tx) * 64 * l.eb, morton.data(),
                             dst + std::size_t(ty) * 8 * row_bytes + std::size_t(tx) * 8 * l.eb, row_bytes,
                             std::min(8u, mp.ew - tx * 8), std::min(8u, mp.eh - ty * 8));
        }
    }
}

// ------------------------------------------------------------------ uploads
/// Bytes without the zero fill of std::vector (a video frame's planes, ~6 MB every frame).
struct Bytes {
    std::unique_ptr<u8[]> p;
    std::size_t n = 0, cap = 0;
    u8* data() {
        return p.get();
    }
    const u8* data() const {
        return p.get();
    }
    std::size_t size() const {
        return n;
    }
    bool empty() const {
        return n == 0;
    }
};

// guest snapshots, recycled once detiled (they used to be allocated and zeroed on the capture
// thread, which the game waits for at each submission, for every remade texture)
std::mutex bytes_mutex;
std::vector<Bytes> free_bytes;
u64 free_bytes_total = 0;
constexpr u64 FreeBytesBudget = 64ull << 20;

Bytes TakeBytes(std::size_t n) {
    {
        std::lock_guard lk(bytes_mutex);
        // the smallest one that fits
        std::size_t best = free_bytes.size();
        for (std::size_t i = 0; i < free_bytes.size(); ++i) {
            if (free_bytes[i].cap >= n && (best == free_bytes.size() || free_bytes[i].cap < free_bytes[best].cap)) {
                best = i;
            }
        }
        if (best != free_bytes.size()) {
            Bytes b = std::move(free_bytes[best]);
            free_bytes.erase(free_bytes.begin() + best);
            free_bytes_total -= b.cap;
            b.n = n;
            return b;
        }
    }
    Bytes b;
    b.p.reset(new u8[std::max<std::size_t>(n, 1)]);
    b.n = n;
    b.cap = std::max<std::size_t>(n, 1);
    return b;
}

void GiveBytes(Bytes&& b) {
    if (!b.p) {
        return;
    }
    std::lock_guard lk(bytes_mutex);
    if (free_bytes_total + b.cap > FreeBytesBudget || b.cap > FreeBytesBudget / 4) {
        return; // freed
    }
    free_bytes_total += b.cap;
    b.n = 0;
    free_bytes.push_back(std::move(b));
}

struct Job {
    Texture* tex; // its `ready` is set once the batch is submitted (`broken` too if it failed)
    VkImage image;
    u32 levels, slices;
    u64 out_bytes = 0;                        // untiled levels, each region 16-byte aligned
    std::vector<vk::BufferImageCopy> regions; // offsets from the job's start in the staging buffer
    // lab: the guest copy, detiled on the upload thread straight into the staging buffer (the
    // capture thread, which the game waits for at each submit, only copies the memory)
    TSharp t{};
    Layout l{};
    Bytes guest;
    u64 key = 0;         // the texture's key (warnings)
    bool failed = false; // not read or not made: settled as broken
};

/// Bytes a job uploads (before it is planned: its guest copy, about the same).
u64 JobBytes(const Job& j) {
    return j.out_bytes ? j.out_bytes : j.l.total;
}

/// The job's regions (every slice and level, slice-major) and their size once untiled.
void Plan(Job& job) {
    if (job.guest.empty()) {
        return;
    }
    const Layout& l = job.l;
    u64 at = 0;
    for (u32 s = 0; s < l.slices; ++s) {
        for (u32 m = 0; m < l.levels; ++m) {
            at = (at + 15) & ~u64(15);
            const Mip& mp = l.mips[m];
            job.regions.push_back(vk::BufferImageCopy{
                .bufferOffset = at,
                .bufferRowLength = mp.ew * l.bw,
                .bufferImageHeight = mp.eh * l.bw,
                .imageSubresource = {.aspectMask = vk::ImageAspectFlagBits::eColor,
                                     .mipLevel = m,
                                     .baseArrayLayer = s,
                                     .layerCount = 1},
                .imageOffset = {0, 0, 0},
                .imageExtent = {std::max(1u, l.width0 >> m), std::max(1u, l.height0 >> m), 1},
            });
            at += u64(mp.ew) * mp.eh * l.eb;
        }
    }
    job.out_bytes = at;
}

/// Untiles the job's guest copy into `out` (its regions' layout), then recycles the copy.
void DetileInto(Job& job, u8* out) {
    if (!job.guest.empty()) {
        const Layout& l = job.l;
        std::size_t r = 0;
        for (u32 s = 0; s < l.slices; ++s) {
            for (u32 m = 0; m < l.levels; ++m, ++r) {
                DetileLevel(job.t, l, job.guest.data(), m, s, out + job.regions[r].bufferOffset);
            }
        }
    }
    GiveBytes(std::move(job.guest));
}

std::mutex upload_mutex;
std::condition_variable upload_cv;
std::vector<Job> upload_queue;

/// Publish early textures before detiling a whole streaming burst on a slow CPU.
std::vector<Job> TakeUploadBatch() {
    constexpr u64 MaxBatchBytes = 4ull << 20;
    std::unique_lock lk(upload_mutex);
    upload_cv.wait(lk, [] { return !upload_queue.empty(); });
    u64 size = 0;
    std::size_t n = 0;
    while (n < upload_queue.size() && (n == 0 || size + JobBytes(upload_queue[n]) <= MaxBatchBytes)) {
        size += JobBytes(upload_queue[n]);
        ++n;
    }
    std::vector<Job> jobs(std::make_move_iterator(upload_queue.begin()),
                          std::make_move_iterator(upload_queue.begin() + n));
    upload_queue.erase(upload_queue.begin(), upload_queue.begin() + n);
    return jobs;
}

/// Ends the jobs' waits: their textures are uploaded (submitted), or `broken`.
void Realize(Job& job);

void Settle(std::vector<Job>& jobs, bool ok) {
    for (const Job& j : jobs) {
        if (!ok || j.failed) {
            j.tex->broken.store(true, std::memory_order_relaxed);
        }
        j.tex->ready.store(true, std::memory_order_release);
        j.tex->ready.notify_all();
    }
}

/// One upload batch in flight: its fence, command buffer and staging buffer (kept and reused;
/// a batch used to wait for the GPU before the next one could go, so a video's next frame waited
/// behind a whole GPU frame and the track select's preview videos ran at ~40 FPS).
struct UploadSlot {
    vk::Fence fence;
    vk::CommandBuffer cmd;
    VkBuffer staging = VK_NULL_HANDLE;
    VmaAllocation allocation = nullptr;
    void* mapped = nullptr;
    u64 capacity = 0;
    std::size_t jobs = 0;
    bool in_flight = false;
};

/// Waits for the slot's last batch (counted done then).
void Reclaim(UploadSlot& slot) {
    if (!slot.in_flight) {
        return;
    }
    const vk::Device dev = instance->GetDevice();
    (void)dev.waitForFences(slot.fence, VK_TRUE, ~0ull);
    (void)dev.resetFences(slot.fence);
    uploads_done.fetch_add(slot.jobs, std::memory_order_relaxed);
    upload_batches.fetch_add(1, std::memory_order_relaxed);
    slot.in_flight = false;
}

void SubmitBatch(vk::CommandPool pool, UploadSlot& slot, std::vector<Job>& jobs) {
    const vk::Device dev = instance->GetDevice();
    Reclaim(slot);
    u64 size = 0;
    for (const Job& j : jobs) {
        size += (j.out_bytes + 15) & ~u64(15);
    }
    if (slot.staging && slot.capacity < size) {
        vmaDestroyBuffer(instance->GetAllocator(), slot.staging, slot.allocation);
        slot.staging = VK_NULL_HANDLE;
        slot.allocation = nullptr;
    }
    const u64 want = std::max<u64>(size, 4ull << 20); // room for a video frame's planes
    const VkBufferCreateInfo bci{.sType = VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO,
                                 .size = want,
                                 .usage = VK_BUFFER_USAGE_TRANSFER_SRC_BIT,
                                 .sharingMode = VK_SHARING_MODE_EXCLUSIVE};
    VmaAllocationCreateInfo aci{};
    aci.usage = VMA_MEMORY_USAGE_AUTO;
    // cached host memory: uploads are detiled straight into it, in a scattered order that
    // write-combined memory would make slow
    aci.flags = VMA_ALLOCATION_CREATE_HOST_ACCESS_RANDOM_BIT | VMA_ALLOCATION_CREATE_MAPPED_BIT;
    VmaAllocationInfo info{};
    if (!slot.staging &&
        vmaCreateBuffer(instance->GetAllocator(), &bci, &aci, &slot.staging, &slot.allocation, &info) ==
            VK_SUCCESS) {
        slot.mapped = info.pMappedData;
        slot.capacity = want;
    }
    const VkBuffer staging = slot.staging;
    if (!staging) {
        failed.fetch_add(jobs.size(), std::memory_order_relaxed);
        std::printf("Native Vulkan: no staging buffer for %zu texture uploads (%llu bytes)\n",
                    jobs.size(), (unsigned long long)size);
        Settle(jobs, false);
        return;
    }
    if (!slot.cmd) {
        auto [ar, cmds] = dev.allocateCommandBuffers(
            {.commandPool = pool, .level = vk::CommandBufferLevel::ePrimary, .commandBufferCount = 1});
        if (ar != vk::Result::eSuccess) {
            failed.fetch_add(jobs.size(), std::memory_order_relaxed);
            Settle(jobs, false);
            return;
        }
        slot.cmd = cmds[0];
    }
    const vk::CommandBuffer cmd = slot.cmd;
    (void)cmd.reset();
    (void)cmd.begin({.flags = vk::CommandBufferUsageFlagBits::eOneTimeSubmit});
    // one barrier into transfer layout for every image, the copies, one barrier to shader reads
    std::vector<vk::ImageMemoryBarrier2> to_dst, to_read;
    to_dst.reserve(jobs.size());
    to_read.reserve(jobs.size());
    for (const Job& j : jobs) {
        if (j.failed) {
            continue;
        }
        const vk::ImageSubresourceRange all{.aspectMask = vk::ImageAspectFlagBits::eColor,
                                            .baseMipLevel = 0,
                                            .levelCount = j.levels,
                                            .baseArrayLayer = 0,
                                            .layerCount = j.slices};
        to_dst.push_back({.srcStageMask = vk::PipelineStageFlagBits2::eNone,
                          .srcAccessMask = {},
                          .dstStageMask = vk::PipelineStageFlagBits2::eCopy,
                          .dstAccessMask = vk::AccessFlagBits2::eTransferWrite,
                          .oldLayout = vk::ImageLayout::eUndefined,
                          .newLayout = vk::ImageLayout::eTransferDstOptimal,
                          .srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,
                          .dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,
                          .image = j.image,
                          .subresourceRange = all});
        to_read.push_back({.srcStageMask = vk::PipelineStageFlagBits2::eCopy,
                           .srcAccessMask = vk::AccessFlagBits2::eTransferWrite,
                           .dstStageMask = vk::PipelineStageFlagBits2::eVertexShader |
                                           vk::PipelineStageFlagBits2::eFragmentShader,
                           .dstAccessMask = vk::AccessFlagBits2::eShaderSampledRead,
                           .oldLayout = vk::ImageLayout::eTransferDstOptimal,
                           .newLayout = vk::ImageLayout::eShaderReadOnlyOptimal,
                           .srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,
                           .dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,
                           .image = j.image,
                           .subresourceRange = all});
    }
    if (!to_dst.empty()) {
        cmd.pipelineBarrier2({.imageMemoryBarrierCount = u32(to_dst.size()),
                              .pImageMemoryBarriers = to_dst.data()});
    }
    u64 at = 0;
    for (Job& j : jobs) {
        if (j.failed) {
            continue;
        }
        DetileInto(j, static_cast<u8*>(slot.mapped) + at);
        for (vk::BufferImageCopy& r : j.regions) {
            r.bufferOffset += at;
        }
        cmd.copyBufferToImage(staging, j.image, vk::ImageLayout::eTransferDstOptimal, j.regions);
        at += (j.out_bytes + 15) & ~u64(15);
    }
    if (!to_read.empty()) {
        cmd.pipelineBarrier2({.imageMemoryBarrierCount = u32(to_read.size()),
                              .pImageMemoryBarriers = to_read.data()});
    }
    (void)cmd.end();
    const vk::SubmitInfo submit{.commandBufferCount = 1, .pCommandBuffers = &cmd};
    vk::Result sr;
    {
        // every graphics-queue submit and present in shadPS4 holds this lock
        std::scoped_lock lk{Vulkan::Scheduler::submit_mutex};
        sr = instance->GetGraphicsQueue().submit(submit, slot.fence);
    }
    Settle(jobs, sr == vk::Result::eSuccess);
    if (sr == vk::Result::eSuccess) {
        // not waited for here: the slot is reclaimed when it comes round again
        slot.in_flight = true;
        slot.jobs = jobs.size();
    } else {
        failed.fetch_add(jobs.size(), std::memory_order_relaxed);
        std::printf("Native Vulkan: texture upload submit failed (%s)\n", vk::to_string(sr).c_str());
    }
}

/// Uploads small FIFO batches; a single larger texture is never split or skipped.
void UploadThread() {
    BbCpu::Register("bb:NativeTexUpload");
    const vk::Device dev = instance->GetDevice();
    auto [pr, pool] = dev.createCommandPool(
        {.flags = vk::CommandPoolCreateFlagBits::eTransient |
                  vk::CommandPoolCreateFlagBits::eResetCommandBuffer,
         .queueFamilyIndex = instance->GetGraphicsQueueFamilyIndex()});
    std::array<UploadSlot, 4> slots{};
    bool fences_ok = true;
    for (UploadSlot& slot : slots) {
        auto [fr, fence] = dev.createFence({});
        fences_ok = fences_ok && fr == vk::Result::eSuccess;
        slot.fence = fence;
    }
    std::size_t next_slot = 0;
    if (pr != vk::Result::eSuccess || !fences_ok) {
        std::printf("Native Vulkan: no command pool or fence for texture uploads\n");
        return;
    }
    for (;;) {
        std::vector<Job> jobs = TakeUploadBatch();
        for (Job& job : jobs) {
            Realize(job);
            Plan(job);
        }
        SubmitBatch(pool, slots[next_slot], jobs);
        next_slot = (next_slot + 1) % slots.size();
        uploads_pending.fetch_sub(jobs.size(), std::memory_order_relaxed);
    }
}

/// Logs a T# that was not converted (each texture once, at most 200).
void Warn(u64 key, const TSharp& t, const char* why) {
    if (warned.size() >= 200 || !warned.insert(key).second) {
        return;
    }
    std::printf("Native Vulkan: texture %llx not converted (%s): tiling %u type %u dfmt %u nfmt %u "
                "%ux%u pitch %u levels %u\n",
                (unsigned long long)t.base, why, t.tiling, t.type, t.dfmt, t.nfmt, t.width, t.height,
                t.pitch, t.last_level + 1);
}

vk::SamplerAddressMode AddressMode(u32 c) {
    switch (c & 7) {
    case 0:
        return vk::SamplerAddressMode::eRepeat;
    case 1:
        return vk::SamplerAddressMode::eMirroredRepeat;
    case 2:
        return vk::SamplerAddressMode::eClampToEdge;
    case 4:
    case 6:
        return vk::SamplerAddressMode::eClampToBorder;
    default: // 3, 5, 7: mirror once
        return mirror_clamp ? vk::SamplerAddressMode::eMirrorClampToEdge
                            : vk::SamplerAddressMode::eClampToEdge;
    }
}

/// Counts one more watched thing on the pages of [base, base + size) (under watch_mutex), turning
/// the page manager's watch on where it is off.
void WatchPages(u64 base, u64 size) {
    const u64 first = base >> PageBits, last = (base + size - 1) >> PageBits;
    u64 run = 0, run_start = 0;
    auto flush = [&] {
        if (run) {
            BbMem::Watch(run_start << PageBits, run << PageBits, true);
            run = 0;
        }
    };
    for (u64 p = first; p <= last; ++p) {
        PageWatch& w = page_watches[p];
        ++w.textures;
        if (w.watched) {
            flush();
            continue;
        }
        w.watched = true;
        if (!run) {
            run_start = p;
        }
        ++run;
    }
    flush();
}

/// One fewer watched thing on those pages; pages with none lose our watch, a run of them at a time
/// (page by page, a texture of 1 MB was 256 protection calls).
void UnwatchPages(u64 base, u64 size) {
    const u64 first = base >> PageBits, last = (base + size - 1) >> PageBits;
    u64 run = 0, run_start = 0;
    auto flush = [&] {
        if (run) {
            BbMem::Watch(run_start << PageBits, run << PageBits, false);
            run = 0;
        }
    };
    for (u64 p = first; p <= last; ++p) {
        const auto it = page_watches.find(p);
        if (it == page_watches.end() || --it->second.textures) {
            flush();
            continue;
        }
        const bool ours = it->second.watched;
        page_watches.erase(it);
        if (!ours) {
            flush();
            continue;
        }
        if (!run) {
            run_start = p;
        }
        ++run;
    }
    flush();
}

void AnyWatched() {
    any_watched.store(!by_base.empty() || !target_watches.empty(), std::memory_order_release);
}

/// Watches `t`'s pages (under watch_mutex): a write from now on makes it stale.
void Watch(Texture* t) {
    WatchPages(t->base, t->size);
    by_base.emplace(t->base, t);
    largest = std::max(largest, t->size);
    t->watched = true;
    any_watched.store(true, std::memory_order_release);
}

/// Stops watching `t`'s pages (under watch_mutex); pages no texture is on any more lose our watch.
void Unwatch(Texture* t) {
    if (!t->watched) {
        return;
    }
    t->watched = false;
    for (auto [it, end] = by_base.equal_range(t->base); it != end; ++it) {
        if (it->second == t) {
            by_base.erase(it);
            break;
        }
    }
    UnwatchPages(t->base, t->size);
    AnyWatched();
}

/// Stops watching a target (under watch_mutex).
void UnwatchTargetLocked(std::atomic<bool>* written) {
    const auto it = target_watches.find(written);
    if (it == target_watches.end()) {
        return;
    }
    for (auto [b, end] = targets_by_base.equal_range(it->second.base); b != end; ++b) {
        if (b->second == written) {
            targets_by_base.erase(b);
            break;
        }
    }
    UnwatchPages(it->second.base, it->second.size);
    target_watches.erase(it);
    AnyWatched();
}

/// Retires a texture after the draws captured before it (and then the GPU) are done.
void Retire(std::unique_ptr<Texture> texture) {
    Texture* t = texture.release();
    {
        std::lock_guard lk(watch_mutex);
        Unwatch(t);
    }
    if (!t->image) {
        total_bytes.fetch_sub(t->bytes, std::memory_order_relaxed);
        delete t;
        return;
    }
    total_bytes.fetch_sub(t->bytes, std::memory_order_relaxed);
    host.retire(t);
}

/// Whether a texture may go: uploaded, and unused for `after` submissions.
bool Idle(u64 key, const Texture& t, u64 after, u64 now) {
    if (!t.ready.load(std::memory_order_acquire) || !t.image || t.last_used + after >= now) {
        return false;
    }
    const auto next = replacements.find(key);
    return next == replacements.end() || next->second->ready.load(std::memory_order_acquire);
}

/// The textures that may go, the one unused longest first: last use, key.
std::vector<std::pair<u64, u64>> IdleTextures(u64 after, u64 now) {
    std::vector<std::pair<u64, u64>> old;
    for (const auto& [key, t] : textures) {
        if (Idle(key, *t, after, now)) {
            old.emplace_back(t->last_used, key);
        }
    }
    std::sort(old.begin(), old.end());
    return old;
}

void EvictOne(u64 key) {
    if (const auto next = replacements.find(key); next != replacements.end()) {
        Retire(std::move(next->second));
        replacements.erase(next);
    }
    Retire(std::move(textures.at(key)));
    textures.erase(key);
    evicted.fetch_add(1, std::memory_order_relaxed);
}

/// Evicts the textures unused longest until `need` more bytes fit the budget (those unused for
/// EvictAfter submissions and uploaded only). Finding them looks at every texture: where a track
/// comes in with hundreds of new ones, once for a few of them, and not again in a submission
/// where none was left.
void Evict(u64 need, u64 now) {
    static u64 none_left = ~u64(0);
    if (none_left == now) {
        return;
    }
    const u64 room = need + EvictRoom;
    for (const auto& [used, key] : IdleTextures(EvictAfter, now)) {
        if (total_bytes.load() + room <= budget) {
            return;
        }
        EvictOne(key);
    }
    if (total_bytes.load() + need > budget) {
        none_left = now;
    }
}
} // namespace

void SetHost(const Host& h) {
    if (BbMem::Ready()) {
        host = h;
    }
}

void Written(std::uint64_t addr, std::uint64_t size) {
    if (!size || !any_watched.load(std::memory_order_acquire)) {
        return;
    }
    std::lock_guard lk(watch_mutex);
    // A write to a watched texture takes the watch off the whole texture at once (it is stale
    // now; remade, it is watched again): page by page, a game copying a video frame's planes
    // (6 MB) into watched textures took ~1500 faults and protection calls a frame (~14% of its
    // render thread). Textures overlapping the widened range go stale with it (conservative:
    // remade from memory rather than missing a write on a shared page).
    u64 lo_addr = addr, hi_addr = addr + size;
    static const bool whole = [] {
        const char* env = std::getenv("BB_VK_WHOLE_TEXTURE_UNWATCH");
        return !(env && env[0] == '0');
    }();
    if (whole) {
        for (auto it = by_base.lower_bound(addr > largest ? addr - largest : 0);
             it != by_base.end() && it->first < addr + size; ++it) {
            const Texture* t = it->second;
            if (t->base + t->size > addr) {
                lo_addr = std::min(lo_addr, t->base);
                hi_addr = std::max(hi_addr, t->base + t->size);
            }
        }
    }
    const u64 first = lo_addr >> PageBits, last = (hi_addr - 1) >> PageBits;
    // our watch comes off the written pages (the write goes ahead), in runs
    bool hit = false;
    u64 run = 0, run_start = 0;
    auto flush = [&] {
        if (run) {
            BbMem::Watch(run_start << PageBits, run << PageBits, false);
            run = 0;
        }
    };
    auto take = [&](u64 p, PageWatch& w) {
        if (!w.watched) {
            flush();
            return;
        }
        w.watched = false;
        hit = true;
        if (run && run_start + run != p) {
            flush();
        }
        if (!run) {
            run_start = p;
        }
        ++run;
    };
    if (last - first + 1 > page_watches.size()) { // a large range (an unmap): fewer pages here
        std::vector<u64> found;
        for (const auto& [p, w] : page_watches) {
            if (p >= first && p <= last && w.watched) {
                found.push_back(p);
            }
        }
        std::sort(found.begin(), found.end());
        for (const u64 p : found) {
            take(p, page_watches[p]);
        }
    } else {
        for (u64 p = first; p <= last; ++p) {
            if (const auto it = page_watches.find(p); it != page_watches.end()) {
                take(p, it->second);
            } else {
                flush();
            }
        }
    }
    flush();
    if (!hit) {
        return;
    }
    // every texture on a written page is stale, every target there written over
    const u64 lo = first << PageBits, hi = (last + 1) << PageBits;
    for (auto it = targets_by_base.lower_bound(lo > largest_target ? lo - largest_target : 0);
         it != targets_by_base.end() && it->first < hi; ++it) {
        if (it->first + target_watches[it->second].size > lo) {
            it->second->store(true, std::memory_order_release);
        }
    }
    for (auto it = by_base.lower_bound(lo > largest ? lo - largest : 0); it != by_base.end() && it->first < hi;
         ++it) {
        Texture* t = it->second;
        if (t->base + t->size > lo) {
            t->stale.store(true, std::memory_order_release);
        }
    }
}

void WatchTarget(std::uint64_t base, std::uint64_t size, std::atomic<bool>* written) {
    if (!BbMem::Ready() || !host.retire || !size || !BbMem::IsMapped(base, size)) {
        return;
    }
    std::lock_guard lk(watch_mutex);
    UnwatchTargetLocked(written);
    WatchPages(base, size);
    target_watches[written] = TargetWatch{base, size};
    targets_by_base.emplace(base, written);
    largest_target = std::max(largest_target, u64(size));
    any_watched.store(true, std::memory_order_release);
}

void UnwatchTarget(std::atomic<bool>* written) {
    if (!BbMem::Ready()) {
        return;
    }
    std::lock_guard lk(watch_mutex);
    UnwatchTargetLocked(written);
}

// Images (with their views) of retired textures, kept for the next texture of the same shape: a
// video rewrites its planes every frame, and each new frame used to create an image and views on
// the capture thread and, retiring the old ones, drop every cached descriptor set (the intro
// videos ran at 30-50 FPS against shadPS4's 200).
struct PoolKey {
    vk::Format format;
    u32 width, height, levels, slices, first;
    bool cube;
    bool operator==(const PoolKey&) const = default;
};
struct Pooled {
    PoolKey key;
    VkImage image;
    VmaAllocation allocation;
    VkImageView view, view_array;
    u64 bytes;
};
constexpr u64 PoolBudget = 192ull << 20;
std::mutex pool_mutex;
std::vector<Pooled> pool; // oldest first
u64 pool_bytes = 0;
std::atomic<u64> pool_reused{0}, pool_kept{0};

bool PoolOn() {
    static const bool on = [] {
        const char* env = std::getenv("BB_VK_TEXTURE_POOL");
        return !(env && env[0] == '0');
    }();
    return on;
}

bool TakePooled(const PoolKey& key, Pooled* out) {
    std::lock_guard lk(pool_mutex);
    for (auto it = pool.rbegin(); it != pool.rend(); ++it) {
        if (it->key == key) {
            *out = *it;
            pool_bytes -= it->bytes;
            pool.erase(std::next(it).base());
            pool_reused.fetch_add(1, std::memory_order_relaxed);
            return true;
        }
    }
    return false;
}

void Destroy(Texture* t, std::vector<VkImageView>& destroyed) {
    const vk::Device dev = instance->GetDevice();
    if (PoolOn() && t->image && t->view && t->view_array && !t->broken.load() &&
        t->bytes <= PoolBudget / 4) {
        std::lock_guard lk(pool_mutex);
        // the oldest entries go first to make room (their views destroyed)
        while (!pool.empty() && pool_bytes + t->bytes > PoolBudget) {
            const Pooled old = pool.front();
            pool.erase(pool.begin());
            pool_bytes -= old.bytes;
            if (old.view && old.view != old.view_array) {
                dev.destroyImageView(old.view);
                destroyed.push_back(old.view);
            }
            dev.destroyImageView(old.view_array);
            destroyed.push_back(old.view_array);
            vmaDestroyImage(instance->GetAllocator(), old.image, old.allocation);
        }
        pool.push_back(Pooled{{t->format, t->width, t->height, t->levels, t->slices,
                               t->first_level, t->cube},
                              t->image, t->allocation, t->view, t->view_array, t->bytes});
        pool_bytes += t->bytes;
        pool_kept.fetch_add(1, std::memory_order_relaxed);
        delete t;
        return;
    }
    if (t->view && t->view != t->view_array) {
        dev.destroyImageView(t->view);
        destroyed.push_back(t->view);
    }
    if (t->view_array) {
        dev.destroyImageView(t->view_array);
        destroyed.push_back(t->view_array);
    }
    if (t->image) {
        vmaDestroyImage(instance->GetAllocator(), t->image, t->allocation);
    }
    delete t;
}

namespace {
/// The upload thread: the job's guest copy, and its image and views (a pooled one when a
/// retired texture of the same shape left it). `failed` when either is not possible.
void Realize(Job& job) {
    Texture& tex = *job.tex;
    const TSharp& t = job.t;
    const Layout& l = job.l;
    job.guest = TakeBytes(l.total);
    // the game runs on meanwhile and may unmap the memory: a read that fails safely
    if (!Read(t.base, job.guest.data(), job.guest.size())) {
        GiveBytes(std::move(job.guest));
        unreadable.fetch_add(1, std::memory_order_relaxed);
        Warn(job.key, t, "memory not readable");
        job.failed = true;
        return;
    }
    const u32 first = tex.first_level;
    Pooled reused{};
    const bool from_pool =
        PoolOn() && TakePooled(PoolKey{l.format, l.width0, l.height0, l.levels, l.slices, first, l.cube},
                               &reused);
    VkImage image = VK_NULL_HANDLE;
    VmaAllocation allocation = nullptr;
    if (from_pool) {
        image = reused.image;
        allocation = reused.allocation;
    } else {
        const vk::ImageCreateInfo ici{
            .flags = l.cube ? vk::ImageCreateFlags{vk::ImageCreateFlagBits::eCubeCompatible}
                            : vk::ImageCreateFlags{},
            .imageType = vk::ImageType::e2D,
            .format = l.format,
            .extent = {l.width0, l.height0, 1},
            .mipLevels = l.levels,
            .arrayLayers = l.slices,
            .samples = vk::SampleCountFlagBits::e1,
            .tiling = vk::ImageTiling::eOptimal,
            .usage = vk::ImageUsageFlagBits::eSampled | vk::ImageUsageFlagBits::eTransferDst,
            .sharingMode = vk::SharingMode::eExclusive,
            .initialLayout = vk::ImageLayout::eUndefined,
        };
        VmaAllocationCreateInfo aci{};
        aci.usage = VMA_MEMORY_USAGE_AUTO_PREFER_DEVICE;
        const VkImageCreateInfo& raw = ici;
        const VkResult r =
            vmaCreateImage(instance->GetAllocator(), &raw, &aci, &image, &allocation, nullptr);
        if (r != VK_SUCCESS) {
            failed.fetch_add(1, std::memory_order_relaxed);
            Warn(job.key, t, vk::to_string(vk::Result(r)).c_str());
            GiveBytes(std::move(job.guest));
            job.failed = true;
            return;
        }
    }
    auto view_of = [&](vk::ImageViewType type) {
        const vk::ImageViewCreateInfo vci{
            .image = image,
            .viewType = type,
            .format = l.format,
            .subresourceRange = {.aspectMask = vk::ImageAspectFlagBits::eColor,
                                 .baseMipLevel = first,
                                 .levelCount = l.levels - first,
                                 .baseArrayLayer = 0,
                                 .layerCount = l.slices},
        };
        auto [vr, view] = instance->GetDevice().createImageView(vci);
        return vr == vk::Result::eSuccess ? VkImageView(view) : VK_NULL_HANDLE;
    };
    tex.allocation = allocation;
    tex.image = image;
    if (from_pool) {
        tex.view_array = reused.view_array;
        tex.view = reused.view;
    } else {
        tex.view_array = view_of(vk::ImageViewType::e2DArray);
        tex.view = l.cube ? view_of(vk::ImageViewType::eCube)
                   : l.slices == 1 ? view_of(vk::ImageViewType::e2D)
                                   : tex.view_array;
    }
    job.image = image;
}
} // namespace

void Init(const Vulkan::Instance& vulkan) {
    instance = &vulkan;
    SetBudget(vulkan);
    anisotropy = vulkan.IsAnisotropicFilteringSupported();
    const auto chain = vulkan.GetPhysicalDevice()
                           .getFeatures2<vk::PhysicalDeviceFeatures2, vk::PhysicalDeviceVulkan12Features>();
    mirror_clamp = chain.get<vk::PhysicalDeviceVulkan12Features>().samplerMirrorClampToEdge;
    std::thread(UploadThread).detach();
}

std::uint64_t TSharpBase(const std::uint32_t* tsharp) {
    return Decode(tsharp).base;
}

Info Describe(const std::uint32_t* tsharp) {
    const TSharp t = Decode(tsharp);
    return Info{t.base,    t.width,      t.height,     t.dfmt, t.nfmt,
                t.dst_sel, t.last_level, TextureFormat(t.dfmt, t.nfmt), t.tiling, t.type};
}

const Texture* Get(const std::uint32_t* tsharp) {
    if (!instance) {
        return nullptr;
    }
    const u64 key = Fnv(reinterpret_cast<const u8*>(tsharp), 24);
    const u64 now = host.serial ? host.serial() : 0;
    if (const auto it = replacements.find(key); it != replacements.end()) {
        auto& current = textures.at(key);
        current->last_used = now;
        if (!it->second->ready.load(std::memory_order_acquire)) {
            return current.get(); // keep the last video frame visible while the next one uploads
        }
        auto next = std::move(it->second);
        replacements.erase(it);
        if (next->broken.load(std::memory_order_relaxed)) {
            Retire(std::move(next));
            return current.get();
        }
        Retire(std::move(current));
        current = std::move(next);
        return current.get();
    }
    bool remade_now = false;
    if (const auto it = textures.find(key); it != textures.end()) {
        Texture* found = it->second.get();
        found->last_used = now;
        // a stale texture is made again once its upload has gone (that keeps its image)
        if (!found->ready.load(std::memory_order_acquire)) {
            return found; // made on the upload thread: the recorder waits for it
        }
        if (!found->stale.load(std::memory_order_acquire)) {
            return found->image && !found->broken.load(std::memory_order_relaxed) ? found : nullptr;
        }
        remade.fetch_add(1, std::memory_order_relaxed);
        remade_now = true;
    }
    // an empty entry remembers a texture that could not be made
    auto& cache = remade_now ? replacements : textures;
    Texture& tex = *(cache[key] = std::make_unique<Texture>());
    tex.last_used = now;
    const TSharp t = Decode(tsharp);
    Layout l{};
    auto unmade = [&]() -> const Texture* {
        tex.broken.store(true, std::memory_order_relaxed);
        tex.ready.store(true, std::memory_order_release);
        return remade_now ? textures.at(key).get() : nullptr;
    };
    if (!GetLayout(t, &l)) {
        unsupported.fetch_add(1, std::memory_order_relaxed);
        Warn(key, t, "format or tiling");
        return unmade();
    }
    if (l.total > MaxTextureBytes) {
        unsupported.fetch_add(1, std::memory_order_relaxed);
        Warn(key, t, "too large");
        return unmade();
    }
    // lab: BB_VK_LOG_TEXTURES=1 names every texture made from guest memory (to find ones whose
    // memory only shadPS4's compute writes, which this renderer then reads stale)
    static const bool log_textures = [] {
        const char* v = std::getenv("BB_VK_LOG_TEXTURES");
        return v && v[0] == '1';
    }();
    if (log_textures) {
        std::printf("Native Vulkan: texture made %llx %ux%u tiling %u dfmt %u nfmt %u levels %u\n",
                    (unsigned long long)t.base, t.width, t.height, t.tiling, t.dfmt, t.nfmt,
                    t.last_level + 1);
    }
    u64 bytes = 0;
    for (u32 m = 0; m < l.levels; ++m) {
        bytes += u64(l.mips[m].ew) * l.mips[m].eh * l.eb * l.slices;
    }
    if (total_bytes.load() + bytes > budget) {
        if (!host.retire) {
            over_budget.fetch_add(1, std::memory_order_relaxed);
            cache.erase(key); // tried again once memory is free
            return nullptr;
        }
        Evict(bytes, now);
        if (total_bytes.load() + bytes > budget) {
            over_budget.fetch_add(1, std::memory_order_relaxed); // made anyway: all in use
        }
    }
    // watched before it is read: a write from then on makes it stale
    tex.base = t.base;
    tex.size = l.total;
    if (host.retire && BbMem::IsMapped(t.base, l.total)) {
        std::lock_guard lk(watch_mutex);
        Watch(&tex);
    }
    // lab BB_VK_LOG_COPIES=1 (track select bug): textures that can never go stale, and remakes
    static const bool log_textures_life = [] {
        const char* v = std::getenv("BB_VK_LOG_COPIES");
        return v && v[0] == '1';
    }();
    if (log_textures_life) {
        static const auto start = std::chrono::steady_clock::now();
        const double sec = std::chrono::duration<double>(std::chrono::steady_clock::now() - start).count();
        static std::unordered_set<u64> told_unwatched;
        static std::unordered_map<u64, double> last_remake_log;
        if (!tex.watched && told_unwatched.size() < 300 && told_unwatched.insert(t.base).second) {
            std::printf("Native Vulkan: [%.1f s] texture %llx %ux%u dfmt %u tiling %u is not watched "
                        "(%s): game writes to it will not refresh it\n",
                        sec, (unsigned long long)t.base, t.width, t.height, t.dfmt, t.tiling,
                        host.retire ? "not GPU-mapped memory" : "no host");
        }
        double& last = last_remake_log[t.base];
        if (remade_now && sec - last >= 1.0) {
            last = sec;
            std::printf("Native Vulkan: [%.1f s] texture %llx %ux%u dfmt %u remade (the game wrote it)\n",
                        sec, (unsigned long long)t.base, t.width, t.height, t.dfmt);
        }
    }
    const u32 first = std::min(t.base_level, l.levels - 1);
    tex.first_level = first;
    tex.cube = l.cube;
    tex.width = l.width0;
    tex.height = l.height0;
    tex.levels = l.levels;
    tex.slices = l.slices;
    tex.format = l.format;
    tex.bytes = bytes;
    total_bytes.fetch_add(bytes, std::memory_order_relaxed);
    made.fetch_add(1, std::memory_order_relaxed);
    made_bytes.fetch_add(bytes, std::memory_order_relaxed);

    // read, made and untiled on the upload thread (Realize, Plan, DetileInto): the capture thread,
    // which the game waits for, took up to 70 ms where a race started with new textures
    Job job{&tex, VK_NULL_HANDLE, l.levels, l.slices, {}, {}};
    job.t = t;
    job.l = l;
    job.key = key;
    uploads_pending.fetch_add(1, std::memory_order_relaxed);
    {
        std::lock_guard lk(upload_mutex);
        upload_queue.push_back(std::move(job));
    }
    upload_cv.notify_one();
    return remade_now ? textures.at(key).get() : &tex;
}

VkSampler Sampler(const std::uint32_t ss[4], bool compare, bool depth) {
    if (!instance) {
        return VK_NULL_HANDLE;
    }
    const u64 key = Fnv(reinterpret_cast<const u8*>(ss), 16) ^ (compare ? 0x5bd1e995ull : 0) ^
                    (depth ? 0x9e3779b97f4a7c15ull : 0);
    if (const auto it = samplers.find(key); it != samplers.end()) {
        return it->second;
    }
    // S# fields as the D3D11 port's GetSampler (port/src/gfx/renderer.cpp)
    const u32 max_aniso = 1u << std::min<u32>((ss[0] >> 9) & 7, 4);
    const u32 depth_func = (ss[0] >> 12) & 7;
    const u32 mag = (ss[2] >> 20) & 3, min = (ss[2] >> 22) & 3, mipf = (ss[2] >> 26) & 3;
    const bool lin_mag = mag == 1 || mag == 3, lin_min = min == 1 || min == 3;
    // PC extra, as shadPS4's ForceAnisotropy: 16x for mipmapped samplers whose min filter is
    // bilinear or anisotropic linear, not for depth reads, and the game's mip filter is kept;
    // anisotropic filters the game asks for keep their own ratio. BB_ANISO as shadPS4's (16; 0 or
    // 1: the game's)
    static const u32 forced_ratio = [] {
        const char* env = std::getenv("BB_ANISO");
        const int v = env ? std::atoi(env) : 16;
        return v >= 16 ? 16u : v >= 8 ? 8u : v >= 4 ? 4u : v >= 2 ? 2u : 0u;
    }();
    const bool forced = anisotropy && forced_ratio && !compare && !depth && mipf != 0 &&
                        (min == 1 || min == 3) && max_aniso < forced_ratio;
    const bool aniso = forced || (anisotropy && !compare && (mag >= 2 || min >= 2) && max_aniso > 1);
    const float min_lod = (ss[1] & 0xfff) / 256.0f;
    float max_lod = mipf == 0 ? min_lod : ((ss[1] >> 12) & 0xfff) / 256.0f;
    if (max_lod >= 15.9f) {
        max_lod = VK_LOD_CLAMP_NONE;
    }
    const u32 border = ss[3] >> 30; // 0 transparent black, 1 opaque black, 2 opaque white
    static constexpr vk::CompareOp ops[] = {
        vk::CompareOp::eNever,   vk::CompareOp::eLess,     vk::CompareOp::eEqual,
        vk::CompareOp::eLessOrEqual, vk::CompareOp::eGreater, vk::CompareOp::eNotEqual,
        vk::CompareOp::eGreaterOrEqual, vk::CompareOp::eAlways};
    const vk::SamplerCreateInfo sci{
        .magFilter = lin_mag || aniso ? vk::Filter::eLinear : vk::Filter::eNearest,
        .minFilter = lin_min || aniso ? vk::Filter::eLinear : vk::Filter::eNearest,
        .mipmapMode = mipf == 2 ? vk::SamplerMipmapMode::eLinear : vk::SamplerMipmapMode::eNearest,
        .addressModeU = AddressMode(ss[0]),
        .addressModeV = AddressMode(ss[0] >> 3),
        .addressModeW = AddressMode(ss[0] >> 6),
        .mipLodBias = float(std::int32_t((ss[2] & 0x3fff) << 18) >> 18) / 256.0f,
        .anisotropyEnable = aniso,
        .maxAnisotropy = forced ? float(forced_ratio) : aniso ? float(max_aniso) : 1.0f,
        .compareEnable = compare,
        .compareOp = compare ? (depth_func ? ops[depth_func] : vk::CompareOp::eLessOrEqual)
                             : vk::CompareOp::eNever,
        .minLod = min_lod,
        .maxLod = max_lod,
        .borderColor = border == 0   ? vk::BorderColor::eFloatTransparentBlack
                       : border == 1 ? vk::BorderColor::eFloatOpaqueBlack
                                     : vk::BorderColor::eFloatOpaqueWhite,
        .unnormalizedCoordinates = VK_FALSE,
    };
    auto [r, sampler] = instance->GetDevice().createSampler(sci);
    if (r != vk::Result::eSuccess) {
        std::printf("Native Vulkan: sampler %08x %08x %08x %08x not created (%s)\n", ss[0], ss[1],
                    ss[2], ss[3], vk::to_string(r).c_str());
        return samplers[key] = VK_NULL_HANDLE;
    }
    return samplers[key] = sampler;
}

void Collect() {
    if (!host.retire || !budget) {
        return;
    }
    static std::vector<std::pair<u64, u64>> old; // as IdleTextures, the next to go last
    static u64 looked = 0;
    const u64 now = host.serial(), full = budget - budget / 8;
    if (total_bytes.load(std::memory_order_relaxed) <= full) {
        old.clear();
        return;
    }
    if (old.empty()) {
        if (now - looked < AheadEvery) {
            return;
        }
        looked = now;
        old = IdleTextures(AheadAfter, now);
        std::reverse(old.begin(), old.end());
    }
    for (int gone = 0; gone < 2 && !old.empty();) {
        const u64 key = old.back().second;
        old.pop_back();
        // used, or gone, since it was looked for
        if (const auto it = textures.find(key); it != textures.end() && Idle(key, *it->second, AheadAfter, now)) {
            EvictOne(key);
            ++gone;
        }
    }
}

void Made(std::uint64_t* count, std::uint64_t* bytes) {
    *count = made.load(std::memory_order_relaxed);
    *bytes = made_bytes.load(std::memory_order_relaxed);
}

Stats GetStats() {
    std::size_t pages = 0;
    {
        std::lock_guard lk(watch_mutex);
        pages = page_watches.size();
    }
    return Stats{textures.size() + replacements.size(), total_bytes.load(), uploads_done.load(),
                 uploads_pending.load(),   upload_batches.load(), unsupported.load(),
                 unreadable.load(),        over_budget.load(),   failed.load(),
                 samplers.size(),          evicted.load(),        remade.load(),
                 pages,                    pool_reused.load(),    pool_kept.load(),
                 [] {
                     std::lock_guard lk(pool_mutex);
                     return pool_bytes;
                 }()};
}
} // namespace BbNativeVk::Tex
