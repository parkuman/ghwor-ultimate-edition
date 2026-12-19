# Nix: the dev shell, and the launcher under Proton

`flake.nix` provides everything the Linux build needs ([`linux.md`](linux.md)): Clang 20, CMake, Ninja, Python, NASM,
LLD, SDL3's X11/Wayland headers, GTK 3, the Vulkan loader and validation layers, the audio libraries, utf8proc,
`extract-xiso` to unpack your disc, and `umu-run` for the Windows launcher.

```sh
nix develop
extract-xiso -x "Guitar Hero Warriors of Rock.iso" -d assets
cmake --preset linux-amd64-release
cmake --build --preset linux-amd64-release
```

You need about 10 GB free for the build folder. `out` can be a symlink to a bigger drive:
`mkdir -p /data/ghwor-build/out && ln -s /data/ghwor-build/out out`.

What the shell sets up:

- The presets name the compilers `clang-20`/`clang++-20` (as Debian installs them), so the shell provides those names
  for Nix's wrapped Clang.
- `LDFLAGS` adds an rpath to GCC's `libstdc++`, which Clang links against and which is not on NixOS's default library
  path, so the binaries (the `rexglue` recompiler during the build too) start outside the shell.
- `LD_LIBRARY_PATH` covers SDL's dlopen'd backends (Wayland, X11, PulseAudio, PipeWire, ALSA) and the NixOS Vulkan
  driver (`/run/opengl-driver/lib`): run the game from `nix develop` for audio and video.

## The launcher: the official Windows release under Proton

The launcher (ISO install, DLC, imports, custom songs, options) is Direct3D 11 and Windows only, and is made to run under
Proton (DXVK). `scripts/windows-launcher.sh` runs the official release's launcher with `umu-run` and Steam's Proton -
Experimental, in its own Wine prefix:

```sh
# once: the -win64.zip from https://github.com/ElGuslml/GHWoR-Ultimate-Edition/releases, extracted
mkdir -p /data/ghwor-windows/game && cd /data/ghwor-windows/game && unzip GHWoR-Ultimate-Edition-v2.0.0-win64.zip

scripts/windows-launcher.sh run    # the launcher; its first run installs the game from your ISO; Play runs the
                                   # Windows game under Proton
scripts/windows-launcher.sh link   # the native build reads that install's assets/, userdata/ and options
```

Other folders: `GHWOR_WINDOWS_DIR`, `GHWOR_PREFIX`, `GHWOR_NATIVE_DIR`, `PROTONPATH`. Checked 2026-12-19: launcher 4.0.0 opens and draws through DXVK
(Radeon RX 6600 XT, RADV). The first `run` downloads umu's Steam Runtime. Proton's "unable to use parent for game drive"
message is harmless.
