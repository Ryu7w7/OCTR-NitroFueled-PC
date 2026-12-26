# bbport GPU library: shadPS4 video core + shader recompiler + Gnm/VideoOut
# drivers, adapted to the native_probe runtime through shims in shim/.
cmake_minimum_required(VERSION 3.24)
project(bbgpu LANGUAGES C CXX)
set(CMAKE_CXX_STANDARD 23)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_POSITION_INDEPENDENT_CODE ON)
if (NOT CMAKE_BUILD_TYPE)
    set(CMAKE_BUILD_TYPE RelWithDebInfo)
endif()
# Frame pointers keep the loader's thread dumps (watchdog, SIGUSR2 sampling) walkable.
add_compile_options(-fno-omit-frame-pointer)
if (WIN32)
    # Windows: the build directory's path stays out of the binary (assert and log file names,
    # debug names of lambdas); sources show as ./gpu/... and ./src/...
    get_filename_component(BB_SOURCE_ROOT "${CMAKE_CURRENT_SOURCE_DIR}/.." ABSOLUTE)
    add_compile_options(-ffile-prefix-map=${BB_SOURCE_ROOT}=.)
endif()

# bbport: link-time optimization (BB_LTO, default on) and profile-guided optimization
# (BB_PGO: off, generate = instrumented build writing into BB_PGO_DIR, use = build with that
# profile). Covers bbgpu and the static libraries linked into it. No -march: the same build
# runs on the Steam Deck.
option(BB_LTO "Link-time optimization of bbgpu" ON)
set(BB_PGO "off" CACHE STRING "Profile-guided optimization: off, generate, use")
set(BB_PGO_DIR "${CMAKE_CURRENT_SOURCE_DIR}/../pgo" CACHE PATH "Profile directory")
if (BB_LTO)
    include(CheckIPOSupported)
    check_ipo_supported(RESULT bb_ipo_ok OUTPUT bb_ipo_error)
    if (bb_ipo_ok)
        set(CMAKE_INTERPROCEDURAL_OPTIMIZATION ON)
    else()
        message(WARNING "LTO unavailable: ${bb_ipo_error}")
    endif()
endif()
if (BB_PGO STREQUAL "generate")
    # Atomic counters: the GPU, recording, preparation and copy threads run the same code.
    add_compile_options(-fprofile-generate=${BB_PGO_DIR} -fprofile-update=atomic)
    add_link_options(-fprofile-generate=${BB_PGO_DIR})
    add_compile_definitions(BB_PGO_GENERATE)
elseif (BB_PGO STREQUAL "use")
    # Partial training keeps unprofiled code optimized normally; counters from concurrent
    # threads can be slightly inconsistent (correction). Functions changed since the profile
    # (or built differently for it, bbgpu_init) are compiled without it.
    add_compile_options(-fprofile-use=${BB_PGO_DIR} -fprofile-partial-training
                        -fprofile-correction -Wno-missing-profile -Wno-coverage-mismatch)
endif()

find_package(Vulkan REQUIRED)
find_package(fmt REQUIRED)
find_package(Boost REQUIRED)
# bbport (Windows): MSYS2 has no magic_enum/miniz packages; the submodules are used instead.
find_package(magic_enum QUIET)
if (NOT magic_enum_FOUND)
    add_library(magic_enum INTERFACE)
    add_library(magic_enum::magic_enum ALIAS magic_enum)
    target_include_directories(magic_enum INTERFACE third_party/magic_enum/include
                                                    third_party/magic_enum/include/magic_enum)
endif()
find_package(tsl-robin-map REQUIRED)
find_package(VulkanMemoryAllocator CONFIG QUIET)
if (NOT VulkanMemoryAllocator_FOUND)
    # MSYS2 ships the header (include/vma/vk_mem_alloc.h) without a CMake package.
    find_path(VMA_INCLUDE_DIR vk_mem_alloc.h PATH_SUFFIXES vma REQUIRED)
    add_library(VulkanMemoryAllocator INTERFACE)
    add_library(GPUOpen::VulkanMemoryAllocator ALIAS VulkanMemoryAllocator)
    target_include_directories(VulkanMemoryAllocator INTERFACE ${VMA_INCLUDE_DIR})
endif()
find_package(PkgConfig REQUIRED)
pkg_check_modules(XXHASH REQUIRED IMPORTED_TARGET libxxhash)
pkg_check_modules(SDL3 REQUIRED IMPORTED_TARGET sdl3)
if (NOT WIN32)
    pkg_check_modules(X11 REQUIRED IMPORTED_TARGET x11)
endif()
find_package(miniz QUIET)
if (NOT miniz_FOUND)
    set(BUILD_EXAMPLES OFF CACHE BOOL "" FORCE)
    set(BUILD_TESTS OFF CACHE BOOL "" FORCE)
    set(BUILD_FUZZERS OFF CACHE BOOL "" FORCE)
    set(BUILD_SHARED_LIBS OFF)
    set(CMAKE_POLICY_VERSION_MINIMUM 3.5)
    add_subdirectory(third_party/miniz EXCLUDE_FROM_ALL)
    unset(CMAKE_POLICY_VERSION_MINIMUM)
    add_library(miniz::miniz ALIAS miniz)
