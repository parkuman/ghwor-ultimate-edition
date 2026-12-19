// The Windows text functions RecompLauncher's song importers call (guitar_hero/clonehero_import.cpp and its helpers),
// for POSIX (Linux), so ghwor-import runs them as the launcher does. CMakeLists.txt passes this file with -include to
// ghwor-import on non-Windows builds only; the RecompLauncher submodule keeps its calls as they are.
//
// wchar_t is 32 bits here: a "wide" text is UTF-32, one wchar_t a character, where Windows' is UTF-16. The importers
// only convert to wide text and back, compare and measure it, and libstdc++'s std::filesystem::path converts UTF-32 to
// UTF-8 whatever the locale, so their wide paths work unchanged. Normalization, a character's kind and lower case come
// from utf8proc (Unicode's own tables), in place of Windows' NormalizeString, GetStringTypeW and CharLowerBuffW.
//
// Only what the importers use: the UTF-8 and Windows-1252 code pages, NFD and NFKD, CT_CTYPE1's C1_ALPHA. Thread
// priorities are left as they are: the command line has the computer to itself.
#pragma once

#ifndef _WIN32

#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <string>

#include <utf8proc.h>

using BOOL = int;
using WORD = uint16_t;
using DWORD = uint32_t;
using UINT = unsigned int;
#ifndef FALSE
#define FALSE 0
#endif
#ifndef TRUE
#define TRUE 1
#endif

#define CP_UTF8 65001u
#define MB_ERR_INVALID_CHARS 0x00000008u
#define WC_NO_BEST_FIT_CHARS 0x00000400u
#define CT_CTYPE1 0x00000001u
#define C1_ALPHA 0x0100

enum NORM_FORM { NormalizationOther = 0, NormalizationC = 1, NormalizationD = 2, NormalizationKC = 5, NormalizationKD = 6 };

namespace posix_win32 {

// Windows-1252's 0x80 to 0x9F (0: not a character there); its other bytes are Latin-1's, the same as Unicode's.
inline constexpr char32_t k1252High[32] = {
    0x20AC, 0,      0x201A, 0x0192, 0x201E, 0x2026, 0x2020, 0x2021, 0x02C6, 0x2030, 0x0160, 0x2039, 0x0152, 0, 0x017D, 0,
    0,      0x2018, 0x2019, 0x201C, 0x201D, 0x2022, 0x2013, 0x2014, 0x02DC, 0x2122, 0x0161, 0x203A, 0x0153, 0, 0x017E, 0x0178};

// One character of UTF-8 at `s` (of `n` bytes): its code and length; -1 when the bytes are not UTF-8.
inline int DecodeUtf8(const unsigned char* s, size_t n, char32_t* c) {
  utf8proc_int32_t code = 0;
  const utf8proc_ssize_t length = utf8proc_iterate(s, utf8proc_ssize_t(n), &code);
  if (length <= 0 || code < 0) return -1;
  *c = char32_t(code);
  return int(length);
}

// The wide text Windows would give for `count` bytes (-1: up to and with the ending zero).
inline std::u32string Decode(UINT code_page, DWORD flags, const char* text, int count, bool* bad) {
  const size_t n = count < 0 ? std::strlen(text) + 1 : size_t(count);
  const auto* s = reinterpret_cast<const unsigned char*>(text);
  std::u32string out;
  out.reserve(n);
  *bad = false;
  for (size_t i = 0; i < n;) {
    if (code_page == 1252) {
      const unsigned char b = s[i++];
      const char32_t c = b >= 0x80 && b < 0xA0 ? k1252High[b - 0x80] : char32_t(b);
      // Windows gives the five unassigned bytes as their C1 controls.
      out += c ? c : char32_t(b);
      continue;
    }
    char32_t c = 0;
    const int length = DecodeUtf8(s + i, n - i, &c);
    if (length < 0) {
      if (flags & MB_ERR_INVALID_CHARS) {
        *bad = true;
        return {};
      }
      out += U'\xFFFD';
      ++i;
      continue;
    }
    out += c;
    i += size_t(length);
  }
  return out;
}

}  // namespace posix_win32

inline int MultiByteToWideChar(UINT code_page, DWORD flags, const char* text, int count, wchar_t* out, int capacity) {
  if (code_page != CP_UTF8 && code_page != 1252) return 0;
  bool bad = false;
  const std::u32string wide = posix_win32::Decode(code_page, flags, text, count, &bad);
  if (bad || (wide.empty() && count != 0)) return 0;
  if (capacity == 0) return int(wide.size());
  if (size_t(capacity) < wide.size()) return 0;
  for (size_t i = 0; i < wide.size(); ++i) out[i] = wchar_t(wide[i]);
  return int(wide.size());
}

