// ghwor-import songs: the launcher's Custom > Songs from the command line. The player's folders of Clone Hero songs
// (notes.chart or notes.mid with their audio, and .sng files) and Rock Band packages are read where they are, with the
// launcher's own code (RecompLauncher's guitar_hero/clonehero_import.cpp and its helpers), into the library the game
// reads at its start: <user data>/clonehero/library.txt and the converted charts beside it (clonehero_import.h has the
// list of files). The audio is never copied.
//
// The folders chosen are kept where the launcher keeps them, ghwor_options.toml's launcher_clonehero_folders next to the
// game ('|' between them), so the next run (or `songs` alone) reads them all again, and only what changed is converted.

#include <algorithm>
#include <atomic>
#include <chrono>
#include <csignal>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <string>
#include <vector>

#include "clonehero_import.h"
#include "common.h"

namespace fs = std::filesystem;
using namespace launcher;

namespace launcher {
extern bool g_cli_verbose;  // launcher_shims.cpp
}

namespace ghwor_import {
namespace {

constexpr const char* kOptionsFile = "ghwor_options.toml";
constexpr const char* kFoldersKey = "launcher_clonehero_folders";

void SongsUsage() {
  std::fprintf(stderr,
               "usage: ghwor-import songs [--folder <dir>]... [--forget <dir>]... [--exe-dir <dir>] [--drums none|plain]\n"
               "                          [--rescan] [--verbose]\n"
               "       ghwor-import songs --list [--exe-dir <dir>]\n"
               "       ghwor-import songs --remove [--exe-dir <dir>]\n"
               "  --folder: a folder of songs to add (Clone Hero folders, .sng files, Rock Band packages), at any depth\n"
               "  --forget: a folder to stop reading (its songs leave the library at this scan)\n"
               "  --rescan: read the folders chosen before again (the default when no folder is given)\n"
               "  --drums plain: a song without a drum chart gets its drummer's hits from its audio (slower)\n"
               "  --list: the library's songs and those left out; --remove: take the songs out of the game\n");
}

std::string Utf8(const fs::path& p) {
  const std::u8string s = p.u8string();
  return std::string(s.begin(), s.end());
}

fs::path PathOf(const std::string& utf8) { return fs::path(std::u8string(utf8.begin(), utf8.end())); }

std::string Trim(const std::string& s) {
  const size_t from = s.find_first_not_of(" \t\r\n");
  if (from == std::string::npos) return {};
  return s.substr(from, s.find_last_not_of(" \t\r\n") + 1 - from);
}

// The key of a line of the options file ("key = value"), empty for the others.
std::string KeyOf(const std::string& line) {
  const std::string t = Trim(line);
  if (t.empty() || t[0] == '#' || t[0] == '[') return {};
  const size_t eq = t.find('=');
  return eq == std::string::npos ? std::string() : Trim(t.substr(0, eq));
}

// launcher_clonehero_folders as the launcher reads it (settings.cpp's ReadToml and GetEscapedString, gh_options.cpp).
std::vector<std::string> ReadFolders(const fs::path& options) {
  std::ifstream in(options, std::ios::binary);
  std::vector<std::string> folders;
  for (std::string line; std::getline(in, line);) {
    if (KeyOf(line) != kFoldersKey) continue;
    std::string value = Trim(line.substr(line.find('=') + 1));
    if (value.size() >= 2 && value.front() == '"' && value.back() == '"') value = value.substr(1, value.size() - 2);
    std::string plain;
    for (size_t i = 0; i < value.size(); ++i) {
      if (value[i] == '\\' && i + 1 < value.size()) ++i;
      plain += value[i];
    }
    folders.clear();
    for (size_t start = 0; start <= plain.size();) {
      size_t end = plain.find('|', start);
      if (end == std::string::npos) end = plain.size();
      if (end > start) folders.push_back(plain.substr(start, end - start));
      start = end + 1;
    }
  }
  return folders;
}

// The same line written back (settings.cpp's Escaped and JoinList), the file's other lines as they are; through a
// temporary file. The launcher writes the whole file anew when a setting changes, with this line among its own.
bool WriteFolders(const fs::path& options, const std::vector<std::string>& folders) {
  std::string joined;
  for (const std::string& f : folders) joined += (joined.empty() ? "" : "|") + f;
  std::string escaped;
  for (char c : joined) {
    if (c == '\\' || c == '"') escaped += '\\';
    escaped += c;
  }
  const std::string ours = std::string(kFoldersKey) + " = \"" + escaped + "\"";
  std::vector<std::string> lines;
  bool replaced = false;
  {
    std::ifstream in(options, std::ios::binary);
    for (std::string line; std::getline(in, line);) {
      if (KeyOf(line) == kFoldersKey) {
        if (!replaced) lines.push_back(ours);
        replaced = true;
        continue;
      }
      lines.push_back(line);
    }
  }
  if (!replaced) lines.push_back(ours);
  fs::path temp = options;
  temp += ".tmp";
  {
    std::ofstream out(temp, std::ios::binary | std::ios::trunc);
    for (const std::string& line : lines) out << line << "\n";
    if (!out) return false;
  }
  std::error_code ec;
  fs::rename(temp, options, ec);
  return !ec;
}

std::atomic<bool> g_cancel{false};

void OnInterrupt(int) { g_cancel = true; }

const char* PartLetters(uint32_t parts, char* out) {
  int n = 0;
  out[n++] = parts & kChartGuitar ? 'G' : '-';
  out[n++] = parts & kChartBass ? 'B' : '-';
  out[n++] = parts & kChartDrums ? 'D' : '-';
  out[n++] = parts & kChartVocals ? 'V' : '-';
  out[n] = '\0';
  return out;
}

int List(const fs::path& library) {
  const CloneHeroLibrary lib = ReadCloneHeroLibrary(library);
  char parts[8];
  for (const CloneHeroSong& s : lib.songs) {
    std::printf("%-12s %s  %s - %s%s%s\n", s.id.c_str(), PartLetters(s.parts, parts), s.artist.c_str(),
                s.title.c_str(), s.playlist.empty() ? "" : "  [", s.playlist.empty() ? "" : (s.playlist + "]").c_str());
  }
  for (const CloneHeroLeftOut& l : lib.left_out) {
    std::printf("left out (%s%s%s): %s\n", l.kind.c_str(), l.detail.empty() ? "" : ": ", l.detail.c_str(),
                Utf8(l.folder).c_str());
  }
  std::printf("%zu songs, %zu left out (%s)\n", lib.songs.size(), lib.left_out.size(),
              Utf8(library / "library.txt").c_str());
  return 0;
}

}  // namespace

int SongsMain(int argc, char** argv) {
  std::vector<fs::path> add, forget;
  fs::path exe_dir;
  bool list = false, remove = false;
  CloneHeroDrums drums = CloneHeroDrums::kNone;
  for (int i = 1; i < argc; ++i) {
    const std::string a = argv[i];
    auto value = [&]() -> std::string {
      if (i + 1 >= argc) {
        SongsUsage();
        std::exit(2);
      }
      return argv[++i];
    };
    if (a == "--folder") add.push_back(value());
    else if (a == "--forget") forget.push_back(value());
    else if (a == "--exe-dir") exe_dir = value();
    else if (a == "--help" || a == "-h") {
      SongsUsage();
      return 0;
    } else if (a == "--rescan") {
    } else if (a == "--list") list = true;
    else if (a == "--remove") remove = true;
    else if (a == "--verbose") g_cli_verbose = true;
    else if (a == "--drums") {
      const std::string d = value();
      if (d == "plain") drums = CloneHeroDrums::kPlain;
      else if (d != "none") {
        SongsUsage();
        return 2;
      }
    } else {
      SongsUsage();
      return 2;
    }
  }
  if (exe_dir.empty()) exe_dir = fs::current_path();
  exe_dir = fs::absolute(exe_dir);
  const fs::path library = CloneHeroFolder(exe_dir);  // <user data>/clonehero
  const fs::path options = exe_dir / kOptionsFile;
  if (list) return List(library);
  if (remove) {
    RemoveCloneHero(library);
    std::printf("The songs are out of the game (%s); your folders, scores and ids stay\n", Utf8(library).c_str());
    return 0;
  }

  // The folders: those chosen before, less the forgotten, and the new ones (none inside another, as the launcher's
  // Custom > Songs refuses: a song would be in two of them).
  std::vector<std::string> folders = ReadFolders(options);
  for (const fs::path& f : forget) {
    const std::wstring key = CloneHeroFolderKey(fs::absolute(f).lexically_normal());
    const size_t before = folders.size();
    std::erase_if(folders, [&](const std::string& s) { return CloneHeroFolderKey(PathOf(s)) == key; });
    if (folders.size() == before) std::fprintf(stderr, "%s was not one of the folders\n", Utf8(f).c_str());
  }
  for (const fs::path& f : add) {
    std::error_code ec;
    const fs::path folder = fs::absolute(f).lexically_normal();
    if (!fs::is_directory(folder, ec)) {
      std::fprintf(stderr, "%s is not a folder\n", Utf8(folder).c_str());
      return 1;
    }
    std::vector<fs::path> roots;
    for (const std::string& s : folders) roots.push_back(PathOf(s));
    const CloneHeroOverlap overlap = FindCloneHeroOverlap(folder, roots);
    if (overlap.kind == CloneHeroOverlap::kSame) continue;
    if (overlap.kind != CloneHeroOverlap::kNone) {
      std::fprintf(stderr, "%s not added: it %s %s, one of the folders already\n", Utf8(folder).c_str(),
                   overlap.kind == CloneHeroOverlap::kInside ? "is inside" : "holds",
                   folders[size_t(overlap.index)].c_str());
      return 1;
    }
    std::string utf8 = Utf8(folder);
    while (utf8.size() > 1 && utf8.back() == '/') utf8.pop_back();
    folders.push_back(utf8);
  }
  if (folders.empty()) {
    std::fprintf(stderr, "No folder of songs: give one with --folder\n");
    SongsUsage();
    return 2;
  }
  if (!WriteFolders(options, folders)) {
    std::fprintf(stderr, "%s could not be written\n", Utf8(options).c_str());
    return 1;
  }

  // The disc's own songs' names are kept off the new ids (the launcher does this before its first scan).
  const fs::path game_root = GameRoot(exe_dir);
  std::error_code ec;
  if (fs::is_directory(game_root / "data" / "compressed" / "SONGS", ec)) {
    ReserveCloneHeroIds(game_root);
  } else {
    std::fprintf(stderr, "note: Warriors of Rock's files are not in %s: the new songs' ids are not checked against "
                         "the disc's songs\n", Utf8(game_root).c_str());
  }

  std::vector<fs::path> roots;
  std::printf("Reading %zu folder%s into %s\n", folders.size(), folders.size() == 1 ? "" : "s",
              Utf8(library).c_str());
  for (const std::string& f : folders) {
    roots.push_back(PathOf(f));
    std::printf("  %s\n", f.c_str());
  }
  std::signal(SIGINT, OnInterrupt);
  const auto start = std::chrono::steady_clock::now();
  CloneHeroScan how;
  how.drums = drums;
  how.cancel = &g_cancel;
  int last_phase = -1, last_done = -1;
  how.progress = [&](const CloneHeroProgress& p) {
    static const char* const kPhases[] = {"searching the folders", "comparing", "converting"};
    if (p.phase == last_phase && p.done == last_done) return;
    last_phase = p.phase;
    last_done = p.done;
    if (p.total > 0) std::printf("\r  %s: %d/%d   ", kPhases[std::clamp(p.phase, 0, 2)], p.done, p.total);
    else std::printf("\r  %s...   ", kPhases[std::clamp(p.phase, 0, 2)]);
    std::fflush(stdout);
  };
  const CloneHeroResult r = ScanCloneHero(roots, library, how);
  std::printf("\n");
  for (const std::string& m : r.missing) std::printf("  %s is not there: its songs stay as they were\n", m.c_str());
  if (!r.ok) {
    std::fprintf(stderr, "Not read: %s\n", r.error.c_str());
    return 1;
  }
  const double seconds = std::chrono::duration<double>(std::chrono::steady_clock::now() - start).count();
  std::printf("%s in %.1f s: %d songs in the library, %d of them new or changed, %d left out\n",
              r.cancelled ? "Stopped" : "Done", seconds, r.songs, r.converted, r.left_out);
  if (r.left_out) std::printf("  why: ghwor-import songs --list\n");
  return 0;
}

}  // namespace ghwor_import