endif()
# Zydis: on Windows built in from its single-file release (third_party/zydis-amalgamated): MSYS2
# has it only as libzydis.dll, which antivirus heuristics flagged (a disassembler DLL next to a
# game reads as a cheat tool). Elsewhere the system's.
if(WIN32)
    add_library(zydis_builtin STATIC third_party/zydis-amalgamated/src/Zydis.c)
    target_include_directories(zydis_builtin PUBLIC third_party/zydis-amalgamated/include
                               PRIVATE third_party/zydis-amalgamated/include/Zydis)
    target_compile_definitions(zydis_builtin PUBLIC ZYDIS_STATIC_BUILD ZYCORE_STATIC_BUILD)
    add_library(Zydis::Zydis ALIAS zydis_builtin)
else()
    find_package(Zydis REQUIRED)
endif()
find_program(GLSLANG_COMPILER NAMES glslang glslangValidator REQUIRED)

set(SIRIT_USE_SYSTEM_SPIRV_HEADERS OFF CACHE BOOL "" FORCE)
add_subdirectory(third_party/sirit EXCLUDE_FROM_ALL)

# bbport: FSR 3.1 temporal upscaling / frame generation, native Vulkan (MIT, FireBurn/FSR-Vulkan).
set(FFX_VK_PORTABLE_BUILD_TESTS OFF CACHE BOOL "" FORCE)
set(FFX_VK_PORTABLE_BUILD_PROBE OFF CACHE BOOL "" FORCE)
add_subdirectory(third_party/fsr-vulkan EXCLUDE_FROM_ALL)
# SacredFire (Windows, MinGW): the FidelityFX 1.1.4 host sources expect MSVC's CRT on _WIN32;
# GNU mode keeps MinGW's MSVC-compatible names (swprintf_s) visible and the header adds _countof.
if (MINGW)
    foreach(ffx_target ffx_vulkan_fsr3_host_1_1_4 ffx_vulkan_fsr3_vk_backend_1_1_4)
        if (TARGET ${ffx_target})
            set_target_properties(${ffx_target} PROPERTIES CXX_EXTENSIONS ON)
            target_compile_options(${ffx_target} PRIVATE
                -include ${CMAKE_CURRENT_SOURCE_DIR}/shim/ffx_mingw_compat.h)
        endif()
    endforeach()
endif()

# Host shaders -> headers (same scheme as shadPS4's host_shaders/CMakeLists.txt).
set(SHADER_SRC ${CMAKE_CURRENT_SOURCE_DIR}/shadps4/video_core/host_shaders)
set(SHADER_INCLUDE ${CMAKE_CURRENT_BINARY_DIR}/include)
set(SHADER_DIR ${SHADER_INCLUDE}/video_core/host_shaders)
set(SHADER_HEADERS "")
function(add_host_shader FILENAME SHADER_NAME)
    set(OUT ${SHADER_DIR}/${SHADER_NAME}.h)
    string(TOUPPER ${SHADER_NAME} SYMBOL)
    set(DEFINES ${ARGN})
    list(TRANSFORM DEFINES PREPEND "-D")
    add_custom_command(OUTPUT ${OUT}
        COMMAND ${CMAKE_COMMAND} -E make_directory ${SHADER_DIR}
        COMMAND ${GLSLANG_COMPILER} --target-env vulkan1.3 -o ${OUT} --vn ${SYMBOL} ${DEFINES} ${SHADER_SRC}/${FILENAME}
        COMMAND ${CMAKE_COMMAND} "-DHEADER_FILE=${OUT}" -P ${SHADER_SRC}/AddShaderHeaderInclude.cmake
        DEPENDS ${SHADER_SRC}/${FILENAME} VERBATIM)
    set(SHADER_HEADERS ${SHADER_HEADERS} ${OUT} PARENT_SCOPE)
