// ghwor - Clone Hero songs played from the player's own folders (local_docs/132).
//
// The library: <app.user_root>\clonehero\library.txt (GH Warriors of Rock Launcher writes it; UTF-8), one block per
// song:
//   [song]
//   id=ch_<hash>            the song's name in the game: its checksum (QBKey) and the stem of its files
//   title=...  artist=...  year=2019  genre=Modern Rock  duration=283  singer=male
//                                  (singers.txt beside library.txt, "<id>=male|female" a line, the player's choice in the
//                                  launcher, is read over it)
//   guitar=4  bass=0  drums=0  vocals=3  band=4   the song list's difficulty bars (0 = no part; vocals: the song has a
//                                  vocal chart, its lyrics sung or spoken, local_docs/152)
//   file=<game path>|<host path>   a file the game opens, served from the host (data\songs\<id>_song.pak.xen)
//                                  (a host path without a drive: beside library.txt, charts\<id>_song.pak.xen)
//   file=<game path>|<host path>|<size>   the same, compressed (charts\<id>_song.pak.z: "GXZ1", the size, raw
//                                  deflate), inflated when the game opens it; <size> the file the game sees
//   stem=<Clone Hero stem>|<host path>   the song's own audio (song, guitar, bass, drums_1 ...): its banks
//                                  data\music\<id>_1/_2/_3/_preview.fsb.xen are made from them (src/clonehero_audio.cpp)
//   stem_part=<stem>|<offset>+<size>,...|<hex>   that audio is a part of the file (a .sng), its bytes masked
//   preview_start=8000  rate=48000  frames=13590129  gain_db=-16.5   the preview's start (ms), the audio's rate and
//                                  length and its gain: given, the files are not opened at the start
//   limit=12x0,3x14,...     the peak limiter's envelope (RecompLauncher's loudness.h): its reduction in tenths of a dB
//                           per 10 ms step, as runs; applied to every bank as it is read (local_docs/155)
//   drum_lanes=4            the drums' lanes: on four the highway has four whatever the kit (src/drums.cpp)
//   double_kick=1           the drums have the second pedal's notes
//   source=rockband         a song of a Rock Band package (local_docs/137): in the list's "Rock Band" source, its
//                           banks made from the one Ogg Vorbis inside the package:
//   package=<host path>  package_size=<bytes>  extents=<offset>+<size>,...   the package and where the Ogg is in it
//   mix=<stem>|<channel>:<left>:<right>,...    the Ogg's channels that play in each stem's place
// Nothing is copied into the game's data: the files are a read-only tree of ours (rex::filesystem::IFileSystemProvider)
// laid over game: before the title loads, so the game finds them where it finds its own disc songs'. A disc song's pak
// is data\compressed\songs\<name>_song.pak.xen (CHNK-compressed, listed in the disc's compress.toc); a song the toc
// lacks is asked for at data\songs\<name>_song.pak.xen, uncompressed (probe P1, local_docs/132); the banks are
// data\music\<name>_1/_2/_3/_preview.fsb.xen.
//
// The songs are disc-like: their props are referenced from gh_songlist_props directly, not from
// download_songlist_props (whose sources, the GH5-era slots among them, are downloaded content the game looks for in a
// content folder), so is_song_downloaded says no and load_songqpak / SongAudioLoad use the disc's paths. Their source
// in gh_songlist has no encryption_type: get_song_encryption_type gives 0 and SAP_Load the loader's scheme 0, GH5's
// (the bank's key made from its file name; local_docs/97).
//
// ghwor.clonehero_songs = false: nothing is added (the game as it ships).
//
// The game finds a struct's component by walking every component (a $global reference without a name is walked too):
// sub_82395C20 (a value by key, the last match), sub_82395A60 (the scripts' "struct.key", the last match), sub_823956F8
// (whether it holds a key, the first match) and sub_82395820 (the unnamed components only). gh_songlist_props refers to
// our props structs, so each lookup of a song walked all our songs: the start (SetupSongtags) and the song list's
// opening were quadratic (10,000 songs: 11 s more at the start, ~3.8 s to open the list; local_docs/149). For our props
// structs the four are answered from maps (GHWoRCloneHeroProps*Hook), with what the walk would give: they hold only
// named struct components.

#include "clonehero_songs.h"

#include "clonehero_audio.h"
#include "clonehero_online.h"
#include "loudness.h"  // RecompLauncher's
#include "clonehero_scores.h"

#include "guest_qb.h"
#include "settings.h"
#include "song_lists.h"
#include "song_search.h"

#include <rex/filesystem/file_system_error.h>
#include <rex/filesystem/file_system_provider.h>
#include <rex/kernel/heap.h>
#include <rex/kernel/thread_state.h>
#include <rex/logging/log_category.h>
#include <rex/ppc/context.h>

#include <algorithm>
#include <array>
#include <atomic>
#include <cctype>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <functional>
#include <map>
#include <mutex>
#include <string>
#include <unordered_map>
#include <unordered_set>
#include <vector>

// stb_image's zlib decoder, for the paks the launcher compresses (its PNG path, which brings it; static: this file's
// own copy).
#define STB_IMAGE_STATIC
#define STB_IMAGE_IMPLEMENTATION
#define STBI_ONLY_PNG
#define STBI_NO_STDIO
#define STBI_NO_LINEAR
#define STBI_NO_HDR
#define STBI_NO_FAILURE_STRINGS
#include "../thirdparty/rexglue-sdk/thirdparty/stb/stb_image.h"

