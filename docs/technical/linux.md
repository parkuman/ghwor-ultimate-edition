# Building and running on Linux

GHWoRRecomp builds natively on x86-64 Linux with Clang 20, using the `linux-amd64-*` presets. You need CMake, Ninja,
Python 3, NASM, LLD, SDL3's X11 and Wayland development files (`wayland-scanner`, `wayland-protocols`), GTK 3, the
Vulkan loader, and the audio libraries SDL loads (PulseAudio or PipeWire, ALSA). `extract-xiso` unpacks your disc.

## Status

| Part | State |
|---|---|
| ReXGlue SDK, the `rexglue` recompiler, DiligentCore, NativeXRenderer (as a library), the game's own sources | Build on Linux |
| Recompiling `default.xex` and linking `GHWoRRecomp` | Needs your own game files: not tried yet |
| Rendering | The SDK's Xenos emulation on Vulkan by default (`native_x_renderer.enabled = false` without the launcher) |
| NativeXRenderer on Linux | Built, not run yet: draws into the SDL window's X11 or Wayland surface. Try it with `--native_x_renderer=true` |
| Importing your other GH games, your own songs | [`ghwor-import`](ghwor-import.md): the launcher's own importers from the command line |
| The launcher's window (ISO install, DLC, options) | A Windows program: run it under Proton or Wine (it targets Proton and DXVK already) |
| The launchers' shared profiles | Windows only: saves go to the SDK's own user folder |

## Build

You need about 10 GB free for the build folder.

```sh
git clone --recursive https://github.com/ElGuslml/GHWoR-Ultimate-Edition
cd GHWoR-Ultimate-Edition

# Your own disc: unpack it into assets/, so that assets/default.xex exists (CRC32 62201F03).
extract-xiso -x "Guitar Hero Warriors of Rock.iso" -d assets

cmake --preset linux-amd64-release
cmake --build --preset linux-amd64-release
```

The presets name the compilers `clang-20` and `clang++-20`, as Debian and Ubuntu install them. The first build translates
`default.xex` into C++ under `generated/` and compiles it, which takes a while. If it stops with "precompiled header ...
has been modified", run the build command again.

## Run

```sh
./out/build/linux-amd64-release/GHWoRRecomp
```

Game files are read from `assets/` next to the executable, else from the repository's `assets/`, or from
`--game_data_root=<folder>`. Settings go in `ghwor.toml` next to the executable, and options can also be given on the
command line (`--fullscreen=false --window_width=1920 --window_height=1080`; see [`development.md`](development.md)).

## What changes for Linux

The submodules:

- **ReXGlue SDK**: four `-Werror` failures that only the POSIX code paths hit (an unused `ftruncate` result, a deprecated
  `u8path`, and the Winsock-only `wsa_started_` fields in the UDP transport and the Steam helper). RECOMP.md `next-9`.
- **NativeXRenderer**: `guest_memory.cpp` gets POSIX equivalents of `VirtualAlloc`/`VirtualFree`
  (`mmap`/`mprotect`/`munmap`), `ReadProcessMemory` (`process_vm_readv`), and thread names and priority. `shaders.cpp`
  gets the non-Windows `AnalyzeUcode` call. The SuperResolution interfaces are always included, because the `Upscaler`'s
  `RefCntAutoPtr` members need them even in a build without DLSS. It draws on Linux: `driver.cpp` takes X11 and Wayland
  windows, and `device.cpp` makes the swap chain from Diligent's `LinuxNativeWindow`, reads the window size and display
  from SDL, and asks the Vulkan loader (`dlopen`/`dlsym`) what it asked `vulkan-1.dll`. Thread ids are real on Linux:
  the render thread was told apart by an id that was 0 on every thread.
- **RecompLauncher**: `iso.cpp` reads disc images with `pread`. Custom > Songs' code (`clonehero_import.cpp`,
  `rockband_import.cpp`, `vocal_chart.cpp`, `lip_sync.cpp`, `playlists.cpp`) builds without `windows.h`, with POSIX
  branches for what is not text: replacing a file (`rename`), not following links to folders, the free memory
  (`sysinfo`), the processor's name (`/proc/cpuinfo`) and the drive a folder is on (its device number, sysfs's
  `rotational`). This lets a command line importer use them.

The game:

- **`src/thread_waits.cpp`**: the job and vertical blank waits use the SDK's portable events (`rex/platform/sync.h`) on
  POSIX in place of Win32 events and waitable timers. The Windows code is unchanged.
- **`src/imported_edits.cpp`**: a struct's components are a `Field` struct instead of `std::pair<uint32_t, Value>`, which
  libstdc++ 16 rejects while `Value` is still incomplete.
- **`src/clonehero_songs.cpp`**: a song's chart beside the library is written `charts\<id>_song.pak.z`, with Windows'
  separator: on POSIX the backslash becomes `/`.
- **`CMakeLists.txt`**: RecompLauncher's audio decoders (`recomp_launcher_audio`, portable) are built on every platform,
  with `cmake/posix_crt_compat.h` force-included for the Microsoft C runtime's `_wfopen`, `_fseeki64` and `_ftelli64`.
  The launcher itself and the profiles stay Windows only.

## Next steps

1. Build with your own `default.xex`, fix whatever the generated code or the link turns up, then run on Xenos.
2. Run NativeXRenderer on Linux (`--native_x_renderer=true`) and fix what shows. FSR 3.1, frame generation and DLSS
   stay Windows only (their SDKs).
