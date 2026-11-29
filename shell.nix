# Build environment: `nix-shell native_probe/shell.nix --run 'bash native_probe/run.sh'`
{ pkgs ? import <nixpkgs> {} }:
let
  # SDL3 with libdecor's cairo plugin only (as packaging/default.nix does for MangoHud): its GTK 3
  # plugin brought GTK 3, tinysparql and ICU into the AppImage (~45 MB) for the same window
  # decorations on Wayland.
  libdecor = pkgs.libdecor.overrideAttrs (old: {
    buildInputs = pkgs.lib.remove pkgs.gtk3 old.buildInputs;
    mesonFlags = old.mesonFlags ++ [ "-Dgtk=disabled" ];
  });
  # Without its PipeWire backend (27/11: the AppImage was 513 MB): the full PipeWire brought GStreamer and its
  # plugins (flite speech, x265, FFmpeg, OpenAL, libcamera, Bluez), ~300 MB. SDL plays through PulseAudio (or
  # ALSA), which PipeWire systems (the Steam Deck too) serve as well. Its message boxes call the host's zenity
  # (Nix's brought GTK 4 and libadwaita, ~60 MB), as xdg-open in packaging/default.nix.
  hostZenity = pkgs.writeShellScriptBin "zenity" ''
    host=$(command -v zenity) && exec "$host" "$@"
    exit 1
  '';
  sdl3 = pkgs.sdl3.override { inherit libdecor; pipewireSupport = false; zenity = hostZenity; };
in
pkgs.mkShell {
  packages = (with pkgs; [
    gcc gnumake cmake ninja pkg-config python3 binutils git
    vulkan-headers vulkan-loader xz libpng freetype openssl fontconfig glib libdbusmenu
    directx-shader-compiler  # the native Vulkan engine compiles its shaders with it (scripts/native_shaders.py)
    # GPU library (gpu/): shadPS4 video core dependencies
    libopus boost fmt magic-enum robin-map xxhash vulkan-memory-allocator glslang spirv-cross xbyak zydis spirv-headers miniz libx11 libxcb xorgproto wayland
  ]) ++ [ sdl3 (pkgs.callPackage ./packaging/ayatana-glib.nix {}) ];
}
