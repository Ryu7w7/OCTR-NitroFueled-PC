#!/usr/bin/env bash
set -euo pipefail
cd -- "$(dirname -- "$0")"
mkdir -p out
release=$(python3 tools/build_version.py)
# Windows: MSYS2 CLANG64 (packages in packaging/windows/README.md). The GPU library is static
# there and CMake links sacredfire.exe as well; no PGO (GCC-only flags), LTO off by default.
case $(uname -s) in
MINGW*|MSYS*)
    # shellcheck source=msys2-env.sh
    source ./msys2-env.sh
    for tool in clang cmake ninja pkg-config; do
        command -v "$tool" >/dev/null || { echo "Need $tool from MSYS2 CLANG64 (packaging/windows/README.md)." >&2; exit 1; }
    done
    if [[ ! -f gpu/third_party/fsr-vulkan/CMakeLists.txt || ! -f gpu/third_party/imgui/imgui.h ||
          ! -f gpu/third_party/xbyak/xbyak/xbyak.h ]]; then
        git submodule update --init --recursive
    fi
    for patch in gpu/patches/fsr-vulkan/*.patch; do
        if ! git -C gpu/third_party/fsr-vulkan apply --reverse --check "$PWD/$patch" 2>/dev/null; then
            git -C gpu/third_party/fsr-vulkan apply "$PWD/$patch"
        fi
    done
    cmake -S gpu -B out/gpu-win -G Ninja -DCMAKE_BUILD_TYPE=RelWithDebInfo -DBB_PGO=off -DSACREDFIRE_RELEASE="$release" \
        -DBB_LTO="${BB_LTO:-OFF}" -DCMAKE_C_COMPILER=clang -DCMAKE_CXX_COMPILER=clang++ >/dev/null
    echo "GPU library and loader: LTO ${BB_LTO:-OFF}"
    if ! ninja -C out/gpu-win sacredfire bb-gpu-capabilities ctr-launcher > out/gpu-build.log 2>&1; then
        grep -v '^\[' out/gpu-build.log | tail -40 >&2
        echo 'Build failed (full log: out/gpu-build.log)' >&2; exit 1
    fi
    cp out/gpu-win/sacredfire.exe out/gpu-win/bb-gpu-capabilities.exe out/gpu-win/CTR-NitroFueled-PC.exe out/
    # BB_VERSION names a build before its release tag exists (BB_VERSION=v0.5 bash build.sh).
    version=$release
    printf '%s-windows\n' "$version" > out/VERSION
    BB_VERSION="$release" bash eosbridge/build.sh --auto
    echo "Built $PWD/out/sacredfire.exe ($(cat out/VERSION))"
    exit 0
    ;;
esac
if [[ -z ${CC:-} ]]; then
    CC=$(command -v cc || command -v gcc || true)
    if [[ -z $CC ]]; then
        for candidate in /nix/store/*-gcc-wrapper-*/bin/gcc; do
            if [[ -x $candidate ]]; then CC=$candidate; break; fi
        done
    fi
fi
if [[ -z ${CC:-} ]]; then echo 'Install GCC/Clang or set CC.' >&2; exit 1; fi
# Dependencies come from pkg-config (Vulkan loader/headers, SDL3). On NixOS the
# environment is provided by shell.nix; re-enter it automatically if needed.
if ! { command -v pkg-config >/dev/null && pkg-config --exists vulkan sdl3 'liblzma >= 5.4' && command -v cmake >/dev/null && command -v ninja >/dev/null; }; then
    if [[ -z ${BB_IN_NIX_SHELL:-} ]] && command -v nix-shell >/dev/null; then
        exec env BB_IN_NIX_SHELL=1 nix-shell shell.nix --run "bash build.sh $*"
    fi
    echo 'Need pkg-config with vulkan, sdl3 and liblzma >= 5.4, cmake and ninja (see shell.nix).' >&2; exit 1
