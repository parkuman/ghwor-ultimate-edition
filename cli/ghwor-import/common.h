// What ghwor-import's modes share (main.cpp, songs.cpp).
#pragma once

#include <filesystem>

namespace ghwor_import {

// The game files' root as the game finds it: assets/ next to the executable, else the repository's (its default,
// GHWOR_DEFAULT_GAME_ROOT).
inline std::filesystem::path GameRoot(const std::filesystem::path& exe_dir) {
  std::error_code ec;
  if (std::filesystem::exists(exe_dir / "assets" / "default.xex", ec)) return exe_dir / "assets";
  return std::filesystem::path(GHWOR_DEFAULT_GAME_ROOT);
}

// ghwor-import songs (songs.cpp).
int SongsMain(int argc, char** argv);

}  // namespace ghwor_import
