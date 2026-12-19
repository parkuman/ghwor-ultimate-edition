#!/usr/bin/env bash
# The official Windows release's launcher (GH Warriors of Rock Launcher: ISO install, DLC, imports, custom songs,
# options) under Proton, and the native Linux build pointed at what it installed. Run from `nix develop` (umu-run).
#
#   scripts/windows-launcher.sh run    start the Windows launcher under Proton (its Play runs the Windows game)
#   scripts/windows-launcher.sh link   point the native build (out/build/linux-amd64-release) at the Windows install's
#                                      game files (assets/), user data (userdata/: saves, Mods, imports, custom songs,
#                                      DLC) and options (ghwor_options.toml)
#
# Environment (defaults in brackets):
#   GHWOR_WINDOWS_DIR  the extracted release, where GHWoRRecomp.exe is  [/data/ghwor-windows/game/GHWoR-Ultimate-Edition]
#   GHWOR_PREFIX       the Wine prefix                                  [/data/ghwor-windows/prefix]
#   PROTONPATH         the Proton to use                                [Steam's Proton - Experimental]
#   GHWOR_NATIVE_DIR   the native build's folder                        [<repo>/out/build/linux-amd64-release]
#
# Get the release from https://github.com/ElGuslml/GHWoR-Ultimate-Edition/releases (the -win64.zip) and extract it into
# GHWOR_WINDOWS_DIR's parent. Nothing of the game comes with it: the launcher installs it from your own ISO.
set -euo pipefail

repo=$(cd "$(dirname "$0")/.." && pwd)
windows_dir=${GHWOR_WINDOWS_DIR:-/data/ghwor-windows/game/GHWoR-Ultimate-Edition}
prefix=${GHWOR_PREFIX:-/data/ghwor-windows/prefix}
native_dir=${GHWOR_NATIVE_DIR:-$repo/out/build/linux-amd64-release}
: "${PROTONPATH:=$HOME/.steam/steam/steamapps/common/Proton - Experimental}"

die() { echo "windows-launcher: $*" >&2; exit 1; }

run() {
  [ -f "$windows_dir/GH Warriors of Rock Launcher.exe" ] || die "no launcher in $windows_dir (GHWOR_WINDOWS_DIR)"
  [ -d "$PROTONPATH" ] || die "no Proton at $PROTONPATH (install Proton - Experimental in Steam, or set PROTONPATH)"
  command -v umu-run >/dev/null || die "umu-run not found: run this from nix develop"
  mkdir -p "$prefix"
  cd "$windows_dir"
  # GAMEID umu-default: no protonfixes for a game umu does not know. The launcher's Play starts GHWoRRecomp.exe from the
  # same folder, inside the same Proton session.
  WINEPREFIX="$prefix" PROTONPATH="$PROTONPATH" GAMEID=umu-default \
    exec umu-run "$windows_dir/GH Warriors of Rock Launcher.exe" "$@"
}

# A link from the native build's folder to the Windows install's, replacing nothing that is not a link.
link_one() {
  local name=$1 target="$windows_dir/$1" here="$native_dir/$1"
  if [ -L "$here" ]; then
    rm "$here"
  elif [ -e "$here" ]; then
    echo "  $here exists and is not a link: left as it is (move it away to share the Windows install's)"
    return
  fi
  ln -s "$target" "$here"
  echo "  $here -> $target"
}

link() {
  [ -d "$windows_dir" ] || die "no Windows install at $windows_dir (GHWOR_WINDOWS_DIR)"
  mkdir -p "$native_dir" "$windows_dir/userdata"
  [ -f "$windows_dir/assets/default.xex" ] ||
    echo "  note: $windows_dir/assets has no default.xex yet: install the game from your ISO in the launcher first"
  link_one assets
  link_one userdata
  [ -f "$windows_dir/ghwor_options.toml" ] && link_one ghwor_options.toml
  cat <<EOF
The native build now reads the Windows install's game files, saves, mod packs and options.
Paths the launcher wrote as Windows paths (Z:\\home\\..., e.g. custom song folders) may not resolve natively.
EOF
}

case "${1:-}" in
  run) shift; run "$@" ;;
  link) link ;;
  *) sed -n '2,17p' "$0" | sed 's/^# \{0,1\}//'; exit 2 ;;
esac