endfunction()
add_host_shader(color_to_ms_depth.frag color_to_ms_depth_frag)
add_host_shader(ms_image_blit.frag ms_image_blit_frag)
add_host_shader(ms_image_blit.frag ms_image_blit_msaa_frag SRC_MSAA=1)
add_host_shader(fault_buffer_process.comp fault_buffer_process_comp)
add_host_shader(fs_tri.vert fs_tri_vert)
add_host_shader(fsr.comp fsr_easu_comp SAMPLE_EASU=1)
add_host_shader(fsr.comp fsr_rcas_comp SAMPLE_RCAS=1)
add_host_shader(post_process.frag post_process_frag)
add_host_shader(camera_motion.comp camera_motion_comp)
add_host_shader(upscale_merge.comp upscale_merge_comp)
add_host_shader(upscale_reactive.comp upscale_reactive_comp)
add_host_shader(taa.comp taa_comp)
add_host_shader(taa_sharpen.comp taa_sharpen_comp)
add_host_shader(taa_sharpen.comp taa_sharpen_ldr_comp LDR_OUTPUT=1)
add_host_shader(fsr4_color.comp fsr4_decode_comp)
add_host_shader(fsr4_color.comp fsr4_encode_comp ENCODE=1)
add_host_shader(ctr_fsr4_pack.comp ctr_fsr4_pack_comp)
add_host_shader(fsr4_reactive.comp fsr4_reactive_comp)
add_host_shader(ctr_fsr3_inputs.comp ctr_fsr3_inputs_comp)
add_host_shader(ctr_fsr3_inputs.comp ctr_fsr3_inputs_d_comp DEPTH_MSAA=1)
add_host_shader(ctr_fsr3_inputs.comp ctr_fsr3_inputs_v_comp VELOCITY_MSAA=1)
add_host_shader(ctr_fsr3_inputs.comp ctr_fsr3_inputs_dv_comp DEPTH_MSAA=1 VELOCITY_MSAA=1)
add_host_shader(buffer_multi_copy.comp buffer_multi_copy_comp)
add_host_shader(depth_resample.frag depth_resample_frag)
add_host_shader(depth_resample.frag depth_stencil_resample_frag HAS_STENCIL=1)
add_host_shader(depth_resample.frag depth_stencil_bits_frag STENCIL_BITS=1)
add_host_shader(depth_resample.frag depth_ms_resample_frag MSAA=1)
add_host_shader(depth_resample.frag depth_stencil_ms_resample_frag MSAA=1 HAS_STENCIL=1)
add_host_shader(depth_resample.frag depth_stencil_ms_bits_frag MSAA=1 STENCIL_BITS=1)
add_host_shader(ms_image_blit.frag ms_resample_frag SRC_MSAA=1 RESAMPLE=1)
add_host_shader(camera_motion.comp camera_motion_debug_comp DEBUG_OVERLAY=1)
foreach(BPP IN ITEMS 8 16 32 64 96 128)
    add_host_shader(tiling.comp tiling_micro_${BPP}_comp BITS_PER_PIXEL=${BPP} IS_MACRO_TILED=0)
    add_host_shader(tiling.comp tiling_macro_${BPP}_comp BITS_PER_PIXEL=${BPP} IS_MACRO_TILED=1)
endforeach()
add_custom_target(host_shaders DEPENDS ${SHADER_HEADERS})

file(GLOB_RECURSE VIDEO_CORE CONFIGURE_DEPENDS shadps4/video_core/*.cpp)
file(GLOB_RECURSE RECOMPILER CONFIGURE_DEPENDS shadps4/shader_recompiler/*.cpp)
list(FILTER VIDEO_CORE EXCLUDE REGEX "renderdoc\\.cpp$")
set(COMMON
    shadps4/common/decoder.cpp shadps4/common/error.cpp
    shadps4/common/io_file.cpp shadps4/common/native_clock.cpp shadps4/common/number_utils.cpp
    shadps4/common/path_util.cpp shadps4/common/rdtsc.cpp shadps4/common/spin_lock.cpp shadps4/common/recursive_lock.cpp
    shadps4/common/string_util.cpp shadps4/common/thread.cpp shadps4/common/signal_context.cpp
    shim/common/logging/log.cpp)
# The PS4's video player (libSceAvPlayer, FFmpeg): CTR imports neither it nor libSceVideodec (its videos are
# Bink), and MSYS2's FFmpeg brought 92 DLLs (129 MB: x265, AV1, JPEG XL, SVG...) into every package (27/11).
option(SACREDFIRE_AVPLAYER "Build the PS4 video player (needs FFmpeg)" OFF)
if (SACREDFIRE_AVPLAYER)
    file(GLOB AVPLAYER CONFIGURE_DEPENDS shadps4/core/libraries/avplayer/*.cpp)
    list(APPEND AVPLAYER shadps4/core/libraries/videodec/video_utils.cpp)
    pkg_check_modules(FFMPEG REQUIRED IMPORTED_TARGET libavformat libavcodec libavutil libswscale libswresample)
    set(BB_FFMPEG PkgConfig::FFMPEG)
else()
    set(AVPLAYER "")
    set(BB_FFMPEG "")
endif()
# Voice chat (shim/bbport_voice.cpp): Opus, already shipped beside FFmpeg (libopus-0.dll).
pkg_check_modules(OPUS REQUIRED IMPORTED_TARGET opus)
file(GLOB SHIM_SOURCES CONFIGURE_DEPENDS shim/*.cpp shim/*/*.cpp)
if (NOT WIN32)
    # The Direct3D 11 engine is Windows only; elsewhere shim/bbport_d3d11.cpp builds empty stubs.
    list(FILTER SHIM_SOURCES EXCLUDE REGEX "/shim/d3d11/")
endif()
# Windows: a DLL cannot leave the runtime_* symbols for bb-probe.exe to resolve, so the
# library is static there and linked into the executable.
if (WIN32)
    set(BBGPU_KIND STATIC)
else()
    set(BBGPU_KIND SHARED)
endif()
add_library(bbgpu ${BBGPU_KIND} ${VIDEO_CORE} ${RECOMPILER} ${COMMON} ${SHIM_SOURCES}
    shadps4/core/libraries/gnmdriver/gnmdriver.cpp
    shadps4/core/libraries/videoout/driver.cpp shadps4/core/libraries/videoout/video_out.cpp
    shadps4/core/libraries/kernel/equeue.cpp ${AVPLAYER})