fi
# SacredFire: header-only libraries the host lacks (magic_enum, VulkanMemoryAllocator, xbyak) come
# from tools/deps.sh into out/deps/prefix; CMake finds them through CMAKE_PREFIX_PATH.
if [[ ! -f out/deps/prefix/include/vk_mem_alloc.h ]]; then bash tools/deps.sh; fi
export CMAKE_PREFIX_PATH="$PWD/out/deps/prefix${CMAKE_PREFIX_PATH:+:$CMAKE_PREFIX_PATH}"
read -r -a includes <<< "$(pkg-config --cflags vulkan sdl3 liblzma)"
read -r -a libraries <<< "$(pkg-config --libs vulkan sdl3 liblzma)"
# GPU library (shadPS4 video core + drivers), built by CMake into out/gpu/libbbgpu.so.
# BB_PGO: generate (instrumented build that writes pgo/ while the game runs), use, off.
# Default: use the profile in pgo/ when there is one. BB_LTO=OFF disables link-time optimization.
if [[ ${BB_SKIP_GPU:-0} == 1 ]]; then
    [[ -s out/gpu/libbbgpu.so ]] || { echo 'BB_SKIP_GPU=1 needs an existing out/gpu/libbbgpu.so' >&2; exit 1; }
    echo 'GPU build skipped; using existing out/gpu/libbbgpu.so'
else
pgo=${BB_PGO:-}
if [[ -z $pgo ]]; then
    if [[ -n $(find pgo -name '*.gcda' -print -quit 2>/dev/null) ]]; then pgo=use; else pgo=off; fi
fi
mkdir -p pgo
# Submodules (git clone --recursive, or: git submodule update --init) and this port's changes
# to FSR-Vulkan (gpu/patches/fsr-vulkan), applied to its working tree once.
if [[ ! -f gpu/third_party/fsr-vulkan/CMakeLists.txt || ! -f gpu/third_party/imgui/imgui.h ]]; then
    git submodule update --init --recursive
fi
# bbport 0.51 (issue 124): a checkout updated from an earlier version keeps that version's patch
# applied, and the new one applies neither way ("patch does not apply"): the submodule's tree
# holds nothing but these patches, so it is reset and they are applied again.
fsr_patches_apply() {
    for patch in gpu/patches/fsr-vulkan/*.patch; do
        if ! git -C gpu/third_party/fsr-vulkan apply --reverse --check "$PWD/$patch" 2>/dev/null; then
            git -C gpu/third_party/fsr-vulkan apply "$@" "$PWD/$patch" || return 1
        fi
    done
}
if ! fsr_patches_apply --check 2>/dev/null; then
    echo 'FSR-Vulkan: an earlier version of the port changed it; resetting it and patching again'
    git -C gpu/third_party/fsr-vulkan checkout -- .
fi
fsr_patches_apply
cmake -S gpu -B out/gpu -G Ninja -DCMAKE_BUILD_TYPE=RelWithDebInfo -DBB_PGO="$pgo" \
    -DBB_LTO="${BB_LTO:-ON}" -DBB_PGO_DIR="$PWD/pgo" >/dev/null
echo "GPU library: PGO $pgo, LTO ${BB_LTO:-ON}"
# A failed GPU build must stop here: an older libbbgpu.so would otherwise be used silently.
if ! ninja -C out/gpu bbgpu > out/gpu-build.log 2>&1; then
    grep -v '^\[' out/gpu-build.log | tail -40 >&2
    echo 'GPU library build failed (full log: out/gpu-build.log)' >&2; exit 1
fi
fi
# $ORIGIN/gpu: packaged copies keep the library next to the binary without patching it.
gpu=(-Lout/gpu -lbbgpu -Wl,-rpath,'$ORIGIN/gpu' -Wl,-rpath,"$PWD/out/gpu" -rdynamic)
# Produce a native ELF object and keep the incbin operand independent of checkout path.
(cd src && "$CC" -c bank.S -o ../out/bank.o)
"$CC" -std=c11 -O2 -g -DFLEET -Isrc -c src/blower.c -o out/blower.o
runtime=(src/runtime*.c out/blower.o out/bank.o)
# isa_emulate runs inside guest code: no XMM/YMM.
"$CC" -std=c11 -O2 -g -Wall -Wextra -Werror -mgeneral-regs-only -c src/isa_emulate.c -o out/isa_emulate.o
# Third-party decoders: compiled once, without this project's -Werror policy.
atrac9=(third_party/LibAtrac9/C/src/*.c)
if [[ ! -f out/libatrac9.a || -n $(find third_party/LibAtrac9/C/src -newer out/libatrac9.a -name '*.c') ]]; then
    rm -rf out/atrac9 && mkdir -p out/atrac9
    for source in "${atrac9[@]}"; do "$CC" -std=c99 -O2 -g -w -c "$source" -o "out/atrac9/$(basename "${source%.c}").o"; done
    ar rcs out/libatrac9.a out/atrac9/*.o
fi
# Regenerate the translated C text table from lang/*.json before compiling.
python3 tools/gen_octr_texts.py >/dev/null
# The key of the port's encrypted content (src/runtime_content_crypt.c), as gpu/CMakeLists.txt does on Windows: a
# file kept out of the repository (SACREDFIRE_CONTENT_KEY_FILE, else $OCTR_CONTENT_KEY_FILE, else octr-content.key
# beside the checkout), in the binary as two halves, the key XOR a mask made now, and the mask. Without it the
# game reads every unencrypted file as before and refuses the encrypted ones.
key_file=${SACREDFIRE_CONTENT_KEY_FILE:-${OCTR_CONTENT_KEY_FILE:-../octr-content.key}}
content_key=()
rm -f out/content-key/content_key.h
if [[ -f $key_file ]]; then
    mkdir -p out/content-key
    python3 - "$key_file" out/content-key/content_key.h <<'EOF' || exit 1
import os, re, sys
key = open(sys.argv[1], encoding='ascii').read().strip()
if not re.fullmatch('[0-9a-fA-F]{64}', key):
    sys.exit('The content key must be 64 hex digits')
key, mask = bytes.fromhex(key), os.urandom(32)
a = ','.join(f'0x{k ^ m:02x}' for k, m in zip(key, mask))
b = ','.join(f'0x{m:02x}' for m in mask)
with open(sys.argv[2], 'w', encoding='ascii') as f:
    f.write('/* generated by build.sh: do not commit */\n'
            f'static const unsigned char content_key_a[32] = {{{a}}};\n'
            f'static const unsigned char content_key_b[32] = {{{b}}};\n')
