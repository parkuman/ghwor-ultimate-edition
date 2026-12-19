// The instruments a player chooses for an imported character in the Rocker Creator (imported_edits.h; local_docs/101
// "The build (code only)").
//
// Why not in the save: the probe of local_docs/101 made our profiles `saved` ones and the game crashed (a fixed
// presetcars pool sized for WoR's own Guitar Heroes, and existing saves have no tag for ours). They stay constant, so a
// save is the same with or without the packs (GHWoRImportedChecksumHook). A constant profile (sub_821D03B0's class,
// vtable 0x82005220) keeps one struct for every savegame at +8 (the element of our imported_profiles_N) and its Set
// (vtable +12, 0x8247F680) is a bare blr: CharacterProfileSetStruct (sub_821CE160) does nothing for it. Our scripts
// (src/imported_scripts.cpp) let the game's own editor run for our characters as for its Guitar Heroes (name, Instrument,
// Save and exit); when it saves, GHWoRImportedProfileSetHook, at that Set's call, reads the new appearance and:
//   - keeps its instruments: each instrument (cas_parts.qb's instrument_part_sets: guitar, bass, drum, vocals; the
//     editor sets or clears every part of one at once) whose parts differ from the character's built appearance is
//     written to our file, all of its parts; an appearance whose instruments are all the built ones takes the entry
//     away (Restablecer: our restore_custom_musician_parts hands the built appearance back);
//   - gives the character that appearance for the session: the built appearance with the stored instruments' parts,
//     made in guest memory and put in the profile struct's `appearance` (CharacterProfileGetStruct copies from it).
// At the next start AddCharacters builds each character the same way (Appearance), so the session and a restart agree.
//
// The file: <root>\41560883\imported_character_instruments.txt, <root> the launcher profile's folder (the SDK's
// profile_root, where that profile's saves are) or, without one, the user data folder. One set for the profile, not
// per savegame: a constant profile has one appearance for every savegame (guests share the profile's, as they share
// its saves). Text, written by the game:
//   [<character id>]                   as the definitions name it (GH3_Axel_1)
//   <part> <value>                     a part of a changed instrument (CAS_Guitar_Body ...), "-" when it has none
// Values in a typed form of the game's script data, exact (names as their keys):
//   i<int>  f<float bits>  n<name key>  q<localized key>  s"bytes"  w"text"  p<x>,<y>  v<x>,<y>,<z>
//   {<key>=<value> ...}  [<element type> <value> ...]     (hex: 8 digits a word, 2 the array's element type)
// A character whose pack is off keeps its entry (written back as it was read), a part the game no longer has is
// GHWoRCasLookupMissHook's stand-in, as a saved appearance's.

#include "imported_edits.h"

#include "settings.h"
#include <rex/kernel/heap.h>
#include <rex/kernel/title_runtime.h>
#include <rex/logging/log_category.h>
#include <rex/path_settings.h>
#include <rex/ppc/context.h>
#include <rex/string/text.h>

#include <algorithm>
#include <array>
#include <atomic>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <format>
#include <fstream>
#include <map>
#include <mutex>
#include <optional>
#include <string>
#include <string_view>
#include <system_error>
#include <utility>
#include <vector>

#include "guest_qb.h"