if (SACREDFIRE_AVPLAYER)
    target_compile_definitions(bbgpu PRIVATE BB_AVPLAYER=1)
endif()
add_dependencies(bbgpu host_shaders)
# In-game settings menu: Dear ImGui (third_party/imgui, MIT) with its Vulkan backend, and an
# embedded Cyrillic font (third_party/fonts).
target_sources(bbgpu PRIVATE third_party/imgui/imgui.cpp third_party/imgui/imgui_draw.cpp
    third_party/imgui/imgui_tables.cpp third_party/imgui/imgui_widgets.cpp
    third_party/imgui/backends/imgui_impl_vulkan.cpp)
if (WIN32)
    # The Direct3D 11 engine's menu (shim/bbport_d3d11.cpp).
    target_sources(bbgpu PRIVATE third_party/imgui/backends/imgui_impl_dx11.cpp)
endif()
target_include_directories(bbgpu PRIVATE third_party/imgui third_party/imgui/backends)
# Dear ImGui stays private to libbbgpu.so. The library is linked into bb-probe, so its exports are
# in the global symbol scope; a Vulkan layer carrying its own Dear ImGui without -Bsymbolic
# (vkShade 0.1) had its ImGui_ImplVulkan_Init bound to this copy, which called the Vulkan loader
# with the layer's down-chain physical device handle ("Invalid physicalDevice", abort).
set_source_files_properties(third_party/imgui/imgui.cpp third_party/imgui/imgui_draw.cpp
    third_party/imgui/imgui_tables.cpp third_party/imgui/imgui_widgets.cpp
    third_party/imgui/backends/imgui_impl_vulkan.cpp PROPERTIES
    COMPILE_OPTIONS "-fvisibility=hidden;-fvisibility-inlines-hidden")
target_compile_definitions(bbgpu PRIVATE IMGUI_IMPL_VULKAN_NO_PROTOTYPES
    BB_FONT_PATH="${CMAKE_CURRENT_SOURCE_DIR}/third_party/fonts/DejaVuSans.ttf")
set_source_files_properties(shim/bbport_overlay.cpp PROPERTIES
    OBJECT_DEPENDS "${CMAKE_CURRENT_SOURCE_DIR}/third_party/fonts/DejaVuSans.ttf")
target_include_directories(bbgpu PRIVATE shim shadps4 ${SHADER_INCLUDE} third_party/gcn/include third_party/half/include)
target_compile_definitions(bbgpu PRIVATE BOOST_ASIO_STANDALONE NDEBUG)
target_compile_options(bbgpu PRIVATE -Wno-deprecated-declarations -Wno-missing-field-initializers)
# Loaded with bb-probe at startup (DT_NEEDED, never dlopen): thread_local access without a
# TLS descriptor call (_dl_tlsdesc_return was ~2% of the draw recording thread).
target_compile_options(bbgpu PRIVATE -ftls-model=initial-exec)
# Runtime symbols (runtime_memory_*, runtime_process_*) resolve against bb-probe.
if (NOT WIN32)
    target_link_options(bbgpu PRIVATE -Wl,--allow-shlib-undefined)
endif()
target_link_libraries(bbgpu PRIVATE ffx-vulkan::portable ffx-vulkan::fsr4-v07-vulkan)
target_link_libraries(bbgpu PUBLIC Vulkan::Headers fmt::fmt Boost::headers magic_enum::magic_enum
    tsl::robin_map GPUOpen::VulkanMemoryAllocator PkgConfig::XXHASH PkgConfig::SDL3 ${BB_FFMPEG} PkgConfig::OPUS miniz::miniz Zydis::Zydis sirit)
if (WIN32)
    # Guest code is entered with the System V ABI; NOMINMAX/WIN32_LEAN_AND_MEAN keep
    # <windows.h> out of the way of std::min/max and the Vulkan/SDL headers.
    target_compile_definitions(bbgpu PUBLIC NOMINMAX WIN32_LEAN_AND_MEAN)
    target_compile_options(bbgpu PRIVATE -include ${CMAKE_CURRENT_SOURCE_DIR}/shim/bb_win_compat.h)
    target_include_directories(bbgpu PRIVATE third_party/xbyak)
    target_link_libraries(bbgpu PUBLIC Vulkan::Vulkan ws2_32 bcrypt ntdll synchronization winmm)
else()
    target_link_libraries(bbgpu PUBLIC PkgConfig::X11)
endif()