EOF
    content_key=(-DOCTR_CONTENT_KEY=1 -Iout/content-key)
    echo "Content key: from $key_file"
else
    echo "Content key: none (encrypted content files will not open)"
fi
# Skip the game link when nothing it reads changed: run.sh calls this on every launch.
# out/isa_emulate.o is rebuilt every run, so its source (src/isa_emulate.c) is what counts.
stamp=out/.sacredfire-stamp
identity="$release|$CC|${includes[*]}|${libraries[*]}|${content_key[*]}"
if [[ -x out/sacredfire && -f $stamp && $(<"$stamp") == "$identity" ]] &&
   [[ -z $(find src build.sh out/libatrac9.a out/gpu/libbbgpu.so ${key_file:+"$key_file"} -newer out/sacredfire -print -quit 2>/dev/null) ]]; then
    echo "Up to date: $PWD/out/sacredfire ($release)"
else
    "$CC" -std=c11 -O2 -g -Wall -Wextra -Werror -Wno-format-truncation -Wno-stringop-truncation -pthread -no-pie "${includes[@]}" "${content_key[@]}" "-DSACREDFIRE_RELEASE=\"$release\"" -I. -Isrc src/probe.c "${runtime[@]}" src/cpu_check.c src/vulkan_smoke.c out/isa_emulate.o src/isa_rewrite.c out/libatrac9.a -lm "${gpu[@]}" "${libraries[@]}" -o out/sacredfire
    printf '%s\n' "$identity" > "$stamp"
    echo "Built $PWD/out/sacredfire"