namespace imported_edits {
namespace {

using namespace guest_qb;

constexpr uint8_t kTypePair = 5;
constexpr uint8_t kTypeGlobalRef = 26;  // a component naming a global ($x): the global's value (sub_82398B78's rule)
constexpr uint8_t kTypeBase = 27;       // a struct's base: its value points to the base struct's pointer, whose
                                        // components count where the struct has none of that name (sub_823991E8)
constexpr uint32_t kConstantProfileVtable = 0x82005220;
constexpr int kMaxDepth = 24;
constexpr uint32_t kMaxComponents = 4096, kMaxItems = 65536, kMaxText = 4096;

constexpr char kTitleFolder[] = "41560883";  // the game's title ID, the SDK's folder for its settings
constexpr char kFileName[] = "imported_character_instruments.txt";

// The instruments' parts (cas_parts.qb's instrument_part_sets, also the editor's lists: guitar, bass, drum, vocals).
// The editor changes an instrument whole (set_instrument_preset_into_current_appearance sets or clears every part of
// the instrument's list), so an instrument is what is kept or not.
struct Instrument {
  const char* name;
  std::vector<const char*> parts;
};
const std::array<Instrument, 4>& Instruments() {
  static const std::array<Instrument, 4> instruments = {{
      {"guitar",
       {"CAS_Guitar_Body", "CAS_Guitar_Neck", "CAS_Guitar_Head", "CAS_Guitar_Pickguards", "CAS_Guitar_Bridges",
        "CAS_Guitar_Knobs", "CAS_Guitar_Pickups", "CAS_Guitar_Misc", "CAS_Guitar_Strings", "cas_full_guitar"}},
      {"bass",
       {"CAS_Bass_Body", "CAS_Bass_Neck", "CAS_Bass_Head", "CAS_Bass_Pickguards", "CAS_Bass_Bridges", "CAS_Bass_Knobs",
        "CAS_Bass_Pickups", "CAS_Bass_Misc", "CAS_Bass_Strings", "cas_full_bass"}},
      {"drum", {"CAS_Drums", "CAS_Drums_Sticks"}},
      {"vocals", {"CAS_Mic", "CAS_Mic_Stand"}},
  }};
  return instruments;
}

// A part's name as the file writes it, by its key (case as the game's lists have it); empty when not an instrument's.
std::string PartName(uint32_t key) {
  for (const Instrument& instrument : Instruments()) {
    for (const char* part : instrument.parts) {
      if (QbKey(part) == key) return part;
    }
  }
  return {};
}

// --- the game's script data as a host value, and back ---------------------------------------------------------------

// A struct's component: (key, value). A struct of its own, not std::pair: Value holds a vector of them while it is still
// incomplete, which std::vector allows but std::pair's traits do not (libstdc++ 16 rejects it).
struct Value;
struct Field;
struct Value {
  uint8_t type = 0;
  uint32_t word = 0;                                // an integer, a float's bits, a name's or localized key
  std::vector<uint32_t> floats;                     // a pair's two, a vector's three (bits)
  std::string bytes;                                // a string
  std::u16string wide;                              // a wide string
  std::vector<Field> fields;   // a struct's components (0: an unnamed one)
  uint8_t element_type = 0;                         // an array's
  std::vector<Value> items;
};

struct Field {
  uint32_t first = 0;
  Value second;
};

bool ReadValue(const uint8_t* base, uint8_t type, uint32_t word, Value& v, int depth);
std::string Canonical(const Value& v);

// A struct's components as the game sees them: its own, then a base's where the struct has none of that name.
bool ReadStruct(const uint8_t* base, uint32_t s, std::vector<Field>& fields, int depth) {
  if (depth > kMaxDepth) return false;
  if (!s) return true;
  std::vector<uint32_t> bases;
  uint32_t guard = 0;
  for (uint32_t c = L32(base, s + 4); c; c = L32(base, c + 12)) {
    if (++guard > kMaxComponents) return false;
    const uint8_t type = base[c + 2];
    const uint32_t key = L32(base, c + 4), word = L32(base, c + 8);
    if (type == kTypeBase) {
      if (word && L32(base, word)) bases.push_back(L32(base, word));
      continue;
    }
    Value v;
    if (!ReadValue(base, type, word, v, depth + 1)) return false;
    fields.emplace_back(key, std::move(v));
  }
  for (uint32_t b : bases) {
    std::vector<Field> more;
    if (!ReadStruct(base, b, more, depth + 1)) return false;
    for (auto& f : more) {
      const bool have = std::any_of(fields.begin(), fields.end(), [&](const auto& g) {
        return f.first ? g.first == f.first : g.first == 0 && Canonical(g.second) == Canonical(f.second);
      });
      if (!have) fields.push_back(std::move(f));
    }
  }
  return true;
}

bool ReadValue(const uint8_t* base, uint8_t type, uint32_t word, Value& v, int depth) {
  if (depth > kMaxDepth) return false;
  // $x: the global's value, through globals that name another (a script, or a global not there, is not data).
  for (int hops = 0; type == kTypeGlobalRef; ++hops) {
    const uint32_t node = hops < 8 ? GlobalNode(base, word) : 0;
    if (!node) return false;
    type = base[node + 2];
    word = L32(base, node + 12);
    if (type == kTypeScript) return false;
  }
  v.type = type;
  switch (type) {
    case kTypeInteger:
    case kTypeFloat:
    case kTypeName:
    case kTypeLocalized:
      v.word = word;
      return true;
    case kTypeString:
      for (uint32_t i = 0; word && i < kMaxText; ++i) {
        const char c = char(base[word + i]);
        if (!c) return true;
        v.bytes.push_back(c);
      }
      return !word;
    case kTypeWideString:
      for (uint32_t i = 0; word && i < kMaxText; ++i) {
        const char16_t c = char16_t((base[word + 2 * i] << 8) | base[word + 2 * i + 1]);
        if (!c) return true;
        v.wide.push_back(c);
      }
      return !word;
    case kTypePair:
    case kTypeVector:
      if (!word) return false;
      for (uint32_t i = 0; i < (type == kTypePair ? 2u : 3u); ++i) v.floats.push_back(L32(base, word + 4 + 4 * i));
      return true;
    case kTypeStruct:
      return ReadStruct(base, word, v.fields, depth);
    case kTypeArray: {
      const uint32_t count = word ? L32(base, word + 4) : 0;
      if (count > kMaxItems) return false;
      const uint8_t element = count ? base[word + 2] : 0;
      for (uint32_t i = 0; i < count; ++i) {
        const uint32_t e = count == 1 ? L32(base, word + 8) : L32(base, L32(base, word + 8) + 4 * i);
        Value item;
        if (!ReadValue(base, element, e, item, depth + 1)) return false;
        if (!v.items.empty() && item.type != v.items[0].type) return false;
        v.items.push_back(std::move(item));
      }
      v.element_type = v.items.empty() ? 0 : v.items[0].type;
      return true;
    }
    default:
      return false;  // nothing an appearance holds; not kept rather than kept wrong
  }
}

std::string Hex(uint32_t word) {
  char text[9];
  std::snprintf(text, sizeof(text), "%08X", word);
  return text;
}

// The text form (the file's), the struct's components in their order; `sorted` puts them in one order whatever the
// game's was (Canonical: two appearances alike).
void Write(const Value& v, std::string& out, bool sorted) {
  switch (v.type) {
    case kTypeInteger:
      out += 'i' + std::to_string(int32_t(v.word));
      return;
    case kTypeFloat:
      out += 'f' + Hex(v.word);
      return;
    case kTypeName:
      out += 'n' + Hex(v.word);
      return;
    case kTypeLocalized:
      out += 'q' + Hex(v.word);
      return;
    case kTypeString:
      out += "s\"";
      for (char c : v.bytes) {
        const uint8_t u = uint8_t(c);
        if (u < 0x20 || u >= 0x7F || c == '"' || c == '\\') {
          char esc[5];
          std::snprintf(esc, sizeof(esc), "\\x%02X", u);
          out += esc;
        } else {
          out += c;
        }
      }
      out += '"';
      return;
    case kTypeWideString:
      out += "w\"";
      for (char16_t c : v.wide) {
        if (c < 0x20 || c >= 0x7F || c == u'"' || c == u'\\') {
          char esc[7];
          std::snprintf(esc, sizeof(esc), "\\u%04X", unsigned(c));
          out += esc;
        } else {
          out += char(c);
        }
      }
      out += '"';
      return;
    case kTypePair:
    case kTypeVector:
      out += v.type == kTypePair ? 'p' : 'v';
      for (size_t i = 0; i < v.floats.size(); ++i) out += (i ? "," : "") + Hex(v.floats[i]);
      return;
    case kTypeStruct: {
      std::vector<std::string> fields;
      for (const auto& [key, value] : v.fields) {
        std::string f = Hex(key) + '=';
        Write(value, f, sorted);
        fields.push_back(std::move(f));
      }
      if (sorted) std::sort(fields.begin(), fields.end());
      out += '{';
      for (const std::string& f : fields) out += ' ' + f;
      out += " }";
      return;
    }
    case kTypeArray: {
      char head[4];
      std::snprintf(head, sizeof(head), "[%02X", unsigned(v.element_type));
      out += head;
      for (const Value& item : v.items) {
        out += ' ';
        Write(item, out, sorted);
      }
      out += " ]";
      return;
    }
    default:
      return;
  }
}

std::string Text(const Value& v) {
  std::string out;
  Write(v, out, false);
  return out;
}

std::string Canonical(const Value& v) {
  std::string out;
  Write(v, out, true);
  return out;
}

// The text form read back.
class Parser {
 public:
  explicit Parser(std::string_view s) : s_(s) {}