# bbport (Windows): bbgpu is a static library there, so the loader and the HLE runtime are
# linked here, where CMake knows its dependencies (build.sh builds them with ninja).
# SacredFire: the game executable is sacredfire.exe (out/sacredfire on Linux).
if (WIN32)
    enable_language(RC)
    # The resource scripts embed these files; CMake does not scan .rc includes, so without this
    # a changed icon or manifest kept the old one in the executables.
    set(BB_WIN_RES ${CMAKE_CURRENT_SOURCE_DIR}/../packaging/windows)
    set_source_files_properties(${BB_WIN_RES}/sacredfire.rc PROPERTIES
        OBJECT_DEPENDS "${BB_WIN_RES}/icons/ctr.ico;${BB_WIN_RES}/sacredfire.manifest")
    set_source_files_properties(${BB_WIN_RES}/launcher.rc PROPERTIES
        OBJECT_DEPENDS "${BB_WIN_RES}/icons/ctr.ico;${BB_WIN_RES}/launcher.manifest")
    file(GLOB BB_RUNTIME CONFIGURE_DEPENDS ../src/runtime*.c)
    file(GLOB BB_ATRAC9 CONFIGURE_DEPENDS ../third_party/LibAtrac9/C/src/*.c)
    add_library(atrac9 STATIC ${BB_ATRAC9})
    target_compile_options(atrac9 PRIVATE -w)
    set_target_properties(atrac9 PROPERTIES C_STANDARD 99 INTERPROCEDURAL_OPTIMIZATION OFF)
    add_executable(sacredfire ../src/probe.c ${BB_RUNTIME} ../src/compat_win.c ../src/cpu_check.c ../src/vulkan_smoke.c
        ../src/isa_rewrite.c ../src/isa_emulate.c
        ../packaging/windows/sacredfire.rc)
    if (NOT SACREDFIRE_RELEASE)
        execute_process(COMMAND python3 ${CMAKE_CURRENT_SOURCE_DIR}/../tools/build_version.py
            OUTPUT_VARIABLE SACREDFIRE_RELEASE OUTPUT_STRIP_TRAILING_WHITESPACE COMMAND_ERROR_IS_FATAL ANY)
    endif()
    target_compile_definitions(sacredfire PRIVATE SACREDFIRE_RELEASE="${SACREDFIRE_RELEASE}")
    # Compile the fleet mixer alone with its variant flag. The PCM is embedded
    # in a COFF object and is never needed on disk at runtime.
    set(OCTR_SOUND_DIR "${CMAKE_CURRENT_SOURCE_DIR}/../src")
    # The sounds (bank.pcm) are not in the repository: without them bank.S is silence.
    file(GLOB OCTR_SOUND_PCM "${OCTR_SOUND_DIR}/bank.pcm" "${OCTR_SOUND_DIR}/portal.pcm")
    add_custom_command(OUTPUT "${CMAKE_CURRENT_BINARY_DIR}/octr-bank.obj"
        COMMAND "${CMAKE_C_COMPILER}" -c bank.S -o "${CMAKE_CURRENT_BINARY_DIR}/octr-bank.obj"
        WORKING_DIRECTORY "${OCTR_SOUND_DIR}"
        DEPENDS "${OCTR_SOUND_DIR}/bank.S" ${OCTR_SOUND_PCM}
        VERBATIM)
    set_source_files_properties(../src/blower.c PROPERTIES COMPILE_DEFINITIONS FLEET
        COMPILE_OPTIONS "$<$<C_COMPILER_ID:Clang>:-Wno-string-concatenation>")
    target_sources(sacredfire PRIVATE ../src/blower.c "${CMAKE_CURRENT_BINARY_DIR}/octr-bank.obj")
    # The key of the port's encrypted content (src/runtime_content_crypt.c): 64 hex digits in a file kept out of
    # the repository (SACREDFIRE_CONTENT_KEY_FILE, else $OCTR_CONTENT_KEY_FILE, else octr-content.key beside the
    # checkout). In the exe as two halves, the key XOR a mask made at each configure, and the mask. Without
    # it the build runs as before and refuses the encrypted content files.
    set(SACREDFIRE_CONTENT_KEY_FILE "" CACHE FILEPATH "Key of the port's encrypted content (kept out of git)")
    set(BB_CONTENT_KEY_FILE "${SACREDFIRE_CONTENT_KEY_FILE}")
    if (NOT BB_CONTENT_KEY_FILE AND DEFINED ENV{OCTR_CONTENT_KEY_FILE})
        set(BB_CONTENT_KEY_FILE "$ENV{OCTR_CONTENT_KEY_FILE}")
    endif()
    if (NOT BB_CONTENT_KEY_FILE AND EXISTS "${CMAKE_CURRENT_SOURCE_DIR}/../../octr-content.key")
        set(BB_CONTENT_KEY_FILE "${CMAKE_CURRENT_SOURCE_DIR}/../../octr-content.key")
    endif()
    if (BB_CONTENT_KEY_FILE AND EXISTS "${BB_CONTENT_KEY_FILE}")
        file(READ "${BB_CONTENT_KEY_FILE}" BB_CONTENT_KEY)
        string(STRIP "${BB_CONTENT_KEY}" BB_CONTENT_KEY)
        if (NOT BB_CONTENT_KEY MATCHES "^[0-9a-fA-F]+$")
            message(FATAL_ERROR "The content key file holds no hex key")
        endif()
        string(LENGTH "${BB_CONTENT_KEY}" BB_CONTENT_KEY_LENGTH)
        if (NOT BB_CONTENT_KEY_LENGTH EQUAL 64)
            message(FATAL_ERROR "The content key must be 64 hex digits")
        endif()
        string(RANDOM LENGTH 64 ALPHABET 0123456789abcdef BB_CONTENT_MASK)
        set(BB_KEY_A "")
        set(BB_KEY_B "")
        foreach (i RANGE 0 31)
            math(EXPR at "${i} * 2")
            string(SUBSTRING "${BB_CONTENT_KEY}" ${at} 2 k)
            string(SUBSTRING "${BB_CONTENT_MASK}" ${at} 2 m)
            math(EXPR a "0x${k} ^ 0x${m}" OUTPUT_FORMAT HEXADECIMAL)
            string(APPEND BB_KEY_A "${a},")
            string(APPEND BB_KEY_B "0x${m},")
        endforeach()
        file(WRITE "${CMAKE_BINARY_DIR}/content-key/content_key.h"
            "/* generated by gpu/CMakeLists.txt: do not commit */\n"
            "static const unsigned char content_key_a[32] = {${BB_KEY_A}};\n"
            "static const unsigned char content_key_b[32] = {${BB_KEY_B}};\n")
        target_include_directories(sacredfire PRIVATE "${CMAKE_BINARY_DIR}/content-key")
        target_compile_definitions(sacredfire PRIVATE OCTR_CONTENT_KEY=1)
        set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS "${BB_CONTENT_KEY_FILE}")
        message(STATUS "Content key: from ${BB_CONTENT_KEY_FILE}")
    else()
        file(REMOVE "${CMAKE_BINARY_DIR}/content-key/content_key.h")
        message(STATUS "Content key: none (encrypted content files will not open)")
    endif()
    set_target_properties(sacredfire PROPERTIES C_STANDARD 11 C_EXTENSIONS OFF)
    # isa_emulate runs inside guest code: no XMM/YMM.
    set_source_files_properties(../src/isa_emulate.c PROPERTIES COMPILE_OPTIONS "-mgeneral-regs-only")
    # Newer clang (MSYS2) warns about write-only counters kept for diagnostics.
    target_compile_options(sacredfire PRIVATE $<$<COMPILE_LANGUAGE:C>:-Wall -Wextra -Werror
        -Wno-unknown-warning-option -Wno-unused-but-set-global>)
    target_include_directories(sacredfire PRIVATE .. ../src)
    # liblzma (MSYS2 mingw-w64-clang-x86_64-xz), static: the archive decoder (src/runtime_lzma.c)
    find_library(BB_LIBLZMA NAMES liblzma.a REQUIRED)
    target_link_libraries(sacredfire PRIVATE bbgpu atrac9 ${BB_LIBLZMA} onecore bcrypt ws2_32 d3d11 dxgi d3dcompiler -pthread)
    # The PS4 range (64 GiB - 1 TiB) must stay free: no high-entropy ASLR for heaps and stacks.
    # The guest main thread runs on the process stack: 16 MiB, committed (no stack probes).
    target_link_options(sacredfire PRIVATE -Wl,--disable-high-entropy-va "SHELL:-Xlinker --stack -Xlinker 16777216,16777216")
    add_executable(bb-gpu-capabilities ../tools/gpu_capabilities.c)
    target_link_libraries(bb-gpu-capabilities PRIVATE Vulkan::Vulkan PkgConfig::SDL3)
    # The launcher (CTR-NitroFueled-PC.exe, launcher/windows): Dear ImGui on Win32 + Direct3D 11,
    # linked statically, so the .exe next to run.py needs no DLL from bin\.
    add_subdirectory(../launcher launcher)
    # The updater: versions, the release answer, protected files and a rolled-back install.
    add_executable(port-update-test EXCLUDE_FROM_ALL ../tests/test_port_update.cpp ../launcher/windows/port_update.cpp)
    target_compile_options(port-update-test PRIVATE -UNDEBUG -Wall -Wextra)
    target_include_directories(port-update-test PRIVATE ../launcher/windows)
    target_compile_definitions(port-update-test PRIVATE UNICODE _UNICODE)
    target_link_options(port-update-test PRIVATE -static)
    target_link_libraries(port-update-test PRIVATE winhttp bcrypt)
    # Bringing the settings from another installation: the list, finding one, what is copied.
    add_executable(settings-import-test EXCLUDE_FROM_ALL ../tests/test_settings_import.cpp
        ../launcher/windows/settings_import.cpp)
    target_compile_options(settings-import-test PRIVATE -UNDEBUG -Wall -Wextra -Werror)
    target_include_directories(settings-import-test PRIVATE ../launcher/windows)
    target_compile_definitions(settings-import-test PRIVATE UNICODE _UNICODE)
    target_link_options(settings-import-test PRIVATE -static)
    # Discord presence and invites against a fake Discord pipe; never touches the real one.
    add_executable(discord-presence-test EXCLUDE_FROM_ALL ../tests/test_discord_presence.cpp
        ../launcher/windows/discord_presence.cpp)
    target_compile_options(discord-presence-test PRIVATE -UNDEBUG -Wall -Wextra -Werror)
    target_include_directories(discord-presence-test PRIVATE ../launcher/windows)
    target_link_options(discord-presence-test PRIVATE -static)
    # The Discord account authorization's loopback redirect, with a scripted browser.
    add_executable(discord-link-test EXCLUDE_FROM_ALL ../tests/test_discord_link.cpp ../launcher/windows/discord_link.cpp)
    target_compile_options(discord-link-test PRIVATE -UNDEBUG -Wall -Wextra -Werror)
    target_include_directories(discord-link-test PRIVATE ../launcher/windows)
    target_link_options(discord-link-test PRIVATE -static)
    target_link_libraries(discord-link-test PRIVATE ws2_32 bcrypt shell32)
    # The launcher's NAT type test: reply parsing and classification.
    add_executable(nat-check-test EXCLUDE_FROM_ALL ../tests/test_nat_check.cpp ../launcher/windows/nat_check.cpp)
    target_compile_options(nat-check-test PRIVATE -UNDEBUG -Wall -Wextra -Werror)
    target_include_directories(nat-check-test PRIVATE ../launcher/windows)
    target_link_options(nat-check-test PRIVATE -static)
    target_link_libraries(nat-check-test PRIVATE ws2_32 bcrypt)