fi
bash launcher/build.sh
# Embed and package the same platform-independent release/build identity.
version=$release
printf '%s\n' "$version" > out/VERSION
echo "Version: $version (out/VERSION)"
# GPU check for run.sh (live_resolution=auto) and the launcher's gamepad list (--gamepads).
"$CC" -std=c11 -O2 -Wall -Wextra -Werror "${includes[@]}" tools/gpu_capabilities.c "${libraries[@]}" -o out/bb-gpu-capabilities
if [[ ${1:-} == --test ]]; then
    "$CC" -std=c11 -O2 -g -Wall -Wextra -Werror -ffunction-sections -fdata-sections -Isrc tests/test_online_race_transition.c -Wl,--gc-sections -lm -o out/online-race-transition-test
    out/online-race-transition-test
    "$CC" -std=c11 -O2 -g -Wall -Wextra -Werror -Isrc tests/test_online_mode.c src/runtime_online_mode.c -lm -o out/online-mode-test
    out/online-mode-test
    "$CC" -std=c11 -O2 -g -Wall -Wextra -Werror -Isrc tests/test_race_options.c src/runtime_tt_reference.c src/runtime_ai_catchup.c -lm -o out/race-options-test
    out/race-options-test
    "$CC" -std=c11 -O2 -g -Wall -Wextra -Werror -Isrc tests/test_ai_catchup.c -lm -o out/ai-catchup-test
    out/ai-catchup-test
    "$CC" -std=c11 -O2 -g -Wall -Wextra -Werror tests/test_tt_reference.c -lm -o out/tt-reference-test
    out/tt-reference-test
    "$CC" -std=c11 -O2 -g -Wall -Wextra -Werror -Isrc tests/test_itemless.c -o out/itemless-test
    out/itemless-test
    "$CC" -std=c11 -O2 -g -Wall -Wextra -Werror -pthread -Isrc tests/test_public_itemless.c src/runtime_party_server.c -o out/public-itemless-test
    out/public-itemless-test
    "$CC" -std=c11 -O2 -g -Wall -Wextra -Werror -pthread -Isrc tests/test_party_server.c -o out/party-server-test
    out/party-server-test
    "$CC" -std=c11 -O2 -g -Wall -Wextra -Werror -pthread -Isrc tests/test_room_mode.c -o out/room-mode-test
    out/room-mode-test
    "$CC" -std=c11 -O2 -g -Wall -Wextra -Werror -Isrc tests/test_grid_limit.c -o out/grid-limit-test
    out/grid-limit-test
    "$CC" -std=c11 -O2 -g -Wall -Wextra -Werror -Isrc tests/test_grid_count.c -o out/grid-count-test
    out/grid-count-test
    "$CC" -std=gnu11 -O2 -g -Wall -Wextra -Werror -pthread -Isrc tests/test_crossworld_draw.c out/bank.o -lm -o out/crossworld-draw-test
    out/crossworld-draw-test > out/crossworld-draw-test.log
    "$CC" -std=gnu11 -O2 -g -Wall -Wextra -Werror -pthread -Isrc tests/test_item_watch.c -o out/item-watch-test
    out/item-watch-test
    "$CC" -std=gnu11 -O2 -g -Wall -Wextra -Werror -pthread -Isrc tests/test_ttrun_view.c -o out/ttrun-view-test
    rm -rf out/ttrun-view && mkdir out/ttrun-view && out/ttrun-view-test out/ttrun-view
    "$CC" -std=gnu11 -O2 -g -Wall -Wextra -Werror -pthread -Isrc tests/test_ttrun_offer.c -o out/ttrun-offer-test
    rm -rf out/ttrun-offer && mkdir out/ttrun-offer && out/ttrun-offer-test out/ttrun-offer
    "$CC" -std=c11 -O2 -g -Wall -Wextra -Werror -pthread -Isrc tests/test_chat.c -o out/chat-test
    out/chat-test
    "$CC" -std=c11 -D_GNU_SOURCE -O2 -g -Wall -Wextra -Werror -Isrc tests/test_room_player_points.c -o out/room-player-points-test
    out/room-player-points-test
    "$CC" -std=gnu11 -O2 -g -Wall -Wextra -Werror -Isrc tests/test_save_items.c src/runtime_save_inventory.c -o out/save-items-test
    out/save-items-test
    "$CC" -std=c11 -O2 -g -Wall -Wextra -Werror -Isrc tests/test_lap_times.c -o out/lap-times-test
    out/lap-times-test
    "$CC" -std=c11 -O2 -g -Wall -Wextra -Werror -pthread -Isrc tests/test_name_colors.c -o out/name-colors-test
    out/name-colors-test
    "$CC" -std=gnu11 -O2 -g -Wall -Wextra -Werror -ffunction-sections -fdata-sections -Wl,--gc-sections -pthread -Isrc tests/test_private_peer.c src/runtime_net_bridge.c src/runtime_net_eos.c -o out/private-peer-test
    out/private-peer-test
    "$CC" -std=c11 -D_GNU_SOURCE -O2 -g -Wall -Wextra -Werror -pthread -Isrc tests/test_floor_items.c -lm -o out/floor-items-test
    out/floor-items-test
    "$CC" -std=gnu11 -O2 -g -Wall -Wextra -Werror -Isrc tests/test_look_guard.c src/runtime_look_guard.c -o out/look-guard-test
    out/look-guard-test
    "$CC" -std=c11 -O2 -g -Wall -Wextra -Werror -pthread -Isrc tests/test_ranked.c -o out/ranked-test
    out/ranked-test
    "$CC" -std=gnu11 -O2 -g -Wall -Wextra -Werror -ffunction-sections -fdata-sections -Wl,--gc-sections -pthread -Isrc tests/test_catchup_lan.c src/runtime_net_ping.c src/runtime_net_tunnel.c src/runtime_ai_catchup.c src/runtime_net_bridge.c src/runtime_net_eos.c -lm -o out/catchup-lan-test
    out/catchup-lan-test
    "$CC" -std=gnu11 -O2 -g -Wall -Wextra -Werror -ffunction-sections -fdata-sections -Wl,--gc-sections -pthread -Isrc tests/test_net_bridge.c src/runtime_net_bridge.c src/runtime_net_eos.c src/runtime_net_ping.c src/runtime_net_tunnel.c src/runtime_ai_catchup.c -lm -o out/net-bridge-test
    out/net-bridge-test
    "$CC" -std=gnu11 -O2 -g -Wall -Wextra -Werror -ffunction-sections -fdata-sections -Wl,--gc-sections -pthread -Isrc tests/test_net_eos.c src/runtime_net_eos.c src/runtime_net_bridge.c src/runtime_net_ping.c src/runtime_net_tunnel.c src/runtime_ai_catchup.c -lm -o out/net-eos-test
    out/net-eos-test
    "${CXX:-c++}" -std=c++20 -O2 -Wall -Wextra -Werror -Igpu/shim -Igpu/shadps4 tests/test_graphics_tab.cpp -o out/graphics-tab-test
    out/graphics-tab-test
    "$CC" -std=c11 -O2 -g -Wall -Wextra -Werror -pthread -Isrc tests/test_lzma.c $(pkg-config --cflags --libs liblzma) -o out/lzma-test
    out/lzma-test
    "$CC" -std=c11 -O2 -g -Wall -Wextra -Werror -pthread "${includes[@]}" -I. -Isrc tests/test_pad.c "${libraries[@]}" -o out/pad-test
    out/pad-test
    "$CC" -std=c11 -O2 -g -Wall -Wextra -Werror -pthread -I. -Isrc tests/test_runtime.c "${runtime[@]}" out/libatrac9.a -lm "${gpu[@]}" "${libraries[@]}" -o out/runtime-test
    out/runtime-test
    "$CC" -std=c11 -O2 -g -Wall -Wextra -Werror -pthread -Isrc tests/test_file_mods.c -o out/file-mods-test
    out/file-mods-test
    "$CC" -std=c11 -O2 -g -Wall -Wextra -Werror -pthread -Isrc tests/test_track_files.c -o out/track-files-test
    out/track-files-test
    "$CC" -std=gnu11 -O1 -g -Wall -Wextra -Werror -pthread -Isrc tests/test_type_release.c -o out/type-release-test
    BB_TYPE_DIAG=0 out/type-release-test
    BB_TYPE_DIAG=0 GAME_LEVEL=1 out/type-release-test
    AT_MEMORY=1 out/type-release-test
    AT_MEMORY=1 GAME_LEVEL=1 out/type-release-test
    "$CC" -std=c11 -O2 -g -Wall -Wextra -Werror -pthread -I. -Isrc tests/test_sema.c "${runtime[@]}" out/libatrac9.a -lm "${gpu[@]}" "${libraries[@]}" -o out/sema-test
    out/sema-test
    "$CC" -std=c11 -D_GNU_SOURCE -O2 -g -Wall -Wextra -Werror -I. -Isrc tests/test_content.c src/runtime_content.c -o out/content-test
    out/content-test
    out/content-test --addons
    "$CC" -std=c11 -O2 -g -Wall -Wextra -Werror -pthread -I. -Isrc tests/test_eventflag.c "${runtime[@]}" out/libatrac9.a -lm "${gpu[@]}" "${libraries[@]}" -o out/eventflag-test
    out/eventflag-test
    "$CC" -std=c11 -O2 -g -Wall -Wextra -Werror -pthread -Isrc tests/test_eventflag_load.c -o out/eventflag-load-test
    out/eventflag-load-test
    "$CC" -std=c11 -O2 -g -Wall -Wextra -Werror -Isrc tests/test_net_tunnel.c src/runtime_net_tunnel.c -o out/net-tunnel-test
    out/net-tunnel-test
    "$CC" -std=c11 -O2 -g -Wall -Wextra -Werror -Isrc tests/test_net_ping.c src/runtime_net_ping.c -o out/net-ping-test
    out/net-ping-test
    "$CC" -std=c11 -O2 -g -Wall -Wextra -Werror -pthread -I. -Isrc "${includes[@]}" tests/test_savedata_guest.c -o out/savedata-guest-test
    out/savedata-guest-test > /dev/null
    "$CC" -std=c11 -D_GNU_SOURCE -O2 -g -Wall -Wextra -Werror -pthread -Isrc tests/test_http_ryunet.c src/runtime_http.c src/runtime_net_bridge.c -o out/http-ryunet-test
    out/http-ryunet-test > /dev/null
fi