  bool Whole(Value& v) {
    if (!Read(v, 0)) return false;
    Skip();
    return at_ == s_.size();
  }

 private:
  void Skip() {
    while (at_ < s_.size() && (s_[at_] == ' ' || s_[at_] == '\t' || s_[at_] == '\r')) ++at_;
  }
  bool HexWord(uint32_t& out, int digits = 8) {
    if (at_ + digits > s_.size()) return false;
    out = 0;
    for (int i = 0; i < digits; ++i) {
      const char c = s_[at_++];
      const int d = c >= '0' && c <= '9' ? c - '0' : c >= 'A' && c <= 'F' ? c - 'A' + 10 : c >= 'a' && c <= 'f' ? c - 'a' + 10 : -1;
      if (d < 0) return false;
      out = (out << 4) | uint32_t(d);
    }
    return true;
  }
  bool Quoted(std::u16string& out) {
    if (at_ >= s_.size() || s_[at_++] != '"') return false;
    while (at_ < s_.size()) {
      const char c = s_[at_++];
      if (c == '"') return true;
      if (c != '\\') {
        out.push_back(char16_t(uint8_t(c)));
        continue;
      }
      if (at_ >= s_.size()) return false;
      const char kind = s_[at_++];
      uint32_t code = 0;
      if ((kind != 'x' || !HexWord(code, 2)) && (kind != 'u' || !HexWord(code, 4))) return false;
      out.push_back(char16_t(code));
    }
    return false;
  }
  bool Read(Value& v, int depth) {
    Skip();
    if (depth > kMaxDepth || at_ >= s_.size()) return false;
    const char kind = s_[at_++];
    switch (kind) {
      case 'i': {
        size_t end = at_;
        if (end < s_.size() && s_[end] == '-') ++end;
        while (end < s_.size() && s_[end] >= '0' && s_[end] <= '9') ++end;
        const std::string digits(s_.substr(at_, end - at_));
        if (digits.empty() || digits == "-") return false;
        v.type = kTypeInteger;
        v.word = uint32_t(int32_t(std::strtoll(digits.c_str(), nullptr, 10)));
        at_ = end;
        return true;
      }
      case 'f':
      case 'n':
      case 'q':
        v.type = kind == 'f' ? kTypeFloat : kind == 'n' ? kTypeName : kTypeLocalized;
        return HexWord(v.word);
      case 's':
      case 'w': {
        std::u16string text;
        if (!Quoted(text)) return false;
        v.type = kind == 's' ? kTypeString : kTypeWideString;
        if (kind == 'w') {
          v.wide = std::move(text);
        } else {
          for (char16_t c : text) {
            if (c > 0xFF) return false;
            v.bytes.push_back(char(c));
          }
        }
        return true;
      }
      case 'p':
      case 'v':
        v.type = kind == 'p' ? kTypePair : kTypeVector;
        for (int i = 0; i < (kind == 'p' ? 2 : 3); ++i) {
          uint32_t bits = 0;
          if ((i && (at_ >= s_.size() || s_[at_++] != ',')) || !HexWord(bits)) return false;
          v.floats.push_back(bits);
        }
        return true;
      case '{':
        v.type = kTypeStruct;
        for (;;) {
          Skip();
          if (at_ >= s_.size()) return false;
          if (s_[at_] == '}') {
            ++at_;
            return true;
          }
          uint32_t key = 0;
          if (!HexWord(key) || at_ >= s_.size() || s_[at_++] != '=') return false;
          Value field;
          if (!Read(field, depth + 1)) return false;
          v.fields.emplace_back(key, std::move(field));
        }
      case '[': {
        uint32_t element = 0;
        if (!HexWord(element, 2)) return false;
        v.type = kTypeArray;
        v.element_type = uint8_t(element);
        for (;;) {
          Skip();
          if (at_ >= s_.size()) return false;
          if (s_[at_] == ']') {
            ++at_;
            return true;
          }
          Value item;
          if (!Read(item, depth + 1) || item.type != v.element_type) return false;
          v.items.push_back(std::move(item));
        }
      }
      default:
        return false;
    }
  }