namespace clonehero_songs {
namespace {

using namespace guest_qb;
namespace fs = rex::filesystem;

constexpr uint8_t kTypeGlobalReference = 26;  // $name: a struct's component that brings in a global's components

// The WoR song whose Quickplay+ challenges our songs share (challenge_props: the game's own goals, by part).
constexpr const char* kChallengeSong = "again";

struct Song {
  std::string id;
  std::map<std::string, std::string> fields;
  struct File {
    std::string game_path;
    std::filesystem::path host;
    uint64_t packed_size = 0;  // compressed on the host: the size the game sees (0: as it is)
  };
  std::vector<File> files;
  clonehero_audio::SongAudio audio;  // the song's own audio files (stem=<name>|<path>), its banks made from them
  std::string Get(const std::string& key) const {
    const auto it = fields.find(key);
    return it == fields.end() ? std::string() : it->second;
  }
  int GetInt(const std::string& key, int fallback) const {
    const std::string v = Get(key);
    return v.empty() ? fallback : std::atoi(v.c_str());
  }
};

std::mutex g_mutex;
std::vector<Song> g_songs;  // the library read by CreateProvider, used by Register
std::unordered_set<uint32_t> g_keys;  // their keys (Register)

// Our props structs (clonehero_songlist_props, rockband_songlist_props) and their songs' components by key, made once by
// Register and only read afterwards.
constexpr int kPropsStructs = 2;
std::array<std::atomic<uint32_t>, kPropsStructs> g_props{};
std::array<std::unordered_map<uint32_t, uint32_t>, kPropsStructs> g_props_index;  // the last component of a key
std::array<std::unordered_map<uint32_t, uint32_t>, kPropsStructs> g_props_first;  // the first

std::filesystem::path LibraryPath() {
  return ghwor::SettingValue<std::filesystem::path>("app.user_root", {}) / "clonehero" / "library.txt";
}

// The singers the player chose (GH Warriors of Rock Launcher, Custom > Songs), over the library's own.
void ApplyChosenSingers(const std::filesystem::path& path, std::vector<Song>& songs) {
  std::ifstream in(path, std::ios::binary);
  if (!in) return;
  std::unordered_map<std::string, std::string> chosen;
  std::string line;
  while (std::getline(in, line)) {
    const size_t eq = line.find('=');
    if (eq == std::string::npos) continue;
    const std::string sex = Trim(line.substr(eq + 1));
    if (sex == "male" || sex == "female") chosen[Trim(line.substr(0, eq))] = sex;
  }
  for (Song& song : songs) {
    const auto it = chosen.find(song.id);
    if (it != chosen.end()) song.fields["singer"] = it->second;
  }
}

std::vector<Song> ReadLibrary(const std::filesystem::path& path) {
  std::vector<Song> songs;
  std::ifstream in(path, std::ios::binary);
  std::string line;
  while (std::getline(in, line)) {
    if (line.starts_with("\xEF\xBB\xBF")) line.erase(0, 3);  // a UTF-8 BOM
    line = Trim(line);
    if (line.empty() || line[0] == '#') continue;
    if (line == "[song]") {
      songs.emplace_back();
      continue;
    }
    const size_t eq = line.find('=');
    if (songs.empty() || eq == std::string::npos) continue;
    const std::string key = Trim(line.substr(0, eq));
    const std::string value = Trim(line.substr(eq + 1));
    if (key == "file") {
      const size_t bar = value.find('|');
      if (bar == std::string::npos) continue;
      const size_t size_bar = value.find('|', bar + 1);
#ifdef _WIN32
      const std::u8string host(value.begin() + bar + 1, size_bar == std::string::npos ? value.end() : value.begin() + size_bar);
#else
      // The launcher (and ghwor-import, with its code) writes the path beside the library with Windows' separator,
      // charts\<id>_song.pak.z: a backslash is a letter of a file name on POSIX.
      std::u8string host(value.begin() + bar + 1, size_bar == std::string::npos ? value.end() : value.begin() + size_bar);
      std::replace(host.begin(), host.end(), u8'\\', u8'/');
#endif
      // A path without a drive is beside the library (the launcher's charts\<id>_song.pak.z or .xen).
      Song::File file{value.substr(0, bar), path.parent_path() / std::filesystem::path(host)};
      if (size_bar != std::string::npos) file.packed_size = std::strtoull(value.c_str() + size_bar + 1, nullptr, 10);
      songs.back().files.push_back(std::move(file));
    } else if (key == "stem") {
      const size_t bar = value.find('|');
      if (bar == std::string::npos) continue;
      const std::u8string host(value.begin() + bar + 1, value.end());
      songs.back().audio.stems[value.substr(0, bar)].path = std::filesystem::path(host);
    } else if (key == "stem_part") {
      const size_t bar = value.find('|'), bar2 = bar == std::string::npos ? bar : value.find('|', bar + 1);
      if (bar2 == std::string::npos) continue;
      clonehero_audio::FileSpan& span = songs.back().audio.stems[value.substr(0, bar)];
      span.parts = clonehero_audio::ParseParts(value.substr(bar + 1, bar2 - bar - 1));
      span.mask = clonehero_audio::ParseMask(value.substr(bar2 + 1));
    } else if (key == "package") {
      songs.back().audio.package.path = std::filesystem::path(std::u8string(value.begin(), value.end()));
    } else if (key == "package_size") {
      songs.back().audio.package.size = uint64_t(std::atoll(value.c_str()));
    } else if (key == "extents") {
      songs.back().audio.package.parts = clonehero_audio::ParseParts(value);
    } else if (key == "mix") {
      const size_t bar = value.find('|');
      if (bar == std::string::npos) continue;
      songs.back().audio.package.mixes[value.substr(0, bar)] = clonehero_audio::ParseMix(value.substr(bar + 1));
    } else if (key == "rate") {
      songs.back().audio.rate = uint32_t(std::atoi(value.c_str()));
    } else if (key == "frames") {
      songs.back().audio.frames = uint64_t(std::atoll(value.c_str()));
    } else if (key == "gain_db") {
      songs.back().audio.gain_db = float(std::atof(value.c_str()));
      songs.back().audio.gain_given = true;
    } else if (key == "limit") {
      songs.back().audio.limit = launcher::loudness::EnvelopeFromText(value);
    } else if (key == "preview_start") {
      songs.back().audio.preview_start_ms = uint32_t(std::atoi(value.c_str()));
    } else if (key == "id") {
      songs.back().id = value;
    } else {
      songs.back().fields[key] = value;
    }
  }
  std::erase_if(songs, [](const Song& s) { return s.id.empty(); });
  ApplyChosenSingers(path.parent_path() / "singers.txt", songs);
  return songs;
}

std::string Lower(std::string s) {
  for (char& c : s) c = char(std::tolower(static_cast<unsigned char>(c)));
  return s;
}

// The bytes of a file compressed by the launcher, or none when it is not one of `size` bytes.
std::vector<uint8_t> Inflated(const std::filesystem::path& host, uint64_t size) {
  std::ifstream in(host, std::ios::binary);
  std::vector<char> packed((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
  if (packed.size() < 8 || std::memcmp(packed.data(), "GXZ1", 4) != 0 || size > 0x7FFFFFFF) return {};
  uint32_t stored = 0;
  for (int i = 0; i < 4; ++i) stored |= uint32_t(uint8_t(packed[4 + i])) << (8 * i);
  if (stored != size) return {};
  std::vector<uint8_t> raw(size);
  const int got = stbi_zlib_decode_noheader_buffer(reinterpret_cast<char*>(raw.data()), int(size), packed.data() + 8,
                                                   int(packed.size() - 8));
  if (got != int(size)) return {};
  return raw;
}

// The library's files as a tree: folders made from the paths, each file a host file read where it is.
class LibraryProvider final : public fs::IFileSystemProvider {
 public:
  void AddFile(const std::string& game_path, const std::filesystem::path& host) {
    std::error_code ec;
    const uint64_t size = std::filesystem::file_size(host, ec);
    if (ec) {
      REXLOG_WARN("[clone hero] {} not found: {} left out", host.string(), game_path);
      return;
    }
    for (size_t start = 0; start < game_path.size();) {
      size_t end = game_path.find('\\', start);
      const bool last = end == std::string::npos;
      if (last) end = game_path.size();
      Entry& entry = entries_[Lower(game_path.substr(0, end))];
      entry.path = game_path.substr(0, end);
      entry.name = game_path.substr(start, end - start);
      if (last) {
        entry.size = size;
        entry.open = [host, size]() -> std::unique_ptr<fs::IFileReader> {
          std::FILE* file = _wfopen(host.c_str(), L"rb");
          if (!file) return nullptr;
          return std::make_unique<HostReader>(file, size);
        };
      } else {
        entry.directory = true;
      }
      start = end + 1;
    }
    ++files_;
  }
  // A file compressed by the launcher (`host`: "GXZ1", the size, raw deflate), `size` bytes once inflated: inflated
  // whole at each opening (a song's pak, ~500 KB: a few ms). Not opened here: 100,000 songs start without a look at
  // their files; one gone is told when the game opens it.
  void AddPacked(const std::string& game_path, const std::filesystem::path& host, uint64_t size) {
    AddMade(game_path, size, [host, size, game_path]() -> std::unique_ptr<fs::IFileReader> {
      std::vector<uint8_t> raw = Inflated(host, size);
      if (raw.empty()) {
        REXLOG_WARN("[clone hero] {} could not be read from {}", game_path, host.string());
        return nullptr;
      }
      return std::make_unique<MemoryReader>(std::move(raw));
    });
  }
  // A file made by `open` at each opening, `size` bytes.
  void AddMade(const std::string& game_path, uint64_t size, std::function<std::unique_ptr<fs::IFileReader>()> open) {
    for (size_t start = 0; start < game_path.size();) {
      size_t end = game_path.find('\\', start);
      const bool last = end == std::string::npos;
      if (last) end = game_path.size();
      Entry& entry = entries_[Lower(game_path.substr(0, end))];
      entry.path = game_path.substr(0, end);
      entry.name = game_path.substr(start, end - start);
      if (last) {
        entry.size = size;
        entry.open = std::move(open);
      } else {
        entry.directory = true;
      }
      start = end + 1;
    }
    ++files_;
  }
  int files() const { return files_; }

  rex::Result<fs::FileStat> Stat(std::string_view path) override {
    if (path.empty()) {
      fs::FileStat root;
      root.attributes = fs::FileAttributes::kDirectory;
      return root;
    }
    const auto it = entries_.find(Lower(std::string(path)));
    if (it == entries_.end()) {
      return rex::Err<fs::FileStat>(fs::BuildError(fs::FileSystemError::kNotFound, "not in the Clone Hero library"));
    }
    return Describe(it->second);
  }

  rex::Result<std::vector<fs::FileStat>> List(std::string_view path) override {
    std::vector<fs::FileStat> result;
    const std::string prefix = path.empty() ? std::string() : Lower(std::string(path)) + "\\";
    for (const auto& [key, entry] : entries_) {
      if (key.size() > prefix.size() && key.starts_with(prefix) && key.find('\\', prefix.size()) == std::string::npos) {
        result.push_back(Describe(entry));
      }
    }
    return result;
  }

  rex::Result<std::unique_ptr<fs::IFileReader>> Open(std::string_view path) override {
    const auto it = entries_.find(Lower(std::string(path)));
    if (it == entries_.end() || it->second.directory) {
      return rex::Err<std::unique_ptr<fs::IFileReader>>(
          fs::BuildError(fs::FileSystemError::kNotFound, "not in the Clone Hero library"));
    }
    std::unique_ptr<fs::IFileReader> reader = it->second.open ? it->second.open() : nullptr;
    if (!reader) {
      return rex::Err<std::unique_ptr<fs::IFileReader>>(
          fs::BuildError(fs::FileSystemError::kNotFound, "the Clone Hero library's file is gone"));
    }
    REXLOG_INFO("[clone hero] {} opened", it->second.path);
    return reader;
  }

 private:
  struct Entry {
    std::string name, path;
    bool directory = false;
    uint64_t size = 0;
    std::function<std::unique_ptr<fs::IFileReader>()> open;
  };

  // Bytes in memory read at offsets.
  class MemoryReader final : public fs::IFileReader {
   public:
    explicit MemoryReader(std::vector<uint8_t> data) : data_(std::move(data)) {}
    uint64_t GetSize() const override { return data_.size(); }
    rex::Result<size_t> Read(std::span<uint8_t> buffer, uint64_t offset) override {
      if (offset >= data_.size()) return size_t(0);
      const size_t n = std::min<size_t>(buffer.size(), data_.size() - size_t(offset));
      std::memcpy(buffer.data(), data_.data() + offset, n);
      return n;
    }

   private:
    std::vector<uint8_t> data_;
  };

  // A host file read at offsets, from any thread.
  class HostReader final : public fs::IFileReader {
   public:
    HostReader(std::FILE* file, uint64_t size) : file_(file), size_(size) {}
    ~HostReader() override { std::fclose(file_); }
    uint64_t GetSize() const override { return size_; }
    rex::Result<size_t> Read(std::span<uint8_t> buffer, uint64_t offset) override {
      std::lock_guard lock(mutex_);
      if (offset >= size_) return size_t(0);
      if (_fseeki64(file_, int64_t(offset), SEEK_SET) != 0) {
        return rex::Err<size_t>(fs::BuildError(fs::FileSystemError::kIO, "seek failed"));
      }
      return std::fread(buffer.data(), 1, buffer.size(), file_);
    }

   private:
    std::FILE* file_;
    uint64_t size_;
    std::mutex mutex_;
  };

  static fs::FileStat Describe(const Entry& e) {
    fs::FileStat info;
    info.name = e.name;
    info.path = e.path;
    info.attributes = e.directory ? fs::FileAttributes::kDirectory : fs::FileAttributes::kReadOnly;
    info.size = e.size;
    info.allocation_size = (e.size + fs::kBytesPerSector - 1) / fs::kBytesPerSector * fs::kBytesPerSector;
    info.create_time = info.access_time = info.write_time = 0x01D0000000000000ull;
    return info;
  }

  std::map<std::string, Entry> entries_;  // by the lower-case path
  int files_ = 0;
};

// One song's props, as the disc's (gh6_songlist_props.again's components), its texts as wide strings.
uint32_t SongProps(uint8_t* base, Arena& arena, const Song& song, uint32_t challenges) {
  StructBuilder s(base, arena);
  s.Add(QbKey("allowed_in_quickplay"), kTypeInteger, 1);
  s.Add(QbKey("artist"), kTypeWideString, GuestWideString(base, arena, song.Get("artist")));
  if (!song.Get("album").empty()) {  // the list's details and its search (src/song_search.cpp)
    s.Add(QbKey("album_title"), kTypeWideString, GuestWideString(base, arena, song.Get("album")));
  }
  s.Add(QbKey("checksum"), kTypeName, QbKey(song.id));
  s.Add(QbKey("duration"), kTypeInteger, uint32_t(song.GetInt("duration", 0)));
  s.Add(QbKey("genre"), kTypeName, QbKey(song.Get("genre").empty() ? "Modern Rock" : song.Get("genre")));
  s.Add(QbKey("name"), kTypeString, GuestString(base, arena, song.id));
  s.Add(QbKey("singer"), kTypeName, QbKey(song.Get("singer").empty() ? "male" : song.Get("singer")));
  s.Add(QbKey("title"), kTypeWideString, GuestWideString(base, arena, song.Get("title")));
  s.Add(QbKey("year"), kTypeInteger, uint32_t(song.GetInt("year", 0)));
  for (const char* part : {"guitar", "bass", "vocals", "drums", "band"}) {
    s.Add(QbKey(std::string(part) + "_difficulty_rating"), kTypeInteger, uint32_t(song.GetInt(part, 0)));
  }
  // Without a vocal chart, marked as the disc's instrumentals are (a flag of no name).
  if (!song.GetInt("vocals", 0)) s.Add(0, kTypeName, QbKey("doesnt_support_vocals"));
  s.Add(QbKey("artist_text"), kTypeGlobalReference, QbKey("artist_text_by"));
  s.Add(QbKey("double_kick"), kTypeInteger, uint32_t(song.GetInt("double_kick", 0)));
  s.Add(QbKey("flags"), kTypeInteger, 0);
  s.Add(QbKey("leaderboard"), kTypeInteger, 0);
  s.Add(QbKey("original_artist"), kTypeInteger, 1);
  s.Add(QbKey("thin_fretbar_8note_params_low_bpm"), kTypeInteger, 1);
  s.Add(QbKey("thin_fretbar_8note_params_high_bpm"), kTypeInteger, 150);
  s.Add(QbKey("thin_fretbar_16note_params_low_bpm"), kTypeInteger, 1);
  s.Add(QbKey("thin_fretbar_16note_params_high_bpm"), kTypeInteger, 120);
  // The drum kit's sounds: WoR's generic kit (a song's own kick / snare are paks of its name, data\compressed\pak\
  // <name>_kick.pak.xen, which our songs do not have).
  for (const char* piece : {"cymbal", "drum_kit", "hihat", "kick", "snare", "tom1", "tom2"}) {
    s.Add(QbKey(piece), kTypeString, GuestString(base, arena, "ModernRock"));
  }
  s.Add(QbKey("overall_song_volume"), kTypeFloat, 0);
  if (challenges) s.Add(QbKey("challenge_props"), kTypeStruct, challenges);
  return s.address();
}

}  // namespace

std::shared_ptr<rex::filesystem::IFileSystemProvider> CreateProvider() {
  std::lock_guard lock(g_mutex);
  g_songs.clear();
  if (!ghwor::GetSettings().clonehero_songs.Get()) return nullptr;
  const std::filesystem::path path = LibraryPath();
  std::error_code ec;
  if (!std::filesystem::exists(path, ec)) {
    REXLOG_INFO("[clone hero] no library ({})", path.string());
    return nullptr;
  }
  g_songs = ReadLibrary(path);
  // A Rock Band song whose package is gone or is another one now: left out until the launcher scans again.
  std::erase_if(g_songs, [](const Song& song) {
    const clonehero_audio::PackageAudio& package = song.audio.package;
    if (package.path.empty()) return false;
    std::error_code error;
    const uint64_t size = std::filesystem::file_size(package.path, error);
    if (!error && size == package.size && !package.parts.empty()) return false;
    const std::u8string name = package.path.u8string();
    REXLOG_WARN("[clone hero] {}: its package {} {}: left out", song.id, std::string(name.begin(), name.end()),
                error ? "is not there" : "has changed");
    return true;
  });
  auto provider = std::make_shared<LibraryProvider>();
  for (Song& song : g_songs) {
    for (const Song::File& file : song.files) {
      if (file.packed_size) provider->AddPacked(file.game_path, file.host, file.packed_size);
      else provider->AddFile(file.game_path, file.host);
    }
    if (song.audio.empty()) continue;
    // The launcher's index gives the rate, the length and the gain: the files are not opened at the start.
    const bool known = song.audio.rate && song.audio.frames && song.audio.gain_given;
    if (!known && !clonehero_audio::Measure(song.audio)) {
      REXLOG_WARN("[clone hero] {}: no audio file read, its banks not made", song.id);
      continue;
    }
    using clonehero_audio::Bank;
    for (const auto& [bank, suffix] : {std::pair{Bank::k1, "1"}, std::pair{Bank::k2, "2"}, std::pair{Bank::k3, "3"},
                                       std::pair{Bank::kPreview, "preview"}}) {
      const std::string name = song.id + "_" + suffix;
      const Bank b = bank;
      provider->AddMade("data\\music\\" + name + ".fsb.xen", clonehero_audio::BankSize(song.audio, b),
                        [audio = song.audio, b, name]() { return clonehero_audio::OpenBank(audio, b, name); });
    }
    REXLOG_INFO("[clone hero] {}: {}, {} Hz, {:.1f} s, gain {:+.1f} dB{}", song.id,
                song.audio.package.path.empty() ? std::to_string(song.audio.stems.size()) + " audio files"
                                                : "a Rock Band package's audio",
                song.audio.rate, double(song.audio.frames) / song.audio.rate, song.audio.gain_db,
                song.audio.gain_given ? " (the library's)" : " (measured)");
  }
  REXLOG_INFO("[clone hero] library {}: {} songs, {} files laid over game:", path.string(), g_songs.size(),
              provider->files());
  if (g_songs.empty()) return nullptr;
  return provider;
}

uint32_t SongCount() {
  std::lock_guard lock(g_mutex);
  return uint32_t(g_songs.size());
}

bool IsOwnSong(uint32_t key) {
  std::lock_guard lock(g_mutex);
  return g_keys.contains(key);
}

bool IsOwnSongWithoutVocals(uint32_t key) {
  std::lock_guard lock(g_mutex);
  if (!g_keys.contains(key)) return false;
  for (const Song& song : g_songs) {
    if (QbKey(song.id) == key) return !song.GetInt("vocals", 0);
  }
  return false;
}

std::vector<Chart> Charts() {
  std::lock_guard lock(g_mutex);
  std::vector<Chart> charts;
  charts.reserve(g_songs.size());
  for (const Song& song : g_songs) {
    for (const Song::File& file : song.files) {
      if (!file.game_path.ends_with("_song.pak.xen")) continue;
      charts.push_back({song.id, QbKey(song.id), file.host, file.packed_size});
      break;
    }
  }
  return charts;
}

std::vector<uint8_t> ReadChart(const Chart& chart) {
  if (chart.packed_size) return Inflated(chart.host, chart.packed_size);
  std::ifstream in(chart.host, std::ios::binary);
  return std::vector<uint8_t>((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
}

std::vector<uint32_t> FourLaneSongs() {
  std::lock_guard lock(g_mutex);
  std::vector<uint32_t> keys;
  for (const Song& song : g_songs) {
    if (song.GetInt("drum_lanes", 0) == 4) keys.push_back(QbKey(song.id));
  }
  return keys;
}

int Register(uint8_t* base, rex::kernel::ISystemHeap* memory) {
  std::lock_guard lock(g_mutex);
  if (g_songs.empty() || !base || !memory) return 0;
  const uint32_t size = 4096 + 1024 * uint32_t(g_songs.size());  // a song's props take ~600 bytes
  const uint32_t block = memory->SystemHeapAlloc(size);
  if (!block) return -1;
  Arena arena(base, block, size);
  const uint32_t gh_songlist = GlobalArray(base, "gh_songlist");
  const uint32_t gh_songlist_props = GlobalStruct(base, "gh_songlist_props");
  if (!gh_songlist || !gh_songlist_props) {
    REXLOG_WARN("[clone hero] the game's gh_songlist / gh_songlist_props not found: no song added");
    return -1;
  }
  uint32_t challenges = 0;
  if (const uint32_t disc = GlobalStruct(base, "gh6_songlist_props")) {
    const uint32_t like = Component(base, disc, QbKey(kChallengeSong));
    const uint32_t like_struct = like && base[like + 2] == kTypeStruct ? L32(base, like + 8) : 0;
    const uint32_t c = like_struct ? Component(base, like_struct, QbKey("challenge_props")) : 0;
    challenges = c && base[c + 2] == kTypeStruct ? L32(base, c + 8) : 0;
  }
  // The sources: Clone Hero's songs and Rock Band's, each when it has any.
  struct Source {
    const char *key, *name, *list, *props;  // the library's source=, the list's heading, our globals
  };
  static constexpr Source kSources[] = {{"", "Clone Hero", "clonehero_songlist", "clonehero_songlist_props"},
                                        {"rockband", "Rock Band", "rockband_songlist", "rockband_songlist_props"}};
  for (size_t k = 0; k < std::size(kSources); ++k) {
    const Source& kind = kSources[k];
    StructBuilder props(base, arena);
    std::vector<uint32_t> list;
    for (const Song& song : g_songs) {
      if (song.Get("source") != kind.key) continue;
      props.Add(QbKey(song.id), kTypeStruct, SongProps(base, arena, song, challenges));
      list.push_back(QbKey(song.id));
    }
    if (list.empty()) continue;
    StructBuilder source(base, arena);
    source.Add(QbKey("list"), kTypeName, QbKey(kind.list));
    source.Add(QbKey("props"), kTypeName, QbKey(kind.props));
    source.Add(QbKey("frontend_desc"), kTypeWideString, GuestWideString(base, arena, kind.name));
    source.Add(QbKey("crc"), kTypeName, QbKey(*kind.key ? kind.key : "clonehero"));
    if (arena.failed() ||
        !SetGlobal(base, arena, QbKey(kind.list), kTypeArray, MakeArray(base, arena, kTypeName, list, 0)) ||
        !SetGlobal(base, arena, QbKey(kind.props), kTypeStruct, props.address()) ||
        !AppendToArray(base, arena, gh_songlist, {source.address()}) ||
        !AppendComponent(base, arena, gh_songlist_props, 0, kTypeGlobalReference, QbKey(kind.props))) {
      REXLOG_WARN("[clone hero] the songs' data not made (the arena of {} bytes is full?): no song added", size);
      return -1;
    }
    // Its components by key, the last of a key kept as the walk keeps it (a struct: +4 its first component; a
    // component: +4 its key, +12 the next).
    auto& index = g_props_index[k];
    auto& first = g_props_first[k];
    index.clear();
    first.clear();
    for (uint32_t c = L32(base, props.address() + 4); c; c = L32(base, c + 12)) {
      index[L32(base, c + 4)] = c;
      first.emplace(L32(base, c + 4), c);
    }
    g_props[k].store(props.address(), std::memory_order_release);
    REXLOG_INFO("[clone hero] {} songs in the song list's \"{}\" source", list.size(), kind.name);
  }
  // The lists inside the sources (src/song_lists.cpp): each song's list= line, by its source.
  {
    std::vector<std::string> names;
    for (const Source& kind : kSources) names.push_back(kind.name);
    std::vector<song_lists::Song> places;
    places.reserve(g_songs.size());
    for (const Song& song : g_songs) {
      song_lists::Song place;
      place.checksum = QbKey(song.id);
      place.source = song.Get("source") == "rockband" ? 1 : 0;
      const std::string list = song.Get("list");
      for (size_t a = 0; a <= list.size() && !list.empty();) {
        const size_t b = std::min(list.find('|', a), list.size());
        place.path.push_back(list.substr(a, b - a));
        a = b + 1;
      }
      place.track = song.GetInt("track", 0);
      place.title = song.Get("title");
      places.push_back(std::move(place));
    }
    song_lists::Build(base, memory, names, places);
    std::unordered_map<uint32_t, std::string> charters;
    for (const Song& song : g_songs) charters.emplace(QbKey(song.id), song.Get("charter"));
    song_search::SetCharters(std::move(charters));
  }
  std::map<uint32_t, std::string> ids;
  for (const Song& song : g_songs) {
    ids[QbKey(song.id)] = song.id;
    g_keys.insert(QbKey(song.id));
  }
  clonehero_scores::Init(base, memory, ids);
  clonehero_online::Start();
  return int(g_songs.size());
}

}  // namespace clonehero_songs

using namespace clonehero_songs;

// [[midasm_hook]] 0x82395C20 (hooks/clonehero.toml; the entry of sub_82395C20, a struct's component by key: r3 the struct,
// r4 the key, r5 the type wanted, r6 where the value goes; it returns whether one was found). Our props structs hold
// only struct components (type 10), so the walk finds a key's value only when type 10 is wanted, and never converts it.
namespace {
// Which of our props structs `s` is, or -1.
int OurProps(uint32_t s) {
  for (int k = 0; s && k < kPropsStructs; ++k) {
    if (g_props[k].load(std::memory_order_acquire) == s) return k;
  }
  return -1;
}

uint32_t Find(const std::unordered_map<uint32_t, uint32_t>& map, uint32_t key) {
  const auto it = map.find(key);
  return it == map.end() ? 0 : it->second;
}
}  // namespace

bool GHWoRCloneHeroPropsLookupHook(PPCRegister& r3, PPCRegister& r4, PPCRegister& r5, PPCRegister& r6) {
  const int k = OurProps(r3.u32);
  if (k < 0) return false;
  uint8_t* base = GuestBase();
  if (!base) return false;
  const auto& index = g_props_index[size_t(k)];
  const auto it = index.find(r4.u32);
  uint32_t found = 0;
  if (it != index.end() && r5.u32 == kTypeStruct && base[it->second + 2] == kTypeStruct) {
    S32(base, r6.u32, L32(base, it->second + 8));
    found = 1;
  }
  r3.u64 = found;
  return true;
}

// [[midasm_hook]] 0x82395A60 (the entry of sub_82395A60, the scripts' "struct.key": r3 the struct, r4 the key; it
// returns the last component of the key, or 0).
bool GHWoRCloneHeroPropsFindHook(PPCRegister& r3, PPCRegister& r4) {
  const int k = OurProps(r3.u32);
  if (k < 0) return false;
  r3.u64 = Find(g_props_index[size_t(k)], r4.u32);
  return true;
}

// [[midasm_hook]] 0x823956F8 (the entry of sub_823956F8, whether a struct holds a key: r3 the struct, r4 the key; it
// returns the first component named so, or 0).
bool GHWoRCloneHeroPropsHasHook(PPCRegister& r3, PPCRegister& r4) {
  const int k = OurProps(r3.u32);
  if (k < 0) return false;
  r3.u64 = Find(g_props_first[size_t(k)], r4.u32);
  return true;
}

// [[midasm_hook]] 0x82395820 (the entry of sub_82395820, a key among a struct's unnamed components): ours has none.
bool GHWoRCloneHeroPropsUnnamedHook(PPCRegister& r3) {
  if (OurProps(r3.u32) < 0) return false;
  r3.u64 = 0;
  return true;
}

// [[midasm_hook]] 0x82537254 (sub_825371B8, a pool of the engine made from its table, at its bl sub_823D0570: r4 its item
// size, r5 its count, r6 its name, r8 its memory, 0: the constructor takes count x size bytes of the bottom-up heap).
// The song list builds ~25 script components and ~1.2 structs a song while it is open (local_docs/149); past the pools'
// 80,000 and 60,000 they came from the bottom-up heap, which walks a sorted list at each free (leaving a list of 10,000
// songs took 1.5 s) and has ~70 MiB free (a list of ~50,000 songs would not fit). Both pools grow with the player's own
// songs (30 and 3 a song) and take their memory from the guest's unused virtual memory (the 0x40000000 heap, as
// src/game_memory.cpp's heaps), outside the game's block: 100,000 songs ~50 MB there. Without that memory they grow
// for up to 10,000 songs in the game's block, as before.
void GHWoRScriptPoolSizeHook(PPCRegister& r4, PPCRegister& r5, PPCRegister& r6, PPCRegister& r8) {
  constexpr uint32_t kComponentPoolName = 0x8201ED30;  // "Script::CComponent" in the image
  constexpr uint32_t kStructPoolName = 0x8201E954;     // "Script::CStruct"
  const uint32_t per_song = r6.u32 == kComponentPoolName ? 30 : r6.u32 == kStructPoolName ? 3 : 0;
  const uint32_t songs = SongCount();
  if (!per_song || !songs || r8.u32) return;
  const uint64_t count = uint64_t(r5.u32) + uint64_t(per_song) * songs;
  const uint64_t bytes = count * r4.u32;
  uint32_t address = 0;
  rex::kernel::ThreadState* thread = rex::kernel::ThreadState::Get();
  rex::kernel::GuestAddressSpace* space = thread ? thread->GetAddressSpace() : nullptr;
  auto* heap = space ? space->LookupHeap(0x40000000) : nullptr;
  const uint32_t rounded = uint32_t((bytes + 0xFFFF) & ~uint64_t(0xFFFF));
  if (heap && bytes < 0x20000000 &&
      heap->Alloc(rounded, 0x10000, rex::kernel::kMemoryAllocationReserve | rex::kernel::kMemoryAllocationCommit,
                  rex::kernel::kMemoryProtectRead | rex::kernel::kMemoryProtectWrite, false, &address)) {
    REXLOG_INFO("[clone hero] pool {}: {} instead of {} ({} songs of the player's own), {:.1f} MB of virtual memory at "
                "{:08X}", r6.u32 == kComponentPoolName ? "Script::CComponent" : "Script::CStruct", count, r5.u32, songs,
                rounded / 1e6, address);
    r5.u64 = count;
    r8.u64 = address;
    return;
  }
  const uint32_t in_block = r5.u32 + per_song * std::min<uint32_t>(songs, 10000);
  REXLOG_WARN("[clone hero] pool {}: no {} bytes of virtual memory; {} instead of {} in the game's block", r6.u32, rounded,
              in_block, r5.u32);
  r5.u64 = in_block;
}

namespace {
// The songs of the sources in an array global of sources (gh_songlist's: each a struct whose "list" names an array
// global of song keys), as sub_821E2438 counts them; a source without its list counts none.
uint32_t SourceSongs(const uint8_t* base, uint32_t sources_key) {
  const uint32_t node = GlobalNode(base, sources_key);
  if (!node || base[node + 2] != kTypeArray) return 0;
  uint32_t total = 0;
  for (const uint32_t source : ArrayStructs(base, L32(base, node + 12))) {
    const uint32_t list = Component(base, source, QbKey("list"));
    const uint32_t songs = list ? GlobalNode(base, L32(base, list + 8)) : 0;
    if (songs && base[songs + 2] == kTypeArray) total += L32(base, L32(base, songs + 12) + 4);
  }
  return total;
}
}  // namespace

// [[midasm_hook]] 0x821E2684 (sub_821E2638, the scripts' song by index, before its bl sub_821E2438: r4 the index).
// sub_821E2438 walks gh_songlist's sources and then those of the global 0x034DD44C for the index-th song. A script
// asks it once at each start for a song picked at random, and with a library past ~65,000 songs the index it computes
// can come out negative (as unsigned, past every list: 4294965403 in a run with 100,000 songs), and the walk read a
// missing list (a crash at the start about one time in two; local_docs/149). An index past every song is taken modulo
// their count, so it still names one.
void GHWoRSongIndexHook(PPCRegister& r4) {
  const uint8_t* base = GuestBase();
  if (!base) return;
  const uint32_t total = SourceSongs(base, QbKey("gh_songlist")) + SourceSongs(base, 0x034DD44C);
  if (!total || r4.u32 < total) return;
  REXLOG_INFO("[clone hero] a song by index {} of {} songs: {} taken", r4.u32, total, r4.u32 % total);
  r4.u64 = r4.u32 % total;
}

namespace {
// The small pools' extra elements a 1,000 songs of the player's own, by item size (4, 8, ..., 128 bytes). Measured with
// 100,000 songs and the song list open (local_docs/149): about 0.46 a song of 12 bytes, 0.98 of 16, 1.05 of 20 and of
// 24, 0.9 of 40 and of 44, a few of the rest; an allocation goes to the next pool when its own is full, so a size
// a little short spills into the next. About 20 % above what was seen.
constexpr uint32_t kSmallPoolPer1000[32] = {0, 100, 600, 1200, 1300, 1300, 600, 200, 100, 1200, 1200, 200, 200, 200, 0, 200,
                                            0, 100, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0};
}  // namespace

// [[midasm_hook]] 0x823927F8 (sub_823926D8, the engine's small pools of 4 to 128 bytes: r28 their 32 counts, from the
// scripts' array, before the region's size is summed). Each count grows with the player's own songs.
void GHWoRSmallPoolCountsHook(PPCRegister& r28) {
  const uint32_t songs = SongCount();
  uint8_t* base = GuestBase();
  if (!songs || !base) return;
  for (uint32_t i = 0; i < 32; ++i) {
    const uint32_t count = L32(base, r28.u32 + 4 * i);
    if (count) S32(base, r28.u32 + 4 * i, count + uint32_t(uint64_t(kSmallPoolPer1000[i]) * songs / 1000));
  }
}

// [[midasm_hook]] 0x823928F8 (sub_823926D8, the bl sub_82392380 that takes the small pools' region, r4 its size, from
// the bottom-up heap): with songs of the player's own, the region is taken from the guest's unused virtual memory
// instead, contiguous as the pools' lookup wants (sub_82391338: the region's bounds, then a binary search).
bool GHWoRSmallPoolRegionHook(PPCRegister& r3, PPCRegister& r4) {
  if (!SongCount()) return false;
  rex::kernel::ThreadState* thread = rex::kernel::ThreadState::Get();
  rex::kernel::GuestAddressSpace* space = thread ? thread->GetAddressSpace() : nullptr;
  auto* heap = space ? space->LookupHeap(0x40000000) : nullptr;
  const uint32_t rounded = (r4.u32 + 0xFFFF) & ~0xFFFFu;
  uint32_t address = 0;
  if (!heap || !heap->Alloc(rounded, 0x10000, rex::kernel::kMemoryAllocationReserve | rex::kernel::kMemoryAllocationCommit,
                            rex::kernel::kMemoryProtectRead | rex::kernel::kMemoryProtectWrite, false, &address)) {
    REXLOG_WARN("[clone hero] the small pools: no {} bytes of virtual memory; in the game's block", rounded);
    return false;
  }
  REXLOG_INFO("[clone hero] the small pools: {:.1f} MB of virtual memory at {:08X}", rounded / 1e6, address);
  r3.u64 = address;
  return true;
}
