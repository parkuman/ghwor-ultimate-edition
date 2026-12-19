{
  description = "GHWoR: Ultimate Edition: development shell for building on NixOS (Linux x86-64)";

  inputs = {
    nixpkgs.url = "github:NixOS/nixpkgs/nixos-unstable";
  };

  outputs =
    { self, nixpkgs }:
    let
      systems = [
        "x86_64-linux"
        "aarch64-linux"
      ];
      forAllSystems = f: nixpkgs.lib.genAttrs systems (system: f nixpkgs.legacyPackages.${system});
    in
    {
      devShells = forAllSystems (
        pkgs:
        let
          llvm = pkgs.llvmPackages_20;

          # The CMake presets (linux-base) name the compilers clang-20 / clang++-20, as Debian and
          # Ubuntu install them. Nix's wrapped clang has no versioned names, so provide them.
          clangVersioned = pkgs.runCommand "clang-20-names" { } ''
            mkdir -p $out/bin
            ln -s ${llvm.clang}/bin/clang $out/bin/clang-20
            ln -s ${llvm.clang}/bin/clang++ $out/bin/clang++-20
          '';

          # Libraries the game opens at run time (SDL3 loads the video and audio backends with
          # dlopen, and the Vulkan loader finds the driver through /run/opengl-driver).
          runtimeLibs = with pkgs; [
            vulkan-loader
            wayland
            libxkbcommon
            libdecor
            libx11
            libxcursor
            libxext
            libxfixes
            libxi
            libxinerama
            libxrandr
            libxrender
            libxscrnsaver
            libxtst
            libpulseaudio
            pipewire
            alsa-lib
            udev
            dbus
            libGL
          ];
        in
        {
          default = (pkgs.mkShell.override { stdenv = llvm.stdenv; }) {
            packages =
              (with pkgs; [
                cmake
                ninja
                pkg-config
                python3
                git
                nasm
                llvm.lld
                clangVersioned

                # SDL3's headers for its X11 and Wayland backends.
                wayland-scanner
                wayland-protocols

                # The SDK's file dialogs.
                gtk3

                # The official Windows launcher under Proton (scripts/windows-launcher.sh).
                umu-launcher

                # ghwor-import: Unicode normalization for the song importers (cmake/posix_win32_compat.h).
                utf8proc

                # Unpacking your own disc image into assets/.
                extract-xiso

                # Debugging the Vulkan side.
                vulkan-tools
                vulkan-validation-layers
              ])
              ++ runtimeLibs;

            # clang links against GCC's libstdc++, which is not on NixOS's default library path: give
            # every binary it links (the rexglue codegen tool, the game) an rpath to it, so they also
            # start outside this shell. CMake reads LDFLAGS when a build folder is first configured.
            LDFLAGS = "-Wl,-rpath,${pkgs.lib.getLib pkgs.stdenv.cc.cc}/lib";

            LD_LIBRARY_PATH = "${pkgs.lib.makeLibraryPath runtimeLibs}:/run/opengl-driver/lib";
            VK_LAYER_PATH = "${pkgs.vulkan-validation-layers}/share/vulkan/explicit_layer.d";

            # Only in an interactive shell: `nix develop -c <command>` output stays clean.
            shellHook = ''
              if [[ $- == *i* ]]; then
                echo "GHWoR dev shell. Build: cmake --preset linux-amd64-release && cmake --build --preset linux-amd64-release"
              fi
            '';
          };
        }
      );
    };
}
