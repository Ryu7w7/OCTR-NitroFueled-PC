#!/usr/bin/env bash
set -euo pipefail
cd -- "$(dirname -- "$0")"
if [[ ${1:-} == --software ]]; then
    shift
    if [[ -z ${VK_DRIVER_FILES:-} ]]; then
        for candidate in /run/opengl-driver/share/vulkan/icd.d/lvp_icd*.json /usr/share/vulkan/icd.d/lvp_icd*.json; do
            if [[ -f $candidate ]]; then export VK_DRIVER_FILES=$candidate; break; fi
        done
    fi
    if [[ -z ${VK_DRIVER_FILES:-} ]]; then echo 'Lavapipe not found; set VK_DRIVER_FILES.' >&2; exit 1; fi
    export VK_LOADER_LAYERS_DISABLE='~implicit~'
fi
# BB_PREBUILT=1 (packaged builds, the AppImage): out/sacredfire (the game executable) and its GPU library are installed
# next to this script; nothing is built and no nix-shell is needed.
# BB_DATA_DIR: writable directory for the generated files (out/), saves (user/) and bbport.ini;
# by default this directory.
data=${BB_DATA_DIR:-.}
out=$data/out
mkdir -p "$out"
export BB_CONFIG=${BB_CONFIG:-$data/bbport.ini}
# The port's new tracks (scripts/track_content.py): a content/ folder in the data directory (the
# AppImage's own files are read-only: ~/.local/share/sacredfire/content), else the one beside scripts/.
if [[ -z ${BB_CONTENT_DIR:-} ]] && mkdir -p "$data/content"; then export BB_CONTENT_DIR=$(cd "$data/content" && pwd); fi
export BB_WINDOW_ICON=${BB_WINDOW_ICON:-$PWD/launcher/io.github.sacredfire.Launcher.png}
# the game's title font for the room's members by team (run.py does the same)
export BB_TEAM_FONT=${BB_TEAM_FONT:-$PWD/art/ctr-title.ttf}
if [[ -z ${BB_PREBUILT:-} && -z ${BB_IN_NIX_SHELL:-} ]] && ! { command -v pkg-config >/dev/null && pkg-config --exists vulkan sdl3; } && command -v nix-shell >/dev/null; then
    args=''; if (( $# )); then args=$(printf '%q ' "$@"); fi
    exec env BB_IN_NIX_SHELL=1 nix-shell shell.nix --run "bash run.sh $args"
fi
if [[ -z ${PYTHON:-} ]]; then
    PYTHON=$(command -v python3 || true)
    if [[ -z $PYTHON ]]; then
        for candidate in /nix/store/*-python3-*/bin/python3; do
            if [[ -x $candidate ]]; then PYTHON=$candidate; break; fi
        done
    fi
fi
if [[ -z ${PYTHON:-} ]]; then echo 'Install Python 3 or set PYTHON.' >&2; exit 1; fi
# The supervisor retains the lock across launches and in-game restarts; no flock executable needed.
if ! "$PYTHON" scripts/launch_lock.py --check "$data"; then
    exec "$PYTHON" scripts/launch_lock.py --run "$data" "$BASH" "$PWD/run.sh" "$@"
fi
# BB_SAVE_LOG=1: this run's output goes to the data directory.
if [[ ${BB_SAVE_LOG:-} == 1 ]]; then
    logs=$data/logs
    mkdir -p "$logs"
    printf -v stamp '%(%Y%m%d_%H%M%S)T' -1
    if [[ ${BB_FRAME_STATS:-} == 1 ]]; then
        export BB_FRAME_LOG=${BB_FRAME_LOG:-$logs/$stamp.frames.csv}
        export BB_READBACK_LOG=${BB_READBACK_LOG:-$logs/$stamp.readbacks.csv}
    fi
    echo "Log: $logs/$stamp.log"
    exec {log_fd}>"$logs/$stamp.log"
    # Allocate a descriptor instead of overwriting the inherited launch lock.
    exec > >(while IFS= read -r line || [[ -n $line ]]; do
        case $line in
            'Guest write check:'*) [[ ${BB_GUEST_WRITE_TRACE:-0} == 1 ]] || continue ;;
            'Perf: frames '*) [[ ${BB_PERF_LOG:-0} == 1 ]] || continue ;;
            'Presenter: per second:'*) [[ ${BB_PRESENTER_TRACE:-0} == 1 ]] || continue ;;
            'Graphics tab: show '*|'Graphics tab: hide '*) [[ ${BB_GRAPHICS_TAB_TRACE:-0} == 1 ]] || continue ;;
        esac
        printf '%s\n' "$line"
        printf '%s\n' "$line" >&"$log_fd"
    done) 2>&1
fi
# Timings go to stderr so command-substitution protocols remain unchanged.
startup_python() {
    if [[ ${BB_STARTUP_TIMING:-0} == 1 ]]; then
        local TIMEFORMAT="Startup: ${1##*/} %3R s"
        time "$PYTHON" "$@"
    else
        "$PYTHON" "$@"
    fi
}
# Configure the private online server before patches.py selects the game's key patch.
online_env=$(mktemp "$out/online-env.XXXXXX")
if ! startup_python scripts/online_config.py --config "$BB_CONFIG" --data "$data" --env-file "$online_env"; then
    rm -f "$online_env"
    exit 1
fi
while IFS= read -r -d '' setting; do export "$setting"; done < "$online_env"
rm -f "$online_env"
if [[ ${BB_ONLINE:-0} == 1 ]]; then
    export BB_SESSIONS_DIR=${BB_SESSIONS_DIR:-$data/sessions}
    mkdir -p "$BB_SESSIONS_DIR"
