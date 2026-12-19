// What RecompLauncher's song importers take from the rest of the launcher, for ghwor-import: its log (launcher_log.h),
// the game's user data folder (dlc.h) and the drum AI (drum_ai.h). The launcher's own files for them are its window's
// (the Windows shell, dbghelp, ONNX Runtime with DirectML), so the command line has these in their place.

#include <cstdarg>
#include <cstdio>
#include <filesystem>
#include <string>

#include "dlc.h"
#include "drum_ai.h"
#include "launcher_log.h"

namespace launcher {

// The launcher's log lines: on stderr with --verbose, else nowhere.
bool g_cli_verbose = false;

void Log(const char* format, ...) {
  if (!g_cli_verbose) return;
  std::va_list args;
  va_start(args, format);
  std::fputs("  [log] ", stderr);
  std::vfprintf(stderr, format, args);
  std::fputc('\n', stderr);
  va_end(args);
}

std::string LogText(const std::wstring& text) {
  const std::u8string utf8 = std::filesystem::path(text).u8string();
  return std::string(utf8.begin(), utf8.end());
}

// userdata/ next to the game, as the game has it (src/startup.cpp: app.user_root = {app.root}/userdata).
std::filesystem::path GameUserDataFolder(const std::filesystem::path& exe_dir) { return exe_dir / "userdata"; }

// The drum AI is ONNX Runtime with DirectML, Windows' DLLs: never available here. A song without a drum chart gets its
// drummer's hits from the audio without the AI (CloneHeroDrums::kPlain), or none.
struct DrumAi::Runtime {};
DrumAi::DrumAi(bool, int) {}
DrumAi::~DrumAi() = default;
bool DrumAi::Available(std::string& error) {
  error = "the drum AI is Windows only (ONNX Runtime with DirectML)";
  return false;
}
bool DrumAi::UsesGpu() { return false; }
bool DrumAi::Separate(std::span<const float, kSamples>, std::span<float, kSamples>, const std::atomic<bool>*,
                      std::string& error) {
  error = "the drum AI is Windows only";
  return false;
}
std::string DrumAiAdapter() { return {}; }

}  // namespace launcher
