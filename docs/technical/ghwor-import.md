# `ghwor-import`: the launcher's importers from the command line

On platforms the launcher does not run on (Linux), `ghwor-import` runs the launcher's own importers: DLC > Import (your
other Guitar Hero games) and Custom > Songs (Clone Hero and Rock Band songs). It is built next to `GHWoRRecomp` with the
`linux-*` presets ([`linux.md`](linux.md)), and needs utf8proc (`libutf8proc`, found with pkg-config).

## Import your other Guitar Hero games

The same importers (RecompLauncher's `guitar_hero/*_import.cpp`), the same pack (`userdata/Mods/imported-<game>`),
switched on in `userdata/Mods/enabled.txt`, which the game reads at startup. Songs go to the game's DLC folder, highway
pictures to `userdata/Highways`.

```sh
./out/build/linux-amd64-release/ghwor-import --list
./out/build/linux-amd64-release/ghwor-import --game gh5 --source "Guitar Hero 5.iso" \
    --exe-dir out/build/linux-amd64-release
# only some of it: --only characters,venues   (characters,instruments,venues,highways,songs)
```

`--source` is a disc image or its extracted folder (for `ghwtde`, a folder of GHWT:DE character mods). Warriors of Rock's
own files must be in `assets/` first: its skeletons, zones and scripts are the references the importers convert to.

## Your own songs: `ghwor-import songs`

The launcher's Custom > Songs, with its own code (RecompLauncher's `guitar_hero/clonehero_import.cpp` and its helpers).
Clone Hero's folders (`notes.chart` or `notes.mid` with `.ogg`, `.opus`, `.mp3` or `.wav`), `.sng` files and Rock Band
packages are read where they are, at any depth; the audio is never copied. Only what changed since the last run is
converted again.

```sh
./out/build/linux-amd64-release/ghwor-import songs --folder ~/Music/CloneHero --exe-dir out/build/linux-amd64-release
./out/build/linux-amd64-release/ghwor-import songs --exe-dir out/build/linux-amd64-release        # read them again
./out/build/linux-amd64-release/ghwor-import songs --list --exe-dir out/build/linux-amd64-release # songs, left out
# --forget <folder>: stop reading a folder; --remove: take the songs out of the game; --drums plain: a song without a
# drum chart gets its drummer's hits from its audio; --verbose: the launcher's log lines
```

What it writes, the same files as the launcher (`clonehero_import.h`), in `<exe dir>/userdata/clonehero/`:
`library.txt` (the songs, which the game reads at its start: `src/clonehero_songs.cpp`), `left_out.txt` (the songs it
cannot use and why), `charts/<id>_song.pak.z` (each song's converted chart), `ids.txt` (every id given, so a song keeps
its scores), and `drums/<key>.txt` with `--drums plain`. The folders chosen go where the launcher keeps them,
`launcher_clonehero_folders` in `<exe dir>/ghwor_options.toml` (the file's other lines stay as they are).

Left out on Linux: the drum AI (ONNX Runtime with DirectML, Windows' DLLs): `--drums plain` hears the drums without it.
A library written by the Windows launcher under Proton names the song folders as Wine sees them (`Z:\home\...`), which
the native game cannot open: scan with one or the other.

## The code

- **`cli/ghwor-import`**: `main.cpp` is the command line and DLC > Import; `songs.cpp` is Custom > Songs;
  `launcher_shims.cpp` has what the importers take from the rest of the launcher (its log, the user data folder, the
  drum AI left out).
- **`cmake/posix_win32_compat.h`**: the Windows text functions the song importers call, force-included in
  `ghwor-import`: UTF-8 and Windows-1252 to wide text and back (`wchar_t` is UTF-32 here, which the importers and
  libstdc++'s `std::filesystem` handle as they do UTF-16), NFD and NFKD, a letter's kind and lower case from utf8proc.
  `ghwor-import` sets `LC_CTYPE` to `C.UTF-8` so that `iswalpha` knows every alphabet, as Windows' does.

## Not tried yet

Importing from a real disc, the native game playing the imported songs, and a Rock Band package (no test file).