fi
# BB_GAME_DIR: the game's folder (eboot.bin, sce_module, ...); default: orig/CUSA13795, SacredFire's
# read-only link tree of the merged CTR dump (update 1.21 over the base game).
game=${BB_GAME_DIR:-orig/CUSA13795}
if [[ ! -f $game/eboot.bin ]]; then echo "No eboot.bin in $game (set BB_GAME_DIR)." >&2; exit 1; fi
source_game=$game   # the game's own files, before any mod (scripts/online_content.py)
# The game check (scripts/game_check.py) compares the executable image with the supported one
# (Crash Team Racing Nitro-Fueled CUSA13795 1.21) and names the profile the runtime reads.
profile=$(startup_python scripts/game_check.py "$game") || { echo "$profile" >&2; exit 2; }
export BB_GAME_PROFILE=${profile:-ctr}
# The edition's title ID and version (the EU edition has its own patches); the USA 1.21 update when
# param.sfo cannot be read, as run.py.
read -r title_id app_version < <(startup_python scripts/game_check.py --info "$game") || true
title_id=${title_id:-CUSA13795} app_version=${app_version:-01.21}
echo "Game profile: $BB_GAME_PROFILE ($title_id $app_version)"
# The game executable (built here in a checkout): mod packages ask it what it supports.
if [[ -n ${BB_PREBUILT:-} ]]; then
    probe=${BB_PROBE:-bin/sacredfire}
    version=$(cat VERSION 2>/dev/null || cat "$(dirname -- "$probe")/VERSION" 2>/dev/null || true)
else
    bash build.sh
    probe=${BB_PROBE:-out/sacredfire}  # BB_PROBE: a wrapper (gdb) around it
    version=$(cat out/VERSION 2>/dev/null || true)
fi
# The game's login says this port's version (src/runtime_http.c, the server's client_gate.go).
v=${version#v}; export BB_OCTR_VERSION=${v%%-*}
# This PC's anonymous fingerprint (a ban covers the PC, not only the nickname), as run.py.
BB_MACHINE_ID=$("$PYTHON" scripts/machine_id.py 2>/dev/null || true); export BB_MACHINE_ID
# The port's new tracks come from the server, not in the download (scripts/track_content.py, as in
# run.py): what is missing or changed, before anything reads the content folder.
# They are part of the game: without all of them, whole, it does not start (track_content.py says why).
startup_python scripts/track_content.py --sync --settings "$BB_CONFIG" || exit 1
# Mod packages (the launcher's Mods page: .pak, .zip and folders in the data folder's mods/,
# switched in patches.json), as run.py: scripts/mod_packages.py prepares a separate mod session
# (its own bbport.ini, saves and patches, the mods' files redirected by the engine, never a game
# copy) and its saves go back to the mod profile after a normal exit. Its library's patch file
# goes to the data folder's patches/ (the package's is read-only). An in-game restart runs this
# script again inside the game's process with the session's environment: it keeps the session,
# and this first run finishes it.
export BB_MOD_LIBRARY_DIR=${BB_MOD_LIBRARY_DIR:-$data/patches}
mod_session_owner=0
if [[ -z ${BB_MOD_SESSION:-} ]]; then
    mod_env=$(mktemp "$out/mod-env.XXXXXX")
    if ! startup_python scripts/mod_launch.py prepare --data "$data" --game "$game" --config "$BB_CONFIG" --env-file "$mod_env"; then
        rm -f "$mod_env"
        exit 1
    fi
    while IFS= read -r -d '' setting; do
        case $setting in
            @game=*) game=${setting#@game=} ;;
            -*) unset "${setting#-}" ;;
            *) export "$setting" ;;
        esac
    done < "$mod_env"
    rm -f "$mod_env"
    if [[ -n ${BB_MOD_SESSION:-} ]]; then mod_session_owner=1; fi
fi
original_game=$game
# A drive without links (exFAT/FAT32, a Steam Deck's SD card): mods.py writes the file map's settings to
# $map_env instead of making a view, as run.py does (scripts/mods.py file_map_view).
map_env="$out/mods-map.env"
rm -f "$map_env"
game=$(startup_python scripts/mods.py "$game" --out "$out" \
    --mods-dir "${BB_MODS_DIR:-$data/mods}" --config "${BB_MODS_CONFIG:-$data/mods.json}" \
    --enabled "${BB_MODS_ENABLED:-1}" --env-out "$map_env")
if [[ -f $map_env ]]; then
    while IFS= read -r setting; do
        [[ $setting == BB_MOD_FILE_MAP=* || $setting == BB_MOD_FILE_DIRS=* || $setting == BB_MOD_SOURCE_GAME=* ]] &&
            export "$setting"
    done < "$map_env"
    rm -f "$map_env"
fi
# The Options menu's Graphics tab, the main menu's Quit Game and the new tracks' lists
# (scripts/graphics_tab.py, as in run.py): an extra archive the runtime serves as
# archives/update3.pak, or after a mod's own update archives (BB_GRAPHICS_TAB_SLOT: update4.pak...),
# made from the mods' view so a track mod keeps its tracks and gets the port's. USA/EU 1.21.
unset BB_GRAPHICS_TAB_ARCHIVE BB_GRAPHICS_TAB_SLOT
if [[ ( $title_id == CUSA13795 || $title_id == CUSA14876 ) && $app_version == 01.21 ]]; then
    while IFS= read -r line; do
        if [[ $line =~ ^archives/(update[0-9]+\.pak)=(.+)$ ]]; then
            export BB_GRAPHICS_TAB_SLOT=${BASH_REMATCH[1]} BB_GRAPHICS_TAB_ARCHIVE=${BASH_REMATCH[2]}
        elif [[ -n $line ]]; then
            echo "$line"
            if [[ $line =~ \(([^ ]+\.pak)\ is\ incomplete ]]; then incomplete_pak=${BASH_REMATCH[1]}; fi
        fi
    done < <(startup_python scripts/graphics_tab.py "$game" --out "$out" --settings "$BB_CONFIG" ||
             echo "Graphics tab: off (scripts/graphics_tab.py stopped)")
fi
# The port's tracks are in that archive: without it the game would start without them (as run.py, 26/11).
if [[ -z ${BB_GRAPHICS_TAB_ARCHIVE:-} ]] && compgen -G "${BB_CONTENT_DIR:-content}/tracks/*/track.json" > /dev/null; then
    if [[ -n ${incomplete_pak:-} ]]; then
        echo "The game's file $incomplete_pak is incomplete: copy or extract the game again." >&2
        echo "El archivo $incomplete_pak del juego está incompleto: vuelve a copiar o extraer el juego." >&2
        exit 1
    fi
    echo "The game could not add its tracks (graphics_tab.py). It does not start without them." >&2
    echo "El juego no pudo añadir sus pistas (graphics_tab.py). No arranca sin ellas." >&2
    exit 1
fi
# As run.py: the tracks' own files served before any mod's of the same name (runtime_file.c; 26/11, a character
# mod's update3.pak hid Neo Bowser City), and the tracks drawn in Ranked rooms only (runtime_online_mode.c
# vote_pick_map; BB_TRACKS_ONLINE=1 everywhere).
unset BB_CONTENT_FILES BB_CONTENT_REQUIRED
while IFS= read -r line; do
    case $line in
        BB_*=*) export "$line" ;;
    esac