endif()

# Explicit test targets; neither launches the game nor needs a Vulkan device.
add_executable(flip-timing-test EXCLUDE_FROM_ALL ../tests/test_flip_timing.cpp)
target_compile_options(flip-timing-test PRIVATE -UNDEBUG -Wall -Wextra -Werror)
target_include_directories(flip-timing-test PRIVATE ..)
add_executable(motion-history-test EXCLUDE_FROM_ALL ../tests/test_motion_history.cpp)
if (NOT WIN32)
    add_executable(native-texture-batch-test EXCLUDE_FROM_ALL
        ../tests/test_native_texture_batch.cpp ../tests/test_gpu_runtime_stubs.cpp)
    target_include_directories(native-texture-batch-test PRIVATE shim shadps4 third_party/gcn/include)
    target_compile_options(native-texture-batch-test PRIVATE -UNDEBUG -fPIC)
    set_source_files_properties(../tests/test_native_texture_batch.cpp PROPERTIES
        COMPILE_OPTIONS "-fvisibility=hidden;-fvisibility-inlines-hidden")
    target_link_libraries(native-texture-batch-test PRIVATE bbgpu)
    add_executable(native-live-graphics-test EXCLUDE_FROM_ALL
        ../tests/test_native_live_graphics.cpp ../tests/test_gpu_runtime_stubs.cpp)
    target_include_directories(native-live-graphics-test PRIVATE shim shadps4 third_party/gcn/include)
    target_compile_options(native-live-graphics-test PRIVATE -UNDEBUG -fPIC)
    set_source_files_properties(../tests/test_native_live_graphics.cpp PROPERTIES
        COMPILE_OPTIONS "-fvisibility=hidden;-fvisibility-inlines-hidden")
    target_link_libraries(native-live-graphics-test PRIVATE bbgpu)
    set(BLUR_TEST_VERTEX ${CMAKE_CURRENT_BINARY_DIR}/motion-blur-test.vert.spv)
    add_custom_command(OUTPUT ${BLUR_TEST_VERTEX}
        COMMAND ${GLSLANG_COMPILER} --target-env vulkan1.3 -V
                ${CMAKE_CURRENT_SOURCE_DIR}/../tests/test_motion_blur.vert -o ${BLUR_TEST_VERTEX}
        DEPENDS ../tests/test_motion_blur.vert VERBATIM)
    add_custom_target(motion-blur-test-shader DEPENDS ${BLUR_TEST_VERTEX})
    add_dependencies(native-live-graphics-test motion-blur-test-shader)
    target_compile_definitions(native-live-graphics-test PRIVATE BLUR_TEST_VERTEX="${BLUR_TEST_VERTEX}")
    add_executable(native-shader-async-test EXCLUDE_FROM_ALL
        ../tests/test_native_shader_async.cpp ../tests/test_gpu_runtime_stubs.cpp)
    target_include_directories(native-shader-async-test PRIVATE shim shadps4 third_party/gcn/include)
    target_compile_options(native-shader-async-test PRIVATE -UNDEBUG -fPIC)
    set_source_files_properties(../tests/test_native_shader_async.cpp PROPERTIES
        COMPILE_OPTIONS "-fvisibility=hidden;-fvisibility-inlines-hidden")
    target_link_libraries(native-shader-async-test PRIVATE bbgpu)
    add_executable(pipeline-cache-io-test EXCLUDE_FROM_ALL
        ../tests/test_pipeline_cache_io.cpp ../tests/test_gpu_runtime_stubs.cpp)
    target_include_directories(pipeline-cache-io-test PRIVATE shim shadps4 third_party/gcn/include)
    target_compile_options(pipeline-cache-io-test PRIVATE -UNDEBUG -fPIC)
    set_source_files_properties(../tests/test_pipeline_cache_io.cpp PROPERTIES
        COMPILE_OPTIONS "-fvisibility=hidden;-fvisibility-inlines-hidden")
    target_link_libraries(pipeline-cache-io-test PRIVATE bbgpu)
