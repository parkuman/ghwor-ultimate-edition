// The few Microsoft C runtime functions the game's sources and RecompLauncher's audio files call, for POSIX (Linux).
// CMakeLists.txt passes this file with -include to those targets on non-Windows builds only, so the sources (and the
// RecompLauncher submodule) stay as upstream has them.
//
// On POSIX std::filesystem::path::c_str() is a narrow UTF-8 string, so _wfopen takes the path as char and only the mode
// comes as a wide literal (L"rb").
#pragma once

#ifndef _WIN32

#include <cstdint>
#include <cstdio>

inline std::FILE* _wfopen(const char* path, const wchar_t* mode) {
  char narrow[8] = {};
  for (int i = 0; i < 7 && mode[i]; ++i) narrow[i] = static_cast<char>(mode[i]);
  return std::fopen(path, narrow);
}

inline int _fseeki64(std::FILE* file, int64_t offset, int origin) { return fseeko(file, static_cast<off_t>(offset), origin); }

inline int64_t _ftelli64(std::FILE* file) { return static_cast<int64_t>(ftello(file)); }

#endif