done < <(startup_python -c '
import os, sys
sys.path.insert(0, "scripts")
import track_content
files = [(r.as_posix(), str(s)) for r, s in track_content.level_archives()]
files = [f"{r}={s}" for r, s in files if "|" not in r + s]
if files:
    print("BB_CONTENT_FILES=" + "|".join(files))
    print("BB_CONTENT_REQUIRED=1")
try:
    # every room since v0.9.9, as run.py; BB_TRACKS_ONLINE=0 brings back Ranked only
    ranked = [] if os.environ.get("BB_TRACKS_ONLINE", "1") != "0" else \
        sorted({track_content.zone(m) for _folder, m in track_content.packages()})
except (OSError, ValueError, KeyError):
    ranked = []
print("BB_RANKED_ONLY_TRACKS=" + ",".join(ranked))
try:
    # those that older versions do not have: a private room with one of them in it does not start them
    newer = track_content.newer_zones()
except (OSError, ValueError, KeyError):
    newer = []
print("BB_NEWER_TRACKS=" + ",".join(newer))
' || true)
# A private merged view lasts for this launch, including restarts. Cleanup only our own view.
if [[ $game != "$(realpath "$original_game")" ]]; then
    mod_game=$game
    # its links only, never the game's files (scripts/mods.py remove_view)
    trap 'startup_python -c '\''import sys; sys.path.insert(0, "scripts"); import mods; mods.remove_view(sys.argv[1])'\'' "$mod_game"' EXIT
fi
boot=$(startup_python scripts/boot_cache.py "$game" --out "$out") || exit 1
# SacredFire: symbol names for this eboot's host-side imports (shadPS4's aerolib list, fetched once).
# The package ships the list, as on Windows: no download at the first start.
aerolib=()
if [[ -f tools/aerolib.inl ]]; then aerolib=(--aerolib tools/aerolib.inl); fi
startup_python tools/gen_import_names.py --out "$out" --boot-dir "$boot" "${aerolib[@]}"
# Optional DLC from the writable data directory (also used by the launcher).
startup_python scripts/content_profile.py "$game" --out "$out" --sku "${BB_CONTENT_SKU:-full}" \
    --dlc-dir "${BB_DLC_DIR:-$data/dlc}"
# The shader recipe (shaders/recipe.zip): prepared for this GPU at the first start, from the game's
# own shaders, so new tracks and racers do not stop the game to compile them (as run.py).
# BB_SHADER_RECIPE=0 leaves it out; another path uses that recipe.
recipe=${BB_SHADER_RECIPE:-shaders/recipe.zip}
if [[ ${BB_SHADER_RECIPE:-} != 0 && -f $recipe ]]; then
    startup_python scripts/gcn_shaders.py "$game" --out "$out"
    BB_SHADER_RECIPE=$(realpath "$recipe")
    BB_GCN_SHADERS=$(realpath "$out")/gcn_shaders.bin
    export BB_SHADER_RECIPE BB_GCN_SHADERS
else
    unset BB_SHADER_RECIPE BB_GCN_SHADERS
fi
# Every race track in the online playlist, at the same weight, always (as run.py): the game reads
# it through an archive patch. When it cannot be built, the game keeps its own.
unset BB_ARCHIVE_PATCHES BB_PRIVATE_ARCHIVE_PATCHES
startup_python scripts/online_playlist.py "$game" --out "$out"
base_patches=()
if [[ -f $out/online_playlist.bbpatch ]]; then base_patches=(--base "$out/online_playlist.bbpatch"); fi
# Xbox button prompts (bbport.ini button_prompts, scripts/button_prompts.py), as run.py: the fonts'
# button image through archive patches, each keeping the patch before it for the same archive.
while IFS= read -r patch; do
    if [[ -n $patch ]]; then base_patches+=(--base "$patch"); fi
done < <(startup_python scripts/button_prompts.py "$game" --out "$out" --settings "$BB_CONFIG" "${base_patches[@]}")
# ...and the voice chat's loudspeaker character in them: the nickname over a talking racer shows it.
unset BB_VOICE_GLYPH BB_CLAN_BRACKETS
if grep -q '"speaker": true' "$out/button_prompts/stamp.json" 2>/dev/null; then export BB_VOICE_GLYPH=1; fi
# ...and "[" "]" for the clans' tags (with_brackets): "[MC] Ryu7w7", else "(MC) Ryu7w7".
if grep -q '"brackets": true' "$out/button_prompts/stamp.json" 2>/dev/null; then export BB_CLAN_BRACKETS=1; fi
# Then, as run.py (scripts/startup_extras.py): the seasonal title screen, the nickname bottom left
# of the menus online, the CTR TV logo and Pack Tacho's files (its executable patches need them:
# without them a race crashed while loading), each keeping the patches before it.
extras_patches=() extras_fail=
while IFS= read -r line; do
    case $line in
        patch=*) extras_patches+=(--base "${line#patch=}") ;;
        env.*=*) line=${line#env.}; export "${line%%=*}=${line#*=}" ;;
        fail=*) extras_fail=${line#fail=} ;;
        ?*) echo "$line" ;;
    esac
