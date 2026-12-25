# Standalone native launcher: nix-shell launcher/shell.nix --run 'bash launcher/build.sh'
{ pkgs ? import <nixpkgs> {}, launcherBuild ? "", headless ? false }:
pkgs.mkShell ({
  packages = (with pkgs; [ gcc cmake ninja pkg-config sdl3 libpng freetype openssl python3 fontconfig glib libdbusmenu ])
    ++ [ (pkgs.callPackage ../packaging/ayatana-glib.nix {}) ]
    ++ pkgs.lib.optionals headless [ pkgs.xvfb ];
  BB_LAUNCHER_BUILD = launcherBuild;
} // pkgs.lib.optionalAttrs headless {
  # Xvfb has no GPU. Load Mesa and its GL dispatch library from the same Nix closure as SDL.
  LD_LIBRARY_PATH = pkgs.lib.makeLibraryPath [ pkgs.libglvnd pkgs.mesa ];
  LIBGL_DRIVERS_PATH = "${pkgs.mesa}/lib/dri";
})