inline int WideCharToMultiByte(UINT code_page, DWORD, const wchar_t* text, int count, char* out, int capacity,
                               const char* default_char, BOOL* used_default) {
  if (code_page != CP_UTF8 && code_page != 1252) return 0;
  const size_t n = count < 0 ? std::wcslen(text) + 1 : size_t(count);
  std::string bytes;
  bytes.reserve(n);
  bool lost = false;
  for (size_t i = 0; i < n; ++i) {
    const char32_t c = char32_t(text[i]);
    if (code_page == CP_UTF8) {
      utf8proc_uint8_t encoded[4];
      const utf8proc_ssize_t length =
          utf8proc_codepoint_valid(utf8proc_int32_t(c)) ? utf8proc_encode_char(utf8proc_int32_t(c), encoded) : 0;
      if (length <= 0) {
        bytes += "\xEF\xBF\xBD";
        continue;
      }
      bytes.append(reinterpret_cast<const char*>(encoded), size_t(length));
      continue;
    }
    // Windows-1252: Latin-1's own bytes, the 27 others from the table, anything else the default character (lost).
    int byte = -1;
    if (c < 0x80 || (c >= 0xA0 && c <= 0xFF)) byte = int(c);
    for (int k = 0; k < 32 && byte < 0; ++k) {
      if (posix_win32::k1252High[k] == c) byte = 0x80 + k;
    }
    if (byte < 0) {
      lost = true;
      bytes += default_char ? *default_char : '?';
    } else {
      bytes += char(byte);
    }
  }
  if (used_default) *used_default = lost ? TRUE : FALSE;
  if (capacity == 0) return int(bytes.size());
  if (size_t(capacity) < bytes.size()) return 0;
  std::memcpy(out, bytes.data(), bytes.size());
  return int(bytes.size());
}

// NFD or NFKD (the importers' two): the text's length decomposed, or 0 when `capacity` is too small for it.
inline int NormalizeString(NORM_FORM form, const wchar_t* text, int count, wchar_t* out, int capacity) {
  const size_t n = count < 0 ? std::wcslen(text) + 1 : size_t(count);
  std::string utf8;
  for (size_t i = 0; i < n; ++i) {
    utf8proc_uint8_t encoded[4];
    const utf8proc_int32_t c = utf8proc_int32_t(text[i]);
    if (!utf8proc_codepoint_valid(c)) return 0;
    utf8proc_ssize_t length = utf8proc_encode_char(c, encoded);
    utf8.append(reinterpret_cast<const char*>(encoded), size_t(length));
  }
  int options = UTF8PROC_STABLE | UTF8PROC_DECOMPOSE;
  if (form == NormalizationKD || form == NormalizationKC) options |= UTF8PROC_COMPAT;
  if (form == NormalizationC || form == NormalizationKC) options = (options & ~UTF8PROC_DECOMPOSE) | UTF8PROC_COMPOSE;
  utf8proc_uint8_t* mapped = nullptr;
  const utf8proc_ssize_t mapped_length = utf8proc_map(reinterpret_cast<const utf8proc_uint8_t*>(utf8.data()),
                                                      utf8proc_ssize_t(utf8.size()), &mapped,
                                                      utf8proc_option_t(options));
  if (mapped_length < 0) return 0;
  bool bad = false;
  const std::u32string wide = posix_win32::Decode(CP_UTF8, 0, reinterpret_cast<const char*>(mapped),
                                                  int(mapped_length), &bad);
  std::free(mapped);
  if (capacity <= 0) return int(wide.size());
  if (size_t(capacity) < wide.size()) return 0;
  for (size_t i = 0; i < wide.size(); ++i) out[i] = wchar_t(wide[i]);
  return int(wide.size());
}

// CT_CTYPE1, of which the importers read C1_ALPHA: a letter of any alphabet, syllabary or ideographs (Unicode's L*
// categories and the marks that are part of letters).
inline BOOL GetStringTypeW(DWORD info_type, const wchar_t* text, int count, WORD* types) {
  if (info_type != CT_CTYPE1) return FALSE;
  const size_t n = count < 0 ? std::wcslen(text) + 1 : size_t(count);
  for (size_t i = 0; i < n; ++i) {
    WORD type = 0;
    switch (utf8proc_category(utf8proc_int32_t(text[i]))) {
      case UTF8PROC_CATEGORY_LU:
      case UTF8PROC_CATEGORY_LL:
      case UTF8PROC_CATEGORY_LT:
      case UTF8PROC_CATEGORY_LM:
      case UTF8PROC_CATEGORY_LO:
      case UTF8PROC_CATEGORY_MC:
        type = C1_ALPHA;
        break;
      default:
        break;
    }
    types[i] = type;
  }
  return TRUE;
}

inline DWORD CharLowerBuffW(wchar_t* text, DWORD length) {
  for (DWORD i = 0; i < length; ++i) text[i] = wchar_t(utf8proc_tolower(utf8proc_int32_t(text[i])));
  return length;
}

// Thread priorities: left as they are (see above).
#define THREAD_PRIORITY_BELOW_NORMAL (-1)
#define THREAD_MODE_BACKGROUND_BEGIN 0x00010000
#define THREAD_MODE_BACKGROUND_END 0x00020000
inline void* GetCurrentThread() { return nullptr; }
inline BOOL SetThreadPriority(void*, int) { return TRUE; }

#endif  // !_WIN32