done < <(startup_python scripts/startup_extras.py "$game" --out "$out" --settings "$BB_CONFIG" "${base_patches[@]}")
if [[ -n $extras_fail ]]; then echo "$extras_fail" >&2; exit 3; fi
if (( ${#extras_patches[@]} )); then base_patches=("${extras_patches[@]}"); fi
# The aspect ratio (bbport.ini aspect_ratio, scripts/aspect_ratio.py), as run.py: the
# render path and the patches read its settings, and it adds its archive patches (the playlist's
# kept in them), executable patch and HUD scale.
settings=$BB_CONFIG layout_patches=()
while IFS='=' read -r key value; do
    case $key in
        settings) settings=$value ;;
        patches_dir) if [[ -n $value ]]; then layout_patches=(--patches-dir "$value"); fi ;;
        archive_patches) if [[ -n $value ]]; then export BB_ARCHIVE_PATCHES=$value; fi ;;
        env.*) export "${key#env.}=$value" ;;
    esac
done < <(startup_python scripts/aspect_ratio.py "$game" --out "$out" --boot-dir "$boot" --settings "$BB_CONFIG" \
             --title-id "$title_id" --app-version "$app_version" "${base_patches[@]}")
# A mod session (above): the packages' archive entries over those archive patches, and their
# executable patches checked against each other and the layout, as run.py.
strict_overlap=()
if [[ -n ${BB_MOD_SESSION:-} ]]; then
    if [[ -n ${BB_MOD_ARCHIVE_PLAN:-} ]]; then
        archives=$(startup_python scripts/mod_launch.py overlays --game "$game" --out "$out") || exit 1
        if [[ -n $archives ]]; then export BB_ARCHIVE_PATCHES=$archives; else unset BB_ARCHIVE_PATCHES; fi
    fi
    startup_python scripts/mod_launch.py preflight --game "$game" --config "$BB_CONFIG" --settings "$settings" \
        --layout-patches "${layout_patches[1]:-}" --title-id "$title_id" --app-version "$app_version" || exit 1
    strict_overlap=(--strict-overlap)
fi
# Cup stars for Very Hard, Extreme and Nightmare (scripts/cup_stars.py, src/runtime_cup_stars.c), as run.py:
# three hidden stars in the cup list's file, over the layout's and the mods' copy of it.
if with_stars=$(startup_python scripts/cup_stars.py "$game" --out "$out" \
        --archive-patches "${BB_ARCHIVE_PATCHES:-}"); then
    if [[ -n $with_stars ]]; then export BB_ARCHIVE_PATCHES=$with_stars; fi
else
    echo "Cup stars: not added; the extra difficulties have none" >&2
fi
# Item-box rules (scripts/item_rules.py): the server's, which online_config.py saved, as run.py:
# last, over every systemData.igz copy the game loads (a mod's included). BB_ITEM_RULES_ID tells
# the server at login that they are applied (its client_gate.go).
unset BB_ITEM_RULES_ID
if [[ -n ${BB_ITEM_RULES:-} && -f $BB_ITEM_RULES ]]; then
    if with_rules=$(startup_python scripts/item_rules.py "$game" --apply "$BB_ITEM_RULES" --out "$out" \
            --archive-patches "${BB_ARCHIVE_PATCHES:-}") && [[ $with_rules != "${BB_ARCHIVE_PATCHES:-}" ]]; then
        export BB_ARCHIVE_PATCHES=$with_rules
        [[ -n ${BB_ITEM_RULES_SERVER_ID:-} ]] && export BB_ITEM_RULES_ID=$BB_ITEM_RULES_SERVER_ID
    else
        echo "Item rules: not applied; the game's own odds" >&2
    fi
elif [[ ${BB_ITEM_RULES_SERVER_ID:-} == none ]]; then
    export BB_ITEM_RULES_ID=none
fi
# Prepare local TT references for Private Itemless AI guidance.
unset BB_TT_REFERENCE
if [[ ( $title_id == CUSA13795 || $title_id == CUSA14876 ) && $app_version == 01.21 ]]; then
    if startup_python scripts/tt_reference.py "$game" --out "$out/tt-reference"; then
        export BB_TT_REFERENCE="$out/tt-reference/reference.bin"
    else
        echo "TT reference preparation failed; AI retains native route guidance." >&2
    fi
fi
unset BB_ONLINE_MODE_HOOK BB_SPEED_MODE BB_NSANE_ARCHIVE_PATCHES
if [[ ${BB_ONLINE:-0} == 1 || ${BB_SPEED_SOLO_TEST:-0} == 1 ]]; then
    if [[ ( $title_id == CUSA13795 || $title_id == CUSA14876 ) && $app_version == 01.21 ]]; then
        speed_bases=()
        IFS='|' read -r -a speed_existing <<< "${BB_ARCHIVE_PATCHES:-}"
        for speed_patch in "${speed_existing[@]}"; do
            if [[ -n $speed_patch ]]; then speed_bases+=(--base "$speed_patch"); fi
        done
        if [[ ${BB_ONLINE:-0} == 1 ]]; then
            echo "Online UI: preparing cached assets" >&2
            mode_result=$(startup_python scripts/online_mode.py "$game" --out "$out/online-mode" \
                --elf "$boot/eboot.elf" "${speed_bases[@]}") || exit 1
            while IFS='=' read -r key value; do
                case $key in
                    'Online UI: '*) echo "$key" >&2 ;;
                    archive_patches) IFS='|' read -r -a speed_existing <<< "$value" ;;
                    online_mode_hook) export BB_ONLINE_MODE_HOOK=$value ;;
                    cup_file_map) export BB_MOD_FILE_MAP=$value BB_MOD_SOURCE_GAME=${BB_MOD_SOURCE_GAME:-$game} ;;
                    known_heroes) export BB_KNOWN_HEROES=$value ;;
                esac
            done <<< "$mode_result"
            speed_bases=()
            for speed_patch in "${speed_existing[@]}"; do speed_bases+=(--base "$speed_patch"); done
        fi
        # a damaged game file stops Speed Mode only (speed_mode.py says why): online plays as before
        if ! speed_result=$(startup_python scripts/speed_mode.py "$game" --out "$out/speed-mode" "${speed_bases[@]}"); then
            speed_joined=$(IFS='|'; echo "${speed_existing[*]}")
            speed_result="archive_patches=$speed_joined"
        fi
        while IFS='=' read -r key value; do
            case $key in
                archive_patches) export BB_ARCHIVE_PATCHES=$value ;;
                private_archive_patches) export BB_PRIVATE_ARCHIVE_PATCHES=$value ;;
                nsane_archive_patches) if [[ -n $value ]]; then export BB_NSANE_ARCHIVE_PATCHES=$value; fi ;;
                'ITEMLESS: private overlays prepared for '* ) echo "$key" ;;
            esac
        done <<< "$speed_result"
    fi
