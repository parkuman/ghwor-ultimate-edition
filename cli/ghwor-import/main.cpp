// ghwor-import: imports your other Guitar Hero games and your own songs into GHWoR: Ultimate Edition from the command
// line, without the launcher (a Windows program; on Linux it runs under Proton or Wine). It runs the launcher's own
// importers (RecompLauncher's guitar_hero/*_import.cpp) as the launcher's DLC > Import does, writes the game's pack
// into <user data>/Mods/imported-<game> and switches it on in Mods/enabled.txt, where the game reads it at startup
// (src/startup.cpp, ConfigureModPacks).
//
//   ghwor-import --game <id> --source <disc image or extracted folder> [--exe-dir <dir>] [--only <what,...>]
//   ghwor-import --list
//   ghwor-import songs [--folder <dir>]... (the launcher's Custom > Songs: songs.cpp)
//
// <id>: gh3, gha, ghwt, ghm, ghsh, ghvh, gh5, bh, or ghwtde (--source: a folder of GHWT:DE character mods).
// --exe-dir: the folder of GHWoRRecomp; the game's files are read from its assets/ (else the repository's) and the user
// data written to its userdata/, as the game itself does (src/startup.cpp).
// --only: some of characters,instruments,venues,highways,songs (default: all the game has).

#include <algorithm>
#include <atomic>
#include <chrono>
#include <clocale>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <optional>
#include <set>
#include <sstream>
#include <string>
#include <vector>

#include "character_import.h"
#include "common.h"
#include "highway_import.h"
#include "song_import.h"
#include "venue_import.h"

namespace fs = std::filesystem;
using namespace launcher;
using ghwor_import::GameRoot;

namespace {

void Usage() {
  std::fprintf(stderr,
               "usage: ghwor-import --game <id> --source <iso or folder> [--exe-dir <dir>] [--only <what,...>]\n"
               "       ghwor-import --list\n"
               "       ghwor-import songs --help   (your Clone Hero and Rock Band songs)\n"
               "  what: characters,instruments,venues,highways,songs (default: all the game has)\n");
}

const SourceGameInfo* FindGame(const std::string& id) {
  for (const SourceGameInfo& info : SourceGames()) {
    if (id == info.id) return &info;
  }
  return nullptr;
}

// Mods/enabled.txt with `folder` on: the launcher's format (a folder a line, by name, letters in either case together;
// '#' lines kept out), written through a temporary file.
bool SwitchOn(const fs::path& mods, const std::string& folder) {
  std::vector<std::string> on;
  {
    std::ifstream in(mods / "enabled.txt", std::ios::binary);
    std::string line;
    for (int number = 1; std::getline(in, line); ++number) {
      if (number == 1 && line.rfind("\xEF\xBB\xBF", 0) == 0) line.erase(0, 3);
      const size_t begin = line.find_first_not_of(" \t\r");
      if (begin == std::string::npos || line[begin] == '#') continue;
      on.push_back(line.substr(begin, line.find_last_not_of(" \t\r") + 1 - begin));
    }
  }
  if (std::find(on.begin(), on.end(), folder) == on.end()) on.push_back(folder);
  auto lower = [](std::string s) {
    for (char& c : s) c = char(std::tolower(static_cast<unsigned char>(c)));
    return s;
  };
  std::sort(on.begin(), on.end(), [&](const std::string& a, const std::string& b) {
    const std::string la = lower(a), lb = lower(b);
    return la != lb ? la < lb : a < b;
  });
  const fs::path temp = mods / "enabled.txt.tmp";
  {
    std::ofstream out(temp, std::ios::binary | std::ios::trunc);
    out << "# The mod packs on (the launcher's Mods > Packs): a folder of this one a line, in load order.\n";
    for (const std::string& f : on) out << f << "\n";
    if (!out) return false;
  }
  std::error_code ec;
  fs::rename(temp, mods / "enabled.txt", ec);
  return !ec;
}

}  // namespace