  std::string_view s_;
  size_t at_ = 0;
};

// The guest memory a value takes when made (Build), at most.
uint32_t Size(const Value& v) {
  switch (v.type) {
    case kTypeString:
      return (uint32_t(v.bytes.size()) + 1 + 3) & ~3u;
    case kTypeWideString:
      return (2 * (uint32_t(v.wide.size()) + 1) + 3) & ~3u;
    case kTypePair:
      return 12;
    case kTypeVector:
      return 16;
    case kTypeStruct: {
      uint32_t size = 8;
      for (const auto& f : v.fields) size += 16 + Size(f.second);
      return size;
    }
    case kTypeArray: {
      uint32_t size = 12 + (v.items.size() > 1 ? 4 * uint32_t(v.items.size()) : 0);
      for (const Value& item : v.items) size += Size(item);
      return size;
    }
    default:
      return 0;
  }
}

// The value made in guest memory, as the game's loaded data holds it: its word (an immediate, or the address of what it
// points to). `empty_word` is an empty array's first word (the game's own empty arrays').
uint32_t Build(uint8_t* base, Arena& arena, const Value& v, uint32_t empty_word) {
  switch (v.type) {
    case kTypeString:
      return GuestString(base, arena, v.bytes);
    case kTypeWideString: {
      const uint32_t a = arena.Alloc(2 * (uint32_t(v.wide.size()) + 1));
      for (size_t i = 0; a && i < v.wide.size(); ++i) {
        base[a + 2 * i] = uint8_t(v.wide[i] >> 8);
        base[a + 2 * i + 1] = uint8_t(v.wide[i]);
      }
      return a;
    }
    case kTypePair:
    case kTypeVector: {
      const uint32_t a = arena.Alloc(4 + 4 * uint32_t(v.floats.size()));
      if (!a) return 0;
      S32(base, a, 0x00010000);
      for (size_t i = 0; i < v.floats.size(); ++i) S32(base, a + 4 + 4 * uint32_t(i), v.floats[i]);
      return a;
    }
    case kTypeStruct: {
      StructBuilder s(base, arena);
      for (const auto& [key, field] : v.fields) s.Add(key, field.type, Build(base, arena, field, empty_word));
      return s.address();
    }
    case kTypeArray: {
      std::vector<uint32_t> words;
      for (const Value& item : v.items) words.push_back(Build(base, arena, item, empty_word));
      return MakeArray(base, arena, v.element_type, words, empty_word);
    }
    default:
      return v.word;
  }
}

uint32_t EmptyArrayWord(const uint8_t* base) {
  const uint32_t locked = GlobalArray(base, "Preset_Musician_Profiles_Locked");
  return locked && L32(base, locked + 4) == 0 ? L32(base, locked) : 0x00010000;
}

// --- the stored choices and the characters ---------------------------------------------------------------------------

// A struct's component by name as the game sees it (its own, else its base's): its type and word, type 0 when it has
// none.
std::pair<uint8_t, uint32_t> Find(const uint8_t* base, uint32_t s, uint32_t key, int depth = 0) {
  if (!s || depth > kMaxDepth) return {0, 0};
  std::vector<uint32_t> bases;
  uint32_t guard = 0;
  for (uint32_t c = L32(base, s + 4); c && ++guard <= kMaxComponents; c = L32(base, c + 12)) {
    const uint8_t type = base[c + 2];
    if (type == kTypeBase) {
      const uint32_t word = L32(base, c + 8);
      if (word && L32(base, word)) bases.push_back(L32(base, word));
    } else if (L32(base, c + 4) == key) {
      return {type, L32(base, c + 8)};
    }
  }
  for (uint32_t b : bases) {
    if (const auto found = Find(base, b, key, depth + 1); found.first) return found;
  }
  return {0, 0};
}

// An instrument's parts in an appearance: each part's text, "-" for none (exact: what the file keeps; sorted: what is
// compared).
struct InstrumentParts {
  std::vector<std::string> exact, sorted;
};

// The instruments' parts of the guest appearance struct `appearance` (only those are read: nothing else of it can keep
// them from being kept); nullopt when one holds a value of a kind an appearance does not (named in `error`).
std::optional<std::vector<InstrumentParts>> PartsOf(const uint8_t* base, uint32_t appearance, std::string& error) {
  std::vector<InstrumentParts> out;
  for (const Instrument& instrument : Instruments()) {
    InstrumentParts parts;
    for (const char* name : instrument.parts) {
      const auto [type, word] = Find(base, appearance, QbKey(name));
      if (!type) {
        parts.exact.push_back("-");
        parts.sorted.push_back("-");
        continue;
      }
      Value v;
      if (!ReadValue(base, type, word, v, 0)) {
        error = std::string("its ") + name + " not read";
        return std::nullopt;
      }
      parts.exact.push_back(Text(v));
      parts.sorted.push_back(Canonical(v));
    }
    out.push_back(std::move(parts));
  }
  return out;
}

// A component's struct (a $global followed), 0 when it is not one.
uint32_t StructOf(const uint8_t* base, std::pair<uint8_t, uint32_t> component) {
  auto [type, word] = component;
  for (int hops = 0; type == kTypeGlobalRef && hops < 8; ++hops) {
    const uint32_t node = GlobalNode(base, word);
    if (!node) return 0;
    type = base[node + 2];
    word = L32(base, node + 12);
  }
  return type == kTypeStruct ? word : 0;
}

// A character's entry in the file: its id as written, its lines (part name, value text), in their order.
struct Entry {
  std::string id;
  std::vector<std::pair<std::string, std::string>> lines;
};

// A character the player can edit.
struct Target {
  std::string id;
  uint32_t built = 0;     // its appearance as the definitions make it
  uint32_t profile = 0;   // its profile struct (imported_profiles_N's element)
  std::vector<InstrumentParts> built_parts;
};

std::mutex g_mutex;
std::filesystem::path g_file;               // empty: nowhere to keep them (the choices last the session)
std::vector<Entry> g_entries;               // the file's, in its order (ones of characters not here too)
std::map<uint32_t, Target> g_targets;       // by QbKey(id)

Entry* FindEntry(uint32_t key) {
  for (Entry& e : g_entries) {
    if (QbKey(e.id) == key) return &e;
  }
  return nullptr;
}

std::filesystem::path FilePath() {
  std::filesystem::path root = ghwor::SettingValue<std::filesystem::path>("kernel.profile_root", {});
  if (root.empty()) {
    root = REX_PATHS().user_root.Get();
  }
  return root.empty() ? std::filesystem::path() : root / kTitleFolder / kFileName;
}

bool WriteFile() {
  if (g_file.empty()) return false;
  std::string text =
      "# GH Warriors of Rock: the instruments chosen in the Rocker Creator for imported characters. Written by the\n"
      "# game (src/imported_edits.cpp), not part of the save: a [character id] block, then the parts of each\n"
      "# instrument the player changed (\"-\" when it has none).\n";
  for (const Entry& e : g_entries) {
    text += "\n[" + e.id + "]\n";
    for (const auto& [part, value] : e.lines) text += part + ' ' + value + '\n';
  }
  std::error_code ec;
  std::filesystem::create_directories(g_file.parent_path(), ec);
  std::filesystem::path temp = g_file;
  temp += ".tmp";
  {
    std::ofstream f(temp, std::ios::binary | std::ios::trunc);
    if (!f || !f.write(text.data(), std::streamsize(text.size()))) return false;
  }
  std::filesystem::rename(temp, g_file, ec);
  if (ec) {
    std::filesystem::remove(temp, ec);
    return false;
  }
  return true;
}

// The appearance `built` with an entry's instruments: each line's part taken out, set when it has a value. 0 with
// `error` when a line cannot be read or there is no guest memory.
uint32_t MakeAppearance(uint8_t* base, rex::kernel::ISystemHeap* memory, uint32_t built, const Entry& entry,
                        std::string& error) {
  std::vector<Field> parts;
  std::vector<uint32_t> drop;
  uint32_t size = 64;
  for (const auto& [part, text] : entry.lines) {
    const uint32_t key = QbKey(part);
    if (PartName(key).empty()) {
      error = "'" + part + "' is not an instrument's part";
      return 0;
    }
    drop.push_back(key);
    if (text == "-") continue;
    Value v;
    if (!Parser(text).Whole(v)) {
      error = "its " + part + " not read";
      return 0;
    }
    size += 16 + Size(v);
    parts.emplace_back(key, std::move(v));
  }
  uint32_t components = 0;
  for (uint32_t c = L32(base, built + 4); c && components < kMaxComponents; c = L32(base, c + 12)) ++components;
  size += 8 + 16 * components;
  const uint32_t block = memory->SystemHeapAlloc(size);
  if (!block) {
    error = "no guest memory";
    return 0;
  }
  Arena arena(base, block, size);
  const uint32_t empty_word = EmptyArrayWord(base);
  std::vector<Override> set;
  for (const auto& [key, v] : parts) set.push_back({key, v.type, Build(base, arena, v, empty_word)});
  const uint32_t appearance = arena.failed() ? 0 : CloneStruct(base, arena, built, drop, set);
  if (!appearance || arena.failed()) {
    memory->SystemHeapFree(block);
    error = "no guest memory";
    return 0;
  }
  return appearance;
}

// The profile struct's appearance set (its own component, a struct).
bool SetProfileAppearance(uint8_t* base, uint32_t profile, uint32_t appearance) {
  const uint32_t c = profile ? Component(base, profile, QbKey("appearance")) : 0;
  if (!c || base[c + 2] != kTypeStruct) return false;
  std::atomic_thread_fence(std::memory_order_release);
  S32(base, c + 8, appearance);
  return true;
}

// The editor saved one of ours (GHWoRImportedProfileSetHook): `own` the profile object's struct, `given` the
// profile_struct CharacterProfileSetStruct was called with.
void OnSet(uint8_t* base, uint32_t key, uint32_t own, uint32_t given) {
  std::lock_guard lock(g_mutex);
  auto it = g_targets.find(key);
  if (it == g_targets.end()) return;
  Target& target = it->second;
  const uint32_t appearance = StructOf(base, Find(base, given, QbKey("appearance")));
  if (!appearance) return;
  std::string error;
  const std::optional<std::vector<InstrumentParts>> read = PartsOf(base, appearance, error);
  if (!read) {
    REXLOG_WARN("[imported characters] {}: the editor's appearance not read ({}): the instruments not kept", target.id,
                error);
    return;
  }
  const std::vector<InstrumentParts>& parts = *read;
  Entry entry{target.id, {}};
  std::string changed;
  for (size_t i = 0; i < parts.size(); ++i) {
    if (parts[i].sorted == target.built_parts[i].sorted) continue;
    const Instrument& instrument = Instruments()[i];
    for (size_t p = 0; p < instrument.parts.size(); ++p) entry.lines.emplace_back(instrument.parts[p], parts[i].exact[p]);
    changed += std::string(changed.empty() ? "" : ", ") + instrument.name;
  }
  rex::kernel::TitleRuntime* runtime = REX_RUNTIME();
  uint32_t appearance_now = target.built;
  if (!entry.lines.empty()) {
    appearance_now = runtime ? MakeAppearance(base, &runtime->GetGuestHeap(), target.built, entry, error) : 0;
    if (!appearance_now) {
      REXLOG_WARN("[imported characters] {}: the instruments chosen not given ({}): not kept", target.id, error);
      return;
    }
  }
  SetProfileAppearance(base, own, appearance_now);
  if (target.profile != own) SetProfileAppearance(base, target.profile, appearance_now);
  Entry* stored = FindEntry(key);
  if (entry.lines.empty()) {
    if (!stored) return;   // its own instruments, and nothing kept: nothing to write
    g_entries.erase(g_entries.begin() + (stored - g_entries.data()));
  } else if (stored) {
    stored->lines = std::move(entry.lines);
  } else {
    g_entries.push_back(std::move(entry));
  }
  const bool written = WriteFile();
  if (changed.empty()) {
    REXLOG_INFO("[imported characters] {}: its own instruments again (Restablecer, or the editor left them){}",
                target.id, written ? "" : "; the file not written");
  } else {
    REXLOG_INFO("[imported characters] {}: the {} chosen in the editor kept{}", target.id, changed,
                written ? std::format(" ({})", rex::string::PathToUTF8(g_file))
                        : std::string(" for this session only (the file not written)"));
  }
}

}  // namespace

void Load() {
  std::lock_guard lock(g_mutex);
  g_entries.clear();
  g_file = FilePath();
  if (g_file.empty()) {
    REXLOG_WARN("[imported characters] no profile or user data folder: the instruments chosen for imported characters "
                "last the session");
    return;
  }
  std::ifstream f(g_file, std::ios::binary);
  if (!f) return;
  std::string line;
  while (std::getline(f, line)) {
    line = Trim(line);
    if (line.empty() || line[0] == '#') continue;
    if (line.front() == '[') {
      if (line.back() == ']' && line.size() > 2) g_entries.push_back({line.substr(1, line.size() - 2), {}});
      continue;
    }
    const size_t space = line.find(' ');
    if (g_entries.empty() || space == std::string::npos) continue;
    g_entries.back().lines.emplace_back(line.substr(0, space), Trim(line.substr(space + 1)));
  }
  REXLOG_INFO("[imported characters] {} imported characters with instruments chosen in the editor ({})",
              g_entries.size(), rex::string::PathToUTF8(g_file));
}

uint32_t Appearance(uint8_t* base, rex::kernel::ISystemHeap* memory, const std::string& id, uint32_t built) {
  std::lock_guard lock(g_mutex);
  const Entry* entry = FindEntry(QbKey(id));
  if (!entry || !built) return built;
  std::string error;
  const uint32_t appearance = MakeAppearance(base, memory, built, *entry, error);
  if (!appearance) {
    REXLOG_WARN("[imported characters] {}: the instruments chosen in the editor not given ({}): its own", id, error);
    return built;
  }
  return appearance;
}

void Track(uint8_t* base, const std::string& id, uint32_t built, uint32_t profile) {
  std::string error;
  std::optional<std::vector<InstrumentParts>> parts = built ? PartsOf(base, built, error) : std::nullopt;
  if (!parts) {
    REXLOG_WARN("[imported characters] {}: its appearance not read ({}): not editable in the Rocker Creator", id, error);
    return;
  }
  std::lock_guard lock(g_mutex);
  g_targets[QbKey(id)] = {id, built, profile, std::move(*parts)};
}

bool SetScriptData(uint8_t* base, rex::kernel::ISystemHeap* memory) {
  std::lock_guard lock(g_mutex);
  const uint32_t size = 64 + 16 * uint32_t(g_targets.size());
  const uint32_t block = memory->SystemHeapAlloc(size);
  if (!block) return false;
  Arena arena(base, block, size);
  StructBuilder originals(base, arena);
  for (const auto& [key, target] : g_targets) originals.Add(key, kTypeStruct, target.built);
  return !arena.failed() &&
         SetGlobal(base, arena, QbKey("imported_original_appearances"), kTypeStruct, originals.address());
}

}  // namespace imported_edits

// [[midasm_hook]] 0x821CE230 (hooks/imported_characters.toml; sub_821CE160 = CharacterProfileSetStruct, at lwz
// r10,12(r11), the profile_struct path): r3 the profile object, r4 the profile_struct it was called with, just before
// the object's Set (vtable +12). For a constant profile of ours (its vtable 0x82005220, its struct's name one we
// track) the new appearance's instruments are kept and given (imported_edits.h); the call itself goes on (a blr).
void GHWoRImportedProfileSetHook(PPCRegister& r3, PPCRegister& r4) {
  if (!ghwor::GetSettings().imported_characters.Get()) {
    return;
  }
  uint8_t* base = guest_qb::GuestBase();
  if (!base || !r3.u32 || !r4.u32 || guest_qb::L32(base, r3.u32) != imported_edits::kConstantProfileVtable) {
    return;
  }
  const uint32_t own = guest_qb::L32(base, r3.u32 + 8);
  const uint32_t name = own ? guest_qb::Component(base, own, guest_qb::QbKey("name")) : 0;
  if (name && base[name + 2] == guest_qb::kTypeName) {
    imported_edits::OnSet(base, guest_qb::L32(base, name + 8), own, r4.u32);
  }
}