fi
# The Sound page's menu music for a game started offline (scripts/tacho_cnk.py offline_map), as run.py: online,
# online_mode.py serves it.
if [[ ${BB_ONLINE:-0} != 1 && ( $title_id == CUSA13795 || $title_id == CUSA14876 ) && $app_version == 01.21 ]]; then
    while IFS= read -r line; do
        case $line in
            BB_MOD_*=*) export "$line" ;;
            ?*) echo "$line" ;;
        esac
    done < <(startup_python -c '
import os, sys
sys.path.insert(0, "scripts")
import mod_file_paths, tacho_cnk
env = dict(os.environ)
try:
    mod_file_paths.configure(env)
    tacho_cnk.offline_map(sys.argv[1], sys.argv[2], env)
    for key in ("BB_MOD_FILE_MAP", "BB_MOD_SOURCE_GAME"):
        print(key + "=" + env[key])
except (OSError, ValueError, KeyError) as error:
    print("Menu music: only the game own one (" + str(error) + ")")
' "$game" "$out")
fi
# The game runs at its own 30 FPS against a 60 Hz vblank unless the 60 FPS patch is on. Patches
# come from patches/CrashTeamRacing.xml (community patches by illusion and TroyWarez, from
# https://github.com/illusionyy/PS-Game-Patch), chosen in the in-game menu (bbport.ini patch_*
# keys) or patches.json; BB_PATCHES_DIR replaces the bundled folder. The player's own XML files go
# in the data folder's patches/ (the launcher's Patches page; the package's folder is read-only).
fps=${BB_FPS:-30}
# Contributor testing against a LOCAL RyuNET checkout or any other private server: the game only
# accepts auth signed by a key it trusts, so a server that is not the production one needs its
# ctr_ps4 key in $data/ryunet_keys/<host>.pub (or BB_AUTH_KEY=<path>). The data folder is shared
# with the packaged game, so the patch is removed again on every run that does not need it.
if [[ ${BB_ONLINE:-0} == 1 ]]; then
    startup_python scripts/online_key_local.py --data "$data" --server "${BB_ONLINE_SERVER:-}" \
        ${BB_AUTH_KEY:+--key "$BB_AUTH_KEY"} || exit 1
else
    startup_python scripts/online_key_local.py --data "$data" --restore
fi
startup_python scripts/patches.py --patches-dir "${BB_PATCHES_DIR:-patches}" --patches-dir "$data/patches" \
    "${layout_patches[@]}" "${strict_overlap[@]}" --patches-config "${BB_PATCHES_CONFIG:-$data/patches.json}" \
    --app-version "$app_version" --title-id "$title_id" --out "$out" --boot-dir "$boot" --settings "$settings"
patch_args=(--patches "$out/patches.bin")
# What this launch plays online with (scripts/online_content.py, as run.py): public matchmaking and
# Ranked take the game's own files and character mods only, private rooms anything.
unset BB_ONLINE_CONTENT
if [[ ${BB_ONLINE:-0} == 1 ]]; then
    content_args=(--game "$source_game" --view "$game" --out "$out" --patches-dir "${BB_PATCHES_DIR:-patches}"
                  --patches-dir "$data/patches" --app-version "$app_version" --title-id "$title_id")
    if [[ -n ${BB_MOD_FILE_MAP:-} ]]; then content_args+=(--file-map "$BB_MOD_FILE_MAP"); fi
    if [[ -n ${BB_MOD_ARCHIVE_PLAN:-} ]]; then content_args+=(--archive-plan "$BB_MOD_ARCHIVE_PLAN"); fi
    if [[ -n ${layout_patches[1]:-} ]]; then content_args+=(--layout-dir "${layout_patches[1]}"); fi
    content=unknown
    while IFS= read -r line; do
        case $line in
            class=*) content=${line#class=} ;;
            ?*) echo "  $line" ;;
        esac
    done < <(startup_python scripts/online_content.py "${content_args[@]}" || true)
    export BB_ONLINE_CONTENT=$content
    echo "Online content: $content"
fi
# bbport.ini render_res / ultrawide (scripts/patches.py render_plan), as run.py: the PS4 Pro path
# above 1080p, the base path for ultrawide; native 4K's larger GPU heap needs more direct memory.
read -r plan_pro plan_heap plan_label < <(startup_python scripts/patches.py --print-plan --settings "$settings") || true
if [[ -n ${plan_pro:-} ]]; then
    export BB_NEO=$plan_pro
    if [[ $plan_heap == 1 && ${BB_DMEM_MB:-0} -lt 7168 ]]; then export BB_DMEM_MB=7168; fi
    echo "Internal resolution: $plan_label"
fi
# Ultrawide: videos and cutscenes at 16:9 with black bars (src/runtime_cinematic.c) unless
# bbport.ini has ultrawide_cinematics=0.
unset BB_CINEMATIC_16X9 BB_CUTSCENE
if [[ ${plan_label:-} == ultrawide* ]] && ! grep -qx 'ultrawide_cinematics=0' "$settings" 2>/dev/null; then
    export BB_CINEMATIC_16X9=1
    BB_CUTSCENE=$(startup_python scripts/patches.py --print-cutscene --out "$out" --boot-dir "$boot" || true)
    export BB_CUTSCENE