int main(int argc, char** argv) {
  // The importers' iswalnum and iswalpha (lyrics, names) see every alphabet, as Windows' do: glibc's "C" locale knows
  // only ASCII. std::filesystem's UTF-8 is the same in either.
  std::setlocale(LC_CTYPE, "C.UTF-8");
  if (argc > 1 && std::strcmp(argv[1], "songs") == 0) return ghwor_import::SongsMain(argc - 1, argv + 1);
  std::string game_id, only;
  fs::path source, exe_dir;
  bool list = false;
  for (int i = 1; i < argc; ++i) {
    const std::string a = argv[i];
    auto value = [&]() -> std::string {
      if (i + 1 >= argc) {
        Usage();
        std::exit(2);
      }
      return argv[++i];
    };
    if (a == "--game") game_id = value();
    else if (a == "--source") source = value();
    else if (a == "--exe-dir") exe_dir = value();
    else if (a == "--only") only = value();
    else if (a == "--list") list = true;
    else {
      Usage();
      return 2;
    }
  }
  if (list) {
    for (const SourceGameInfo& info : SourceGames()) {
      std::printf("%-7s %s (venues %d, highways %d, songs %d)\n", info.id, info.name, VenueCount(info.game),
                  HighwayCount(info.game), SongCount(info.game));
    }
    return 0;
  }
  const SourceGameInfo* info = FindGame(game_id);
  if (!info || source.empty()) {
    Usage();
    return 2;
  }
  if (exe_dir.empty()) exe_dir = fs::current_path();
  exe_dir = fs::absolute(exe_dir);
  const fs::path game_root = GameRoot(exe_dir);
  const fs::path user = exe_dir / "userdata";  // app.user_root, src/startup.cpp
  const fs::path mods = user / "Mods";
  const fs::path wor_archives = game_root / "data" / "pak" / "archive";
  std::error_code ec;
  if (!fs::is_directory(wor_archives, ec)) {
    std::fprintf(stderr, "Warriors of Rock's files are not in %s (its data/pak/archive is missing)\n",
                 game_root.c_str());
    return 1;
  }

  ImportWhat what;
  if (!only.empty()) {
    std::set<std::string> kinds;
    std::stringstream ss(only);
    for (std::string k; std::getline(ss, k, ',');) kinds.insert(k);
    what.characters = kinds.count("characters");
    what.instruments = kinds.count("instruments");
    what.venues = kinds.count("venues");
    what.highways = kinds.count("highways");
    what.songs = kinds.count("songs");
  }
  what.venues = what.venues && VenueCount(info->game);
  what.highways = what.highways && HighwayCount(info->game);
  what.songs = what.songs && SongCount(info->game);
  // As the launcher's: the Highway gallery's default folder, and the game's DLC folder (dlc.h's DlcFolder).
  if (what.highways) what.highway_folder = user / "Highways";
  if (what.songs) what.songs_folder = user / "0000000000000000" / "41560883" / "00000002";

  const auto files = info->game == SourceGame::kGhwtde       ? ModsFolderSource(source)
                     : fs::is_regular_file(source, ec)          ? DiscSource(source)
                                                                : FolderSource(source);
  if (!HasGame(*files, info->game)) {
    std::fprintf(stderr, "%s does not hold %s's files\n", source.c_str(), info->name);
    return 1;
  }
  fs::create_directories(mods, ec);
  const fs::path pack = mods / PackFolderName(info->game);
  std::printf("Importing %s from %s\n  into %s\n", info->name, source.c_str(), pack.c_str());
  const auto start = std::chrono::steady_clock::now();
  std::atomic<bool> cancel{false};
  int last = -1;
  const ImportResult r = ImportCharacters(
      info->game, *files, wor_archives, pack, ImportTexts{},
      [&](int done, int total) {
        const int percent = total ? done * 100 / total : 0;
        if (percent != last) {
          last = percent;
          std::printf("\r  %3d%% (%d/%d)", percent, done, total);
          std::fflush(stdout);
        }
      },
      &cancel, what);
  std::printf("\n");
  for (const std::string& s : r.skipped) std::printf("  left out: %s\n", s.c_str());
  for (const std::string& n : r.notes) std::printf("  %s\n", n.c_str());
  if (!r.ok) {
    std::fprintf(stderr, "Not imported: %s\n", r.error.c_str());
    return 1;
  }
  const double seconds = std::chrono::duration<double>(std::chrono::steady_clock::now() - start).count();
  std::printf("Done in %.0f s: %d looks, %d instrument parts, %d venues (%d with their encore's sound), %d highways, "
              "%d songs; %.1f MB\n",
              seconds, r.characters, r.instruments, r.venues, r.encores, r.highways, r.songs, double(r.bytes) / 1e6);
  if (!SwitchOn(mods, PackFolderName(info->game))) {
    std::fprintf(stderr, "The pack was written but Mods/enabled.txt could not be: add \"%s\" to it\n",
                 PackFolderName(info->game).c_str());
    return 1;
  }
  std::printf("Switched on in %s\n", (mods / "enabled.txt").c_str());
  return 0;
}