endif()
target_compile_options(motion-history-test PRIVATE -UNDEBUG -Wall -Wextra -Werror)
target_include_directories(motion-history-test PRIVATE ..)
add_executable(motion-shader-test EXCLUDE_FROM_ALL ../tests/test_motion_shaders.cpp ../tests/test_gpu_runtime_stubs.cpp)
target_include_directories(motion-shader-test PRIVATE shim shadps4 third_party/gcn/include)
target_link_libraries(motion-shader-test PRIVATE bbgpu)
add_executable(ui-composition-test EXCLUDE_FROM_ALL ../tests/test_ui_composition.cpp)
target_compile_options(ui-composition-test PRIVATE -UNDEBUG -Wall -Wextra -Werror)
target_include_directories(ui-composition-test PRIVATE ..)
add_executable(settings-test EXCLUDE_FROM_ALL ../tests/test_settings.cpp shim/bbport_settings.cpp shim/bbport_menu_es.cpp
               shim/bbport_menu_more.cpp)
target_compile_options(settings-test PRIVATE -UNDEBUG -Wall -Wextra -Werror)
target_include_directories(settings-test PRIVATE .. shim)
add_executable(aspect-settings-test EXCLUDE_FROM_ALL ../tests/test_aspect_settings.cpp
    shim/bbport_settings.cpp shim/bbport_menu_es.cpp)