fi
# Ultrawide: the title and customization screens with a 16:9 field of view, so their backdrop
# fills the width (src/runtime_frontend.c), unless bbport.ini has ultrawide_frontend=0.
unset BB_FRONTEND_FOV
if [[ ${plan_label:-} == ultrawide* ]] && ! grep -qx 'ultrawide_frontend=0' "$settings" 2>/dev/null; then
    BB_FRONTEND_FOV=$(startup_python scripts/patches.py --print-frontend --out "$out" --boot-dir "$boot" || true)
    export BB_FRONTEND_FOV
fi
# BB_NEO=1: PS4 Pro mode (sceKernelIsNeoMode, 7-CPU mode, 5568 MiB direct memory); the game then
# picks its Pro rendering path. Off by default: the Steam Deck is closer to a base PS4.
export BB_NEO=${BB_NEO:-0}
echo "PS4 Pro mode: ${BB_NEO} (BB_NEO=1 turns it on)"
# The on-disk shader/pipeline cache (user/cache/CUSA13795) is kept across launches: the GPU
# library preloads every pipeline from earlier sessions at start, so areas seen before no longer
# compile shaders mid-race. BB_CLEAR_SHADER_CACHE=1 (launcher: "Clear the shader cache at start")
# deletes it first; the fur breakage that once forced a clear per launch is fixed
# (docs/sacredfire/06-fur.md: geometry specialization and preload fetch shader).
if [[ ${BB_CLEAR_SHADER_CACHE:-0} == 1 ]]; then
    rm -rf "${BB_USER_DIR:-$data/user}/cache/$title_id"
    echo "Shader cache: cleared for this launch (BB_CLEAR_SHADER_CACHE=1)"
fi
# With the 60 FPS patch the game's own limiter paces frames; a 60 Hz virtual vblank would
# quantize a slightly late frame to 30 FPS (measured: 40-44 FPS alternating 16.7/33 ms).
# A 480 Hz vblank lets frames flip as they come (menus 60 FPS instead of 50).
# Only when patches.py really applied it (out/patches-applied.json): skipped (its code is not in
# this build of the update), the game still waits for vblanks at 30 FPS and 480 Hz runs it fast.
if [[ -f $BB_CONFIG ]] && grep -qx 'patch_60fps=1' "$BB_CONFIG"; then
    if startup_python -c 'import sys; sys.path.insert(0, "scripts"); import patches; a = patches.applied_game_patches(sys.argv[1]); sys.exit(0 if a is None or "patch_60fps" in a else 1)' "$out"; then
        export BB_VBLANK_HZ=${BB_VBLANK_HZ:-480}
        echo "60 FPS patch on: virtual vblank ${BB_VBLANK_HZ} Hz"
    else
        echo '60 FPS patch: not applied (see "Patches: skipped" above); the game runs at its own 30 FPS with a 60 Hz vblank'
    fi
fi
# Disable Motion Blur: the eboot patch stops the camera's blur; the blur shaders go too (objects
# moving on their own: the crowd, plants; bb_motion_blur.h), as run.py.
if [[ -f $BB_CONFIG ]] && grep -qx 'patch_no_motion_blur=1' "$BB_CONFIG"; then
    export BB_NO_MOTION_BLUR=1
else
    export BB_NO_MOTION_BLUR=0
fi
# Started from Steam (a non-Steam shortcut, the Steam Deck), Steam turns on its Fossilize layer,
# which records every pipeline the game builds: thousands at start, a black window for minutes.
# Steam never ships a shader cache for a shortcut, so it only costs; the overlay stays (run.py).
export DISABLE_VK_LAYER_VALVE_steam_fossilize_1=1
# Background upload of the game's GPU memory into VRAM ahead of use (BufferCache::Preupload):
# 1 = only memory already in VRAM that the game rewrote (no new VRAM), 2 = all of it (~3 GB more
# VRAM), 0 = off. BB_GUEST_GPU_MEMORY=1 puts guest direct memory in GPU-visible dma-buf chunks
# (BB_GUEST_IN_PLACE below implies it: it commits all allocated memory up front and rules out BB_UFFD).
export BB_PREUPLOAD=${BB_PREUPLOAD:-1}
# Memory model and translation. BB_PC_MODEL=1 (the launcher's "New memory and translation model",
# experimental, off by default) selects how a PC release would work: the GPU uses the game's
# memory where it is (GPU-visible system memory) and keeps the data it reads often in VRAM, the
# command processor's work is translated rather than emulated (BB_GUEST_IN_PLACE=1 and what
# depends on it). AMD GPUs only for now: on others the GPU library keeps it off
# (BB_PC_MODEL_ANY_GPU=1: try it anyway; NVIDIA, whose dma-buf maps at offset 0 only, gets one
# chunk per direct memory allocation). 0 (default): the model of 0.3 (VRAM copies of the game's
# memory, write tracking), with the fixes made since. BB_GUEST_IN_PLACE set by hand overrides it.
# BB_AS_0_3=1 (the launcher's developer switch "Synchronisation as in 0.3"): what changed since the
# 0.3 release is reverted for comparisons: the 0.3 memory model, WRITE_DATA/DMA waiting for every
# host copy, the scheduler's concurrent recording check.
if [[ ${BB_AS_0_3:-0} == 1 ]]; then
    export BB_GUEST_IN_PLACE=0 BB_HOST_COPY_WAITS=all BB_PRODUCER_CHECK=1
fi
export BB_GUEST_IN_PLACE=${BB_GUEST_IN_PLACE:-${BB_PC_MODEL:-0}}
# The game's GPU (vendor ID and name) for the driver workarounds below (bb-gpu-capabilities
# --device, bbport 0.5).
if [[ -n ${BB_PROBE:-} ]]; then caps=$(dirname -- "$BB_PROBE")/bb-gpu-capabilities
elif [[ -n ${BB_PREBUILT:-} ]]; then caps=bin/bb-gpu-capabilities
else caps=out/bb-gpu-capabilities; fi
gpu_vendor= gpu_name=
if [[ ${BB_AUTO_NOHIZ:-1} != 0 && -z ${RADV_DEBUG:-} && -x $caps ]]; then
    IFS=$'\t' read -r gpu_vendor gpu_name < <("$caps" --device 2> /dev/null) || true
fi
# GCN 3-5 under RADV (Polaris, Vega and their APUs): with HiZ, depth compression showed black
# halos and missing geometry (bbport issues #54, #99); RADV_DEBUG=nohiz fixed it at some cost. Set
# unless RADV_DEBUG is the user's, BB_AUTO_NOHIZ=0: off.
if [[ ${BB_AUTO_NOHIZ:-1} != 0 && -z ${RADV_DEBUG:-} && $gpu_name == *"(RADV "* ]]; then
    for chip in TONGA ICELAND CARRIZO FIJI STONEY POLARIS VEGA RAVEN RENOIR; do
        if [[ $gpu_name == *"(RADV $chip"* ]]; then
            export RADV_DEBUG=nohiz
            echo "RADV: $gpu_name: RADV_DEBUG=nohiz (depth compression artifacts on GCN 3-5; BB_AUTO_NOHIZ=0: off)"
            break
        fi
    done
fi
# The drivers' own shader caches keep compiled pipelines between sessions (the port's cache gives
# them the shaders again at startup): NVIDIA's without its cleanup and with room for the game's
# pipelines (as Steam sets it), Mesa's with more room than its default (bbport 0.5).
export __GL_SHADER_DISK_CACHE=${__GL_SHADER_DISK_CACHE:-1}
export __GL_SHADER_DISK_CACHE_SKIP_CLEANUP=${__GL_SHADER_DISK_CACHE_SKIP_CLEANUP:-1}
export __GL_SHADER_DISK_CACHE_SIZE=${__GL_SHADER_DISK_CACHE_SIZE:-10737418240}
export MESA_SHADER_CACHE_MAX_SIZE=${MESA_SHADER_CACHE_MAX_SIZE:-4G}
# MangoHud (launcher switch: MANGOHUD=1) must be drawn once. Two overlays on top of each other
# showed doubled, offset text: the Steam Deck's performance overlay (mangoapp, game mode) plus the
# in-game layer, or the AppImage's bundled layer plus a system MangoHud (the layer names differ,
# so the Vulkan loader loads both).
if [[ ${MANGOHUD:-0} == 1 ]]; then
    if pgrep -x mangoapp > /dev/null 2>&1; then
        echo "MangoHud: Steam's performance overlay is on; the in-game MangoHud stays off"
        unset MANGOHUD
        export DISABLE_MANGOHUD=1
    fi
fi
# Write tracking with userfaultfd write-protection instead of mprotect (no address-space write lock:
# a streaming burst re-protected thousands of pages, ~10-20 ms); falls back to mprotect when the
# kernel lacks it. Off by default for now: the Steam Deck crashed 4 times in 9 minutes with it
# (2026-10-04, PM4 type 0 = zeroed command buffers, heap corruption); 1 turns it on.
export BB_UFFD=${BB_UFFD:-0}
# The command buffers of each submission are copied when the game submits them and decoded from
# the copy: while an area loads the game reused that memory before the GPU thread got to it
# ("Unimplemented PM4 type 0" a few seconds after loading a save). 0 decodes guest memory.
export BB_COPY_GPU_BUFFERS=${BB_COPY_GPU_BUFFERS:-1}
# A guest write next to small GPU outputs the GPU is still writing (counters, compute results,
# up to BB_GPU_WRITE_TWINS_MAX bytes per page) does not wait for the GPU (BufferCache twins).
export BB_GPU_WRITE_TWINS=${BB_GPU_WRITE_TWINS:-1} BB_GPU_WRITE_TWINS_MAX=${BB_GPU_WRITE_TWINS_MAX:-65536}
if [[ -z ${BB_VBLANK_HZ:-} ]]; then
    case $fps in uncap) export BB_VBLANK_HZ=480 ;; 90) export BB_VBLANK_HZ=90 ;; *) export BB_VBLANK_HZ=60 ;; esac
fi
echo "SacredFire ${version:-unknown version}"
# NVIDIA DLSS's runtime (59 MB) is not in the package since 27/11, as on Windows (scripts/components.py): the
# first launch with DLSS chosen downloads it into the data folder and the DLSS bridge loads it from there.
if [[ -f $BB_CONFIG ]] && [[ $(sed -n 's/^temporal=//p' "$BB_CONFIG" | tail -n 1) == dlss ]]; then
    if startup_python scripts/components.py ensure dlss --root "$data"; then
        export BB_DLSS_RUNTIME_DIR=$(cd "$data/bin" && pwd)
    fi
fi
# The graphics engine (bbport.ini renderer), as run.py: the native Vulkan renderer is experimental;
# its shaders are built from this game the first time (scripts/native_shaders.py, a few minutes;
# "@progress" lines for the launcher's window). Anything that stops it leaves shadPS4's Vulkan.
if [[ -z ${BB_NATIVE_VK:-} && -f $BB_CONFIG ]] && grep -qx 'renderer=native' "$BB_CONFIG"; then
    native_env=$(mktemp "$out/native-env.XXXXXX")
    temporal=$(sed -n 's/^temporal=//p' "$BB_CONFIG" | tail -n 1)
    startup_python scripts/native_shaders.py --data "$data" --game "$game" --title-id "$title_id" \
        --app-version "$app_version" --temporal "$temporal" --env-file "$native_env" || true
    while IFS= read -r -d '' setting; do export "$setting"; done < "$native_env"
    rm -f "$native_env"
    [[ -z ${BB_NATIVE_VK:-} ]] || startup_python scripts/portal_lens.py "$BB_VK_SHADERS" || true