target_compile_options(aspect-settings-test PRIVATE -UNDEBUG -Wall -Wextra -Werror)
target_include_directories(aspect-settings-test PRIVATE .. shim)

add_executable(scene-resolution-test EXCLUDE_FROM_ALL ../tests/test_scene_resolution.cpp ../tests/test_gpu_runtime_stubs.cpp)
target_include_directories(scene-resolution-test PRIVATE shim shadps4 third_party/gcn/include)
# The test's Vulkan-Hpp inline methods have a different set of platform extensions
# from vk_platform.cpp. Keep them local and use an explicit dispatcher in the test.
target_compile_options(scene-resolution-test PRIVATE -UNDEBUG -fPIC)
set_source_files_properties(../tests/test_scene_resolution.cpp PROPERTIES
    COMPILE_OPTIONS "-fvisibility=hidden;-fvisibility-inlines-hidden")
target_link_libraries(scene-resolution-test PRIVATE bbgpu)
add_executable(taa-shader-test EXCLUDE_FROM_ALL ../tests/test_taa_shader.cpp ../tests/test_gpu_runtime_stubs.cpp)
target_include_directories(taa-shader-test PRIVATE shim shadps4 ${SHADER_INCLUDE} third_party/gcn/include)
target_compile_options(taa-shader-test PRIVATE -UNDEBUG -fPIC)
set_source_files_properties(../tests/test_taa_shader.cpp PROPERTIES
    COMPILE_OPTIONS "-fvisibility=hidden;-fvisibility-inlines-hidden")
target_link_libraries(taa-shader-test PRIVATE bbgpu)
add_dependencies(taa-shader-test host_shaders)

add_executable(camera-motion-test EXCLUDE_FROM_ALL ../tests/test_camera_motion.cpp ../tests/test_gpu_runtime_stubs.cpp)
target_include_directories(camera-motion-test PRIVATE shim shadps4 ${SHADER_INCLUDE} third_party/gcn/include)
target_compile_options(camera-motion-test PRIVATE -UNDEBUG -fPIC)
target_link_libraries(camera-motion-test PRIVATE bbgpu)
add_dependencies(camera-motion-test host_shaders)

# Low latency on a real GPU, with the engine's device, presenter and swapchain in a small window.
add_executable(low-latency-test EXCLUDE_FROM_ALL ../tests/test_low_latency.cpp ../tests/test_gpu_runtime_stubs.cpp
               ../tests/test_gpu_runtime_zero.c)
target_include_directories(low-latency-test PRIVATE shim shadps4 third_party/gcn/include)
target_compile_options(low-latency-test PRIVATE -UNDEBUG)
target_link_libraries(low-latency-test PRIVATE bbgpu)
if (WIN32)
    target_link_libraries(low-latency-test PRIVATE onecore bcrypt ws2_32 d3d11 dxgi d3dcompiler -pthread)
endif()

# bbport: FSR 4 benchmark outside the game (tools/fsr4_bench.cpp): ninja -C out/gpu fsr4-bench.
add_executable(upscaler-support-test EXCLUDE_FROM_ALL ../tests/test_upscaler_support.cpp
    shim/bbport_settings.cpp)
target_include_directories(upscaler-support-test PRIVATE shim)
target_compile_options(upscaler-support-test PRIVATE -UNDEBUG)

add_executable(fsr4-bench EXCLUDE_FROM_ALL tools/fsr4_bench.cpp
    shadps4/video_core/renderer_vulkan/fsr411/fsr411.cpp)
target_include_directories(fsr4-bench PRIVATE shadps4/video_core/renderer_vulkan/fsr411)
target_link_libraries(fsr4-bench PRIVATE ffx-vulkan::fsr4-v07-vulkan ffx-vulkan::fsr4-v07-assets Vulkan::Vulkan)