fi
# The user directory (saves, shader cache) must exist and be named to the GPU library before the
# game starts: its path table is built when the library loads (before the port hands it the
# directory), and a missing directory makes it fall back to ~/.local/share/shadPS4, which the
# cache clearing above would miss (seen on the first launch from a fresh data directory).
export BB_GPU_USER_DIR=${BB_USER_DIR:-$data/user}
mkdir -p "$BB_GPU_USER_DIR"
# Instruction sets this CPU lacks (MOVBE, BMI1, LZCNT): the ISA rewrite covers them (run.py).
# BB_ISA_REWRITE=1 forces the table, 0 disables it; otherwise the CPU decides. A failed
# rewrite prints its reason and the game starts without the table.
isa_args=()
if [[ ${BB_ISA_REWRITE:-} != 0 ]]; then
    features=$("$probe" --cpu-features 2>/dev/null || true)
    if [[ ${BB_ISA_REWRITE:-} == 1 || $features == *"missing"* ]]; then
        isa_out=$boot/isa
        if startup_python scripts/isa_rewrite.py "$boot/boot-linked.bin" --out "$isa_out"; then
            isa_args=(--isa-rewrite "$isa_out/isa-rewrite.bin")
        fi
    fi
fi
probe_args=("$boot/boot-linked.bin" --import-names "$out/import_names.txt" --content-profile "$out/content.bin" "${patch_args[@]}" --app0 "$game" --user "${BB_USER_DIR:-$data/user}" --timeout "${BB_TIMEOUT:-0}" "${isa_args[@]}" "$@")
# The account's trophies on the server, before and after the game, and its save after it (run.py
# cloud_sync_game). The progress is the player's own folder, also in a mod session.
progress_dir=${BB_PROGRESS_DIR:-${BB_USER_DIR:-$data/user}}
cloud_sync() {
    [[ ${BB_ONLINE:-0} == 1 ]] || return 0
    startup_python scripts/cloud_launch.py "$1" --config "$BB_CONFIG" --progress "$progress_dir" --title "$title_id" || true
}
cloud_sync before

# The game. Its output reaches the launcher through scripts/perf_report.py (each line passed on as
# it comes), which keeps the anonymous performance report's data; the report is made when the game
# ends (and sent only with bbport.ini perf_reports=1, asked once by the launcher). BB_PERF_LOG=0:
# no report. The game stays this script's child, so stopping the launch stops it first and then
# removes its view and finishes its mod session.
game_pid= game_status=0 stopped=0
trap 'stopped=1; if [[ -n $game_pid ]]; then kill -TERM "$game_pid" 2>/dev/null || true; fi' TERM INT
run_game() {
    local perf_state= lines= tee_pid= i
    game_status=0
    if [[ ${BB_PERF_LOG:-1} != 0 ]]; then
        perf_state=$(mktemp "$out/perf-state.XXXXXX")
        lines=$perf_state.pipe
        mkfifo "$lines" 2>/dev/null || lines=   # a drive without pipes (exFAT): the game without the report
    fi
    if [[ -n $lines ]]; then
        "$PYTHON" -u scripts/perf_report.py --tee "$perf_state" < "$lines" &
        tee_pid=$!
        "$probe" "${probe_args[@]}" > "$lines" 2>&1 &
    else
        "$probe" "${probe_args[@]}" &
    fi
    game_pid=$!
    wait "$game_pid" || game_status=$?
    # An interrupted wait must finish the child before removing its mounted view.
    while kill -0 "$game_pid" 2>/dev/null; do game_status=0; wait "$game_pid" || game_status=$?; done
    game_pid=
    if [[ -n $tee_pid ]]; then
        for (( i = 0; i < 50; ++i )); do   # the last lines (as run.py: at most 5 s)
            kill -0 "$tee_pid" 2>/dev/null || break
            sleep 0.1
        done
        kill "$tee_pid" 2>/dev/null || true
        wait "$tee_pid" 2>/dev/null || true
        "$PYTHON" scripts/perf_report.py --finish "$perf_state" --code "$game_status" --config "$BB_CONFIG" \
            --data "$data" --octr "${version:-}" --edition "$title_id" || true
    fi
    if [[ -n $perf_state ]]; then rm -f "$perf_state" "$perf_state.pipe"; fi
}
# Started again when it stopped on a fault while starting (races: the next start goes on) or when the
# PS4 address range was taken (runtime_memory.c, 25), as run.py: the same limits.
start_tries=0 range_tries=0
while true; do
    started=$SECONDS
    run_game
    if [[ $stopped == 1 ]]; then break; fi
    if [[ $game_status == 25 ]] && (( range_tries < 8 )); then
        range_tries=$(( range_tries + 1 ))
        echo "--- SacredFire launch (the memory the game needs was taken: try $(( range_tries + 1 )) of 9)"
        continue
    fi
    # 139 and 134: SIGSEGV and SIGABRT (probe.c's fault lines say where)
    if [[ $game_status == 139 || $game_status == 134 ]] && (( SECONDS - started < 45 && start_tries < 2 )); then
        start_tries=$(( start_tries + 1 ))
        echo "--- SacredFire launch (the game stopped while starting: try $(( start_tries + 1 )) of 3)"
        continue
    fi
    break
done
if [[ $game_status != 75 ]]; then   # 75: the in-game "Apply and restart" (scripts/launch_lock.py starts it again)
    echo "--- the game ended with code $game_status"
    if [[ $game_status == 24 ]]; then
        echo '--- This GPU or its driver lacks what the game needs from Vulkan (version 1.3 and sparse buffers; the' \
             'STOP line above says which). Update the graphics driver; if it is already the latest, the GPU is too' \
             'old for this system.'
    fi
fi
if [[ $mod_session_owner == 1 ]]; then
    startup_python scripts/mod_launch.py finish --session "$BB_MOD_SESSION" --state "$BB_MOD_STATE" --code "$game_status" ||
        echo "Mods: the session's saves could not be copied back; they are kept in $BB_MOD_SESSION" >&2
fi
if [[ $game_status != 75 && $stopped == 0 ]]; then cloud_sync after; fi
exit "$game_status"
