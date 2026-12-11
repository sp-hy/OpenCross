#include "import/text.h"

#include <algorithm>
#include <atomic>
#include <cctype>
#include <charconv>
#include <cstdlib>
#include <cstring>
#include <format>
#include <mutex>
#include <set>

#include "core/log.h"
#include "import/container.h"
#include "import/lzss.h"
#include "import/ps1_text.h"
#include "vfs/vfs.h"

namespace oc::import {

#include "import/text_tables.inc"

namespace {

constexpr char32_t kReplacement = 0xFFFD;
constexpr int kMaxMesgenReplacements = 4096;

const char* const kSpeakers[50] = {
    "SERGE",  "KID",    "GUILE",   "NORRIS", "NIKKI",  "VIPER",  "RIDDEL", "KARSH",  "ZOAH",   "MARCY",
    "KORCHA", "LUCCIA", "POSHUL",  "RAZZLY", "ZAPPA",  "ORCHA",  "RADIUS", "FARGO",  "MACHA",  "GLENN",
    "LEENA",  "MIKI",   "HARLEY",  "JANICE", "DRAGGY", "STARKY", "SPRIGG", "MOJO",   "TURNIP", "NEOFIO",
    "GRECO",  "SKELLY", "FUNGUY",  "IRENES", "MEL",    "LEEA",   "VAN",    "SNEFF",  "STEENA", "DOC",
    "GROBYC", "PIERRE", "ORLHA",   "PIP",    nullptr,  nullptr,  nullptr,  nullptr,  nullptr,  "LYNX"};

bool is_space_tab(char ch) { return ch == ' ' || ch == '\t'; }

// Strict integer parse of a whole string (base auto-detected, like Python int(s, 0)).
bool parse_int(std::string_view text, long long& out) {
  if (text.empty()) return false;
  std::string tmp(text);
  char* end = nullptr;
  errno = 0;
  long long value = std::strtoll(tmp.c_str(), &end, 0);
  if (end == tmp.c_str() || *end != '\0' || errno != 0) return false;
  out = value;
  return true;
}

std::string_view strip_bom(std::string_view text) {
  if (text.size() >= 3 && static_cast<u8>(text[0]) == 0xEF && static_cast<u8>(text[1]) == 0xBB && static_cast<u8>(text[2]) == 0xBF)
    text.remove_prefix(3);
  return text;
}

// Calls callback(line) for each '\n' separated line with a trailing '\r' removed.
template <typename LineCallback>
void for_each_line(std::string_view text, LineCallback&& callback) {
  size_t pos = 0;
  while (pos <= text.size()) {
    size_t nl = text.find('\n', pos);
    std::string_view line = text.substr(pos, nl == std::string_view::npos ? std::string_view::npos : nl - pos);
    if (!line.empty() && line.back() == '\r') line.remove_suffix(1);
    callback(line);
    if (nl == std::string_view::npos) break;
    pos = nl + 1;
  }
}

void replace_all(std::string& text, std::string_view from, std::string_view to) {
  if (from.empty()) return;
  size_t pos = 0;
  while ((pos = text.find(from, pos)) != std::string::npos) {
    text.replace(pos, from.size(), to);
    pos += to.size();
  }
}

std::string ascii_lower(std::string_view text) {
  std::string lowered(text);
  for (char& ch : lowered) ch = static_cast<char>(std::tolower(static_cast<unsigned char>(ch)));
  return lowered;
}

// ----- speaker detection -----
// The leading {...} tags (spaces and tabs between them) are read in order: a character's name tag other than Serge's names its
// character (JP: Korcha's followed by 母 names Macha); a {PARTYn%} the character in party slot n; a {playwork(0)} the character in
// script variable 0x1A. The first that names one wins.
int detect_speaker(std::string_view text, int dflt, Lang lang, const SpeakerSource* source) {
  size_t i = 0, length = text.size();
  while (i < length) {
    while (i < length && is_space_tab(text[i])) ++i;
    if (i >= length || text[i] != '{') break;
    size_t j = text.find('}', i);
    if (j == std::string_view::npos) break;
    std::string_view tag = text.substr(i + 1, j - i - 1);
    size_t pct = tag.find('%');
    if (pct != std::string_view::npos) {
      int speaker = speaker_id_from_tag(tag.substr(0, pct));
      if (speaker > 0) {
        if (lang == Lang::Jp && speaker == 10 && text.substr(j + 1, 3) == "\xE6\xAF\x8D") return 18;
        return speaker;
      }
      if (source && source->party_char && tag.size() > 5 && ascii_lower(tag.substr(0, 5)) == "party" && std::isdigit(static_cast<unsigned char>(tag[5])))
        if (const int party = source->party_char(tag[5] - '0'); party >= 0) return party;
    } else if (source && source->script_char && ascii_lower(tag.substr(0, 11)) == "playwork(0)") {
      if (const int played = source->script_char(); played >= 0) return played;
    }
    i = j + 1;
  }
  return dflt ? dflt : 1;
}

std::string normalise_nonjp(std::string_view in, Lang lang) {
  std::u32string input = utf8_to_u32(in);
  std::u32string output;
  output.reserve(input.size());
  for (char32_t ch : input) {
    if (ch == 0x20 || (ch >= 0x2002 && ch <= 0x200B) || ch == 0x3000 || ch == 0xFEFF || ch == 9)
      output.push_back(U' ');
    else if (ch == 0x2018 || ch == 0x2019)
      output.push_back(U'\'');
    else if (ch == 0x201D)
      output.push_back(U'"');
    else if (ch == 0x201C)
      output.push_back(lang == Lang::De ? ch : U'"');
    else
      output.push_back(ch);
  }
  return u32_to_utf8(output);
}

// ----- markup tokenizer helpers -----
// "name(arg)" -> name, arg; plain "name" leaves has_arg false.
struct Call {
  std::string name;
  std::string arg;
  bool has_arg = false;
};
Call split_call(std::string_view tag) {
  Call call;
  size_t paren = tag.find('(');
  if (paren == std::string_view::npos || tag.back() != ')') {
    call.name = std::string(tag);
    return call;
  }
  call.name = std::string(tag.substr(0, paren));
  call.arg = std::string(tag.substr(paren + 1, tag.size() - paren - 2));
  call.has_arg = true;
  return call;
}

int button_arg(const std::string& arg) {
  long long value;
  if (parse_int(arg, value)) return static_cast<int>(value);
  std::string lowered = ascii_lower(arg);
  if (lowered == "up") return 0x10;
  if (lowered == "down") return 0x11;
  if (lowered == "right") return 0x12;
  if (lowered == "left") return 0x13;
  return 0;
}

struct Builder {
  Message msg;
  std::u32string run;
  void flush() {
    if (run.empty()) return;
    Token token;
    token.kind = TokKind::Text;
    token.text = std::move(run);
    run.clear();
    msg.tokens.push_back(std::move(token));
  }
  void push(TokKind kind, int arg = 0, int arg2 = 0) {
    flush();
    Token token;
    token.kind = kind;
    token.arg = arg;
    token.arg2 = arg2;
    msg.tokens.push_back(std::move(token));
  }
  Message finish() {
    flush();
    // A newline that directly follows a page break belongs to the break.
    auto& tokens = msg.tokens;
    for (size_t i = 0; i + 1 < tokens.size();) {
      if (tokens[i].kind == TokKind::Page && tokens[i + 1].kind == TokKind::Newline)
        tokens.erase(tokens.begin() + static_cast<std::ptrdiff_t>(i) + 1);
      else
        ++i;
    }
    return std::move(msg);
  }
};

// A Name token: the character's name, its first `chars` glyphs (0 = all), after `title`.
void push_name(Builder& builder, int id, int chars, std::u32string_view title = {}) {
  builder.push(TokKind::Name, id, chars);
  builder.msg.tokens.back().text = title;
}

// The English text's bare name tokens, matched where they start, in this order.
struct BareName {
  std::u32string_view text;
  int id, chars;
  std::u32string_view title;
};
constexpr int kRazzly = 13;
constexpr std::array<BareName, 5> kBareTitles{{{U"RAZ%", kRazzly, 3, U""},
                                               {U"Sir SERGE%", 0, 0, U"Sir "},
                                               {U"Mister S_%", 0, 1, U"Mister "},
                                               {U"Herr SERGE%", 0, 0, U"Herr "},
                                               {U"The-SERGE%", 0, 0, U"The-"}}};

// The bare name token that starts at chars[at], or nullopt.
std::optional<BareName> bare_name_at(std::u32string_view chars, size_t at) {
  const std::u32string_view rest = chars.substr(at);
  for (int id = 0; id < 50; ++id) {
    const char* tag = kSpeakers[id];
    if (!tag || id == 49) continue;
    const size_t length = std::strlen(tag);
    if (rest.size() <= length || rest[length] != U'%') continue;
    if (std::equal(tag, tag + length, rest.begin(), [](char letter, char32_t ch) { return static_cast<char32_t>(letter) == ch; }))
      return BareName{rest.substr(0, length + 1), id, 0, U""};
  }
  for (const BareName& title : kBareTitles)
    if (rest.substr(0, title.text.size()) == title.text) return title;
  return std::nullopt;
}

// Handles one {tag}; false if unknown (caller prints it as plain text).
bool handle_tag(Builder& builder, std::string_view tag, Lang lang) {
  if (tag.empty()) return false;
  if (tag == "mend") return builder.push(TokKind::End), true;
  if (tag == "bpage") return builder.push(TokKind::Page), true;
  if (tag == "bwait") return builder.push(TokKind::Wait), true;
  if (tag == "italic") return builder.push(TokKind::Italic, 1), true;
  if (tag == "italic_end") return builder.push(TokKind::Italic, 0), true;
  if (tag == "66") return builder.run.push_back(0x201C), true;
  if (tag == "99") return builder.run.push_back(0x201D), true;
  // "n/a" marks a deleted string.
  if (tag == "n/a") return true;
  if (tag == "HIDE") return builder.push(TokKind::HideName), true;
  if (tag == "-y") return builder.push(TokKind::Suffix, 1), true;
  if (tag == "-i") return builder.push(TokKind::Suffix, 2), true;
  if (tag == "Cap") return builder.push(TokKind::Case, 1), true;
  if (tag == "CAP") return builder.push(TokKind::Case, 2), true;
  if (tag == "CapL") return builder.push(TokKind::Case, 3), true;
  if (tag == "accent") return builder.push(TokKind::Accent, 0), true;
  if (tag == "\xE2\x99\xAA") return builder.run.push_back(0x266A), true;
  if (tag == "\xE2\x99\xAA\xE2\x99\xAA") return builder.run.push_back(0x266B), true;
  if (tag == "SERGE") return push_name(builder, 0, 0), true;
  // Razzly's short name: her first 3 glyphs (JP 2).
  if (tag == "RAZ%") return push_name(builder, kRazzly, lang == Lang::Jp ? 2 : 3), true;
  // Battle window size tags are ignored.
  if (tag.rfind("wmode", 0) == 0 || tag.rfind("size", 0) == 0) return true;

  // Name tokens: SERGE%  SERGE%1  PARTY1%
  size_t pct = tag.find('%');
  if (pct != std::string_view::npos) {
    std::string_view nm = tag.substr(0, pct);
    std::string_view rest = tag.substr(pct + 1);
    int trunc = 0;
    if (rest.size() == 1 && std::isdigit(static_cast<unsigned char>(rest[0]))) trunc = rest[0] - '0';
    else if (!rest.empty()) return false;
    if (nm.size() == 6 && nm.rfind("PARTY", 0) == 0 && std::isdigit(static_cast<unsigned char>(nm[5])))
      return builder.push(TokKind::PartyName, nm[5] - '0'), true;
    int id = speaker_id_from_tag(nm);
    if (id >= 0) return push_name(builder, id, trunc), true;
    return false;
  }

  Call call = split_call(tag);
  if (!call.has_arg) return false;
  long long value = 0;
  bool num = parse_int(call.arg, value);
  const std::string& name = call.name;
  if (name == "color") {
    if (!num) {
      if (call.arg == "GRAY") value = 5;
      else return false;
    }
    return builder.push(TokKind::Color, static_cast<int>(value)), true;
  }
  if (name == "key") return builder.push(TokKind::Button, button_arg(call.arg)), true;
  if (!num) return false;
  int arg = static_cast<int>(value);
  if (name == "wait") return builder.push(TokKind::Delay, arg), true;
  if (name == "speed") return builder.push(TokKind::Speed, arg), true;
  if (name == "wend") return builder.push(TokKind::AutoClose, arg), true;
  if (name == "playwork") return builder.push(TokKind::PlayWork, arg), true;
  if (name == "itemwork") return builder.push(TokKind::ItemWork, arg), true;
  if (name == "item") return builder.push(TokKind::Item, arg), true;
  if (name == "num") return builder.push(TokKind::Num, arg), true;
  if (name == "fset") return builder.push(TokKind::FSet, arg), true;
  if (name == "fwait") return builder.push(TokKind::FWait, arg), true;
  if (name == "input") return builder.push(TokKind::Input, arg), true;
  if (name == "gram") return builder.push(TokKind::Accent, arg), true;
  if (name == "case") return builder.push(TokKind::Case, arg), true;
  if (name == "suffix") return builder.push(TokKind::Suffix, arg), true;
  return false;
}

}  // namespace

// ---------------------------------------------------------------------------------------------- languages / utf8
const char* lang_code(Lang lang) {
  static const char* const codes[6] = {"en", "fr", "it", "de", "es", "jp"};
  return codes[static_cast<int>(lang)];
}

bool parse_lang(std::string_view code, Lang& out) {
  std::string lowered = ascii_lower(code);
  for (int i = 0; i < 6; ++i) {
    if (lowered == lang_code(static_cast<Lang>(i))) {
      out = static_cast<Lang>(i);
      return true;
    }
  }
  return false;
}

std::u32string utf8_to_u32(std::string_view text) {
  std::u32string out;
  out.reserve(text.size());
  size_t i = 0, length = text.size();
  while (i < length) {
    u8 lead = static_cast<u8>(text[i]);
    int len = lead < 0x80 ? 1 : (lead >> 5) == 6 ? 2 : (lead >> 4) == 14 ? 3 : (lead >> 3) == 30 ? 4 : 0;
    if (len == 0 || i + static_cast<size_t>(len) > length) {
      out.push_back(kReplacement);
      ++i;
      continue;
    }
    char32_t cp = len == 1 ? lead : len == 2 ? (lead & 0x1F) : len == 3 ? (lead & 0x0F) : (lead & 0x07);
    bool ok = true;
    for (int k = 1; k < len; ++k) {
      u8 cont = static_cast<u8>(text[i + static_cast<size_t>(k)]);
      if ((cont & 0xC0) != 0x80) {
        ok = false;
        break;
      }
      cp = (cp << 6) | (cont & 0x3F);
    }
    if (!ok) {
      out.push_back(kReplacement);
      ++i;
      continue;
    }
    out.push_back(cp);
    i += static_cast<size_t>(len);
  }
  return out;
}

std::string u32_to_utf8(std::u32string_view text) {
  std::string out;
  out.reserve(text.size());
  for (char32_t cp : text) {
    if (cp < 0x80) {
      out.push_back(static_cast<char>(cp));
    } else if (cp < 0x800) {
      out.push_back(static_cast<char>(0xC0 | (cp >> 6)));
      out.push_back(static_cast<char>(0x80 | (cp & 0x3F)));
    } else if (cp < 0x10000) {
      out.push_back(static_cast<char>(0xE0 | (cp >> 12)));
      out.push_back(static_cast<char>(0x80 | ((cp >> 6) & 0x3F)));
      out.push_back(static_cast<char>(0x80 | (cp & 0x3F)));
    } else {
      out.push_back(static_cast<char>(0xF0 | (cp >> 18)));
      out.push_back(static_cast<char>(0x80 | ((cp >> 12) & 0x3F)));
      out.push_back(static_cast<char>(0x80 | ((cp >> 6) & 0x3F)));
      out.push_back(static_cast<char>(0x80 | (cp & 0x3F)));
    }
  }
  return out;
}

std::string decode_text_member(ByteSpan raw) {
  if (raw.size() >= 2 && raw[0] == 0xFF && raw[1] == 0xFE) {
    std::u32string decoded;
    decoded.reserve(raw.size() / 2);
    for (size_t i = 2; i + 1 < raw.size(); i += 2) {
      char32_t cp = static_cast<char32_t>(raw[i] | (raw[i + 1] << 8));
      if (cp >= 0xD800 && cp < 0xDC00 && i + 3 < raw.size()) {
        char32_t low = static_cast<char32_t>(raw[i + 2] | (raw[i + 3] << 8));
        if (low >= 0xDC00 && low < 0xE000) {
          cp = 0x10000 + ((cp - 0xD800) << 10) + (low - 0xDC00);
          i += 2;
        }
      }
      decoded.push_back(cp);
    }
    return u32_to_utf8(decoded);
  }
  std::string_view sv(reinterpret_cast<const char*>(raw.data()), raw.size());
  return std::string(strip_bom(sv));
}

// ---------------------------------------------------------------------------------------------- speakers
const char* speaker_tag(int id) { return id >= 0 && id < 50 ? kSpeakers[id] : nullptr; }

int speaker_id_from_tag(std::string_view name) {
  for (int i = 0; i < 50; ++i)
    if (kSpeakers[i] && name == kSpeakers[i]) return i;
  return -1;
}

// ---------------------------------------------------------------------------------------------- markup
Message parse_markup(std::string_view text, Lang lang) {
  std::u32string chars = utf8_to_u32(text);
  Builder builder;
  builder.msg.source = std::string(text);
  const bool en = lang == Lang::En;
  size_t i = 0, count = chars.size();
  while (i < count) {
    char32_t ch = chars[i];
    if (ch == U'\\' && i + 1 < count && chars[i + 1] == U'n') {
      builder.push(TokKind::Newline);
      i += 2;
    } else if (ch == U'\n') {
      builder.push(TokKind::Newline);
      ++i;
    } else if (ch == U'\r') {
      ++i;
    } else if (ch == U'{') {
      size_t j = chars.find(U'}', i);
      if (j != std::u32string::npos) {
        std::string tag = u32_to_utf8(std::u32string_view(chars).substr(i + 1, j - i - 1));
        // A malformed auto-close ("{wend(160})", "{wend(30}") ends the text: its leading digits are the close delay and nothing
        // after it is shown.
        if (tag.rfind("wend(", 0) == 0 && !split_call(tag).has_arg) {
          builder.push(TokKind::AutoClose, std::atoi(tag.c_str() + 5));
          break;
        }
        // A page break that ends the text (a newline may follow it) ends the message.
        const bool last = j + 1 == count || (j + 2 == count && chars[j + 1] == U'\n') ||
                          (j + 3 == count && chars[j + 1] == U'\\' && chars[j + 2] == U'n');
        if (tag == "bpage" && last) {
          builder.push(TokKind::End);
          break;
        }
        // An unknown {...} is kept as plain characters.
        if (!handle_tag(builder, tag, lang)) builder.run.append(chars, i, j - i + 1);
        i = j + 1;
        // The JP text writes a number entry of 1..4 digits as "{input(n)}0123456789" followed by the n placeholder digits; the digit
        // row belongs to the token.
        static constexpr std::u32string_view kDigitRow = U"0123456789";
        if (tag.size() == 8 && tag.rfind("input(", 0) == 0 && tag[6] >= '1' && tag[6] <= '4' && std::u32string_view(chars).substr(i, kDigitRow.size()) == kDigitRow)
          i += kDigitRow.size();
      } else {
        builder.run.push_back(ch);
        ++i;
      }
    } else if (en && ch == 0x25C6) {
      // The diamond marker prints nothing.
      ++i;
    } else if (en && ch == U'\'' && i + 1 < count && chars[i + 1] == U'\'') {
      builder.run.push_back(U'\'');
      i += 2;
    } else if (en && ch == 0x4E9C) {
      builder.run.push_back(0x2019);
      ++i;
    } else if (const std::optional<BareName> bare = en && ch >= U'A' && ch <= U'Z' ? bare_name_at(chars, i) : std::nullopt) {
      push_name(builder, bare->id, bare->chars, bare->title);
      i += bare->text.size();
    } else {
      builder.run.push_back(ch);
      ++i;
    }
  }
  return builder.finish();
}

// ---------------------------------------------------------------------------------------------- flatten
namespace {

constexpr int kZoah = 8, kLeah = 35;

char32_t ascii_upper(char32_t ch) { return ch >= U'a' && ch <= U'z' ? ch - 0x20 : ch; }

// Upper case as the USA discs draw it: a-z and the umlauts.
char32_t usa_upper(char32_t ch) {
  if (ch == 0xE4 || ch == 0xEB || ch == 0xEF || ch == 0xF6 || ch == 0xFC) return ch - 0x20;
  return ascii_upper(ch);
}

// Upper case of a message RDE draws in capitals: a-z and the Latin-1 small letters.
char32_t capital(char32_t ch) {
  if ((ch >= 0xE0 && ch <= 0xF6) || (ch >= 0xF8 && ch <= 0xFE)) return ch - 0x20;
  return ch == 0xFF ? 0x178 : ascii_upper(ch);
}

std::u32string resolve_name(const std::function<std::u32string(int)>& resolve, int arg, std::string_view fallback) {
  std::u32string name = resolve ? resolve(arg) : std::u32string();
  if (name.empty()) name.assign(fallback.begin(), fallback.end());
  return name;
}

// A Name token's text: the title, then the character's name or its first arg2 glyphs.
std::u32string name_text(const Token& token, const TextContext& ctx) {
  const char* tag = speaker_tag(token.arg);
  std::u32string name = resolve_name(ctx.speaker_name, token.arg, tag ? tag : "?");
  if (token.arg2 > 0 && static_cast<size_t>(token.arg2) < name.size()) name.resize(static_cast<size_t>(token.arg2));
  return token.text + name;
}

// The USA discs: {CAP} lasts to the end of the message and reaches names, {Cap} the next text or name, {CapL} acts only for speaker
// 35; {-y} / {-i} cut the next character name to 6 glyphs and append the letter; speaker 8 speaks in capitals.
Message flatten_usa(const Message& message, const TextContext& ctx) {
  Builder builder;
  builder.msg.source = message.source;
  int case_mode = ctx.speaker == kZoah ? 2 : 0;
  int suffix = 0;
  bool hide = false;
  auto emit = [&](std::u32string text) {
    if (text.empty()) return;
    if (case_mode == 1) text[0] = usa_upper(text[0]), case_mode = 0;
    else if (case_mode == 2)
      for (char32_t& ch : text) ch = usa_upper(ch);
    builder.run += text;
  };
  auto suffixed = [&](std::u32string name) {
    if (!suffix) return name;
    if (name.size() > 6) name.resize(6);
    const char32_t last = name.empty() ? 0 : name.back();
    if (last != U'I' && last != U'Y' && last != U'i' && last != U'y') {
      const bool upper = last >= U'A' && last <= U'Z';
      name.push_back(suffix == 1 ? (upper ? U'Y' : U'y') : (upper ? U'I' : U'i'));
    }
    suffix = 0;
    return name;
  };
  for (const Token& token : message.tokens) {
    switch (token.kind) {
      case TokKind::Text: emit(token.text); break;
      case TokKind::Name:
        if (hide) hide = false;
        else emit(suffixed(name_text(token, ctx)));
        break;
      case TokKind::PartyName: emit(suffixed(resolve_name(ctx.party_name, token.arg, "PARTY" + std::to_string(token.arg)))); break;
      case TokKind::PlayWork: emit(suffixed(resolve_name(ctx.script_name, token.arg, "PLAYER"))); break;
      case TokKind::ItemWork: emit(resolve_name(ctx.script_item, token.arg, "ITEM")); break;
      case TokKind::Item: emit(resolve_name(ctx.item_name, token.arg, "ITEM")); break;
      case TokKind::Num: {
        const std::string digits = std::to_string(ctx.script_number ? ctx.script_number(token.arg) : 0);
        emit(std::u32string(digits.begin(), digits.end()));
        break;
      }
      case TokKind::Case:
        if (case_mode != 2) case_mode = token.arg == 3 ? (ctx.speaker == kLeah ? 1 : case_mode) : token.arg;
        break;
      case TokKind::Suffix: suffix = token.arg; break;
      case TokKind::HideName: hide = true; break;
      case TokKind::Accent: break;
      default: builder.push(token.kind, token.arg, token.arg2); break;
    }
  }
  return builder.finish();
}

// RDE's text. {Cap} and {CAP} make the next glyph upper case ({Cap} passes over apostrophes; a newline is a glyph); {CAP} also makes
// a following character name upper case, {Cap} leaves a name as it is. {-y} / {-i} append their letter to the next character name.
// {HIDE} drops the next character or party name, until a page, wait or end. Party names, items and numbers take none of these, which
// stay pending past them. A message whose portrait is face 8, or whose first page starts a line with a {playwork(0)} that names
// character 8, is drawn in capitals.
Message flatten_rde(const Message& message, const TextContext& ctx) {
  Builder builder;
  builder.msg.source = message.source;
  bool cap_next = false, cap_glyph = false, suffix_y = false, suffix_i = false, hide = false;
  bool capitals = ctx.face == kZoah, line_start = true, first_page = true;
  auto glyphs = [&](std::u32string_view text) {
    for (char32_t ch : text) {
      if (cap_next || cap_glyph) ch = ascii_upper(ch);
      cap_glyph = false;
      if (ch != U'\'') cap_next = false;
      builder.run.push_back(ch);
    }
    if (!text.empty()) line_start = false;
  };
  auto plain = [&](std::u32string_view text) {
    builder.run += text;
    if (!text.empty()) line_start = false;
  };
  auto character = [&](std::u32string name) {
    if (suffix_y) name.push_back(U'y');
    if (suffix_i) name.push_back(U'i');
    suffix_y = suffix_i = false;
    if (cap_glyph)
      for (char32_t& ch : name) ch = ascii_upper(ch);
    else
      cap_next = false;
    cap_glyph = false;
    plain(name);
  };
  for (const Token& token : message.tokens) {
    switch (token.kind) {
      case TokKind::Text: glyphs(token.text); break;
      case TokKind::Newline:
        cap_next = cap_glyph = false;
        line_start = true;
        builder.push(TokKind::Newline);
        break;
      case TokKind::Page:
      case TokKind::Wait:
      case TokKind::AutoClose:
      case TokKind::End:
        hide = false;
        if (token.kind == TokKind::Page) {
          first_page = false;
          line_start = true;
        }
        builder.push(token.kind, token.arg, token.arg2);
        break;
      case TokKind::Name:
        if (hide) hide = false;
        else character(name_text(token, ctx));
        break;
      case TokKind::PlayWork: {
        if (hide) {
          hide = false;
          break;
        }
        const bool zoah = ctx.script_number && ctx.script_number(token.arg) == kZoah;
        if (zoah && first_page && line_start) capitals = true;
        character(resolve_name(ctx.script_name, token.arg, "PLAYER"));
        break;
      }
      case TokKind::PartyName:
        if (hide) hide = false;
        else plain(resolve_name(ctx.party_name, token.arg, "PARTY" + std::to_string(token.arg)));
        break;
      case TokKind::ItemWork: plain(resolve_name(ctx.script_item, token.arg, "ITEM")); break;
      case TokKind::Item: plain(resolve_name(ctx.item_name, token.arg, "ITEM")); break;
      case TokKind::Num: {
        const std::string digits = std::to_string(ctx.script_number ? ctx.script_number(token.arg) : 0);
        plain(std::u32string(digits.begin(), digits.end()));
        break;
      }
      case TokKind::Case:
        if (token.arg == 1) cap_next = true;
        if (token.arg == 2) cap_glyph = true;
        break;
      case TokKind::Suffix:
        if (token.arg == 1) suffix_y = true;
        if (token.arg == 2) suffix_i = true;
        break;
      case TokKind::HideName: hide = true; break;
      case TokKind::Accent: break;
      default: builder.push(token.kind, token.arg, token.arg2); break;
    }
  }
  Message flat = builder.finish();
  if (capitals)
    for (Token& token : flat.tokens)
      if (token.kind == TokKind::Text)
        for (char32_t& ch : token.text) ch = capital(ch);
  return flat;
}

}  // namespace

Message flatten(const Message& message, const TextContext& ctx) { return ctx.usa_rules ? flatten_usa(message, ctx) : flatten_rde(message, ctx); }

std::string describe(const Message& message) {
  std::string out;
  auto num = [&](const char* nm, int value) { out += "[" + std::string(nm) + " " + std::to_string(value) + "]"; };
  for (const Token& token : message.tokens) {
    switch (token.kind) {
      case TokKind::Text: out += "[txt \"" + u32_to_utf8(token.text) + "\"]"; break;
      case TokKind::Newline: out += "[nl]"; break;
      case TokKind::Page: out += "[page]"; break;
      case TokKind::Wait: out += "[wait]"; break;
      case TokKind::Delay: num("delay", token.arg); break;
      case TokKind::Speed: num("speed", token.arg); break;
      case TokKind::AutoClose: num("autoclose", token.arg); break;
      case TokKind::End: out += "[end]"; break;
      case TokKind::Color: num("color", token.arg); break;
      case TokKind::Italic: num("italic", token.arg); break;
      case TokKind::Name: num("name", token.arg); break;
      case TokKind::PartyName: num("party", token.arg); break;
      case TokKind::PlayWork: num("playwork", token.arg); break;
      case TokKind::ItemWork: num("itemwork", token.arg); break;
      case TokKind::Item: num("item", token.arg); break;
      case TokKind::Num: num("num", token.arg); break;
      case TokKind::Button: num("button", token.arg); break;
      case TokKind::Case: num("case", token.arg); break;
      case TokKind::Suffix: num("suffix", token.arg); break;
      case TokKind::HideName: out += "[hide]"; break;
      case TokKind::FWait: num("fwait", token.arg); break;
      case TokKind::FSet: num("fset", token.arg); break;
      case TokKind::Input: num("input", token.arg); break;
      case TokKind::Accent: num("accent", token.arg); break;
    }
  }
  return out;
}

// ---------------------------------------------------------------------------------------------- JP glyphs
JpGlyphs::JpGlyphs() {
  for (const auto& glyph : kJpGlyphChars) {
    unicode_[glyph.key] = glyph.cp;
    u8 b0 = glyph.key > 0xFF ? static_cast<u8>(glyph.key >> 8) : static_cast<u8>(glyph.key);
    u8 b1 = glyph.key > 0xFF ? static_cast<u8>(glyph.key & 0xFF) : 0;
    index_of_.emplace(static_cast<char32_t>(glyph.cp), bitmap_index(b0, b1));
  }
  // The table only has the glyphs the JP text uses; the Latin blocks are contiguous, so complete them:
  // ASCII digits 0x28.., A-Z 0x32.., a-z 0x4C.. and the full-width forms D0.. digits, DA.. A-Z, F800.. a-z.
  auto fill = [&](u32 key, char32_t cp) {
    if (unicode_.emplace(key, cp).second) {
      const u8 b0 = key > 0xFF ? static_cast<u8>(key >> 8) : static_cast<u8>(key);
      const u8 b1 = key > 0xFF ? static_cast<u8>(key & 0xFF) : 0;
      index_of_.emplace(cp, bitmap_index(b0, b1));
    }
  };
  for (u32 i = 0; i < 10; ++i) fill(0x28 + i, U'0' + i), fill(0xD0 + i, 0xFF10 + i);
  for (u32 i = 0; i < 26; ++i) {
    fill(0x32 + i, U'A' + i);
    fill(0x4C + i, U'a' + i);
    fill(0xDA + i, 0xFF21 + i);
    fill(0xF800 + i, 0xFF41 + i);
  }
}

int JpGlyphs::bitmap_index(u8 b0, u8 b1) {
  if (b0 < 0xF8) return static_cast<int>(b0) - 0x20;
  return (static_cast<int>(b0) - 0xF7) * 256 + (static_cast<int>(b1) - 0x20);
}

char32_t JpGlyphs::to_unicode(u8 b0, u8 b1) const {
  u32 key = b0 < 0xF8 ? b0 : (static_cast<u32>(b0) << 8) | b1;
  auto it = unicode_.find(key);
  return it == unicode_.end() ? 0 : it->second;
}

int JpGlyphs::index_for(char32_t cp) const {
  auto it = index_of_.find(cp);
  return it == index_of_.end() ? -1 : it->second;
}

bool JpGlyphs::load_bitmaps(ByteSpan exe) {
  const size_t need = kJpFontOffset + static_cast<size_t>(kJpGlyphSlots) * kJpGlyphBytes;
  if (exe.size() < need) return false;
  bitmaps_.resize(static_cast<size_t>(kJpGlyphSlots) * kJpGlyphSize);
  for (size_t i = 0; i < bitmaps_.size(); ++i) {
    size_t offset = kJpFontOffset + i * 2;
    bitmaps_[i] = static_cast<u16>(exe[offset] | (exe[offset + 1] << 8));
  }
  return true;
}

const u16* JpGlyphs::rows(int index) const {
  if (bitmaps_.empty() || index < 0 || index >= kJpGlyphSlots) return nullptr;
  return &bitmaps_[static_cast<size_t>(index) * kJpGlyphSize];
}

// ---------------------------------------------------------------------------------------------- PS1 executable strings
bool ExeStrings::load(ByteSpan exe, size_t offset) {
  tables_.clear();
  const size_t base = offset;
  auto u16_at = [&](size_t at) { return static_cast<u32>(exe[at] | (exe[at + 1] << 8)); };
  auto u32_at = [&](size_t at) { return u16_at(at) | (u16_at(at + 2) << 16); };
  if (exe.size() < base + 4) return false;
  const u32 count = u32_at(base);
  if (count == 0 || count > 64 || exe.size() < base + 4 + 4 * static_cast<size_t>(count)) return false;
  exe_.assign(exe.begin(), exe.end());
  for (u32 table = 0; table < count; ++table) {
    const size_t start = base + u32_at(base + 4 + 4 * table);
    std::vector<std::pair<u32, u32>> entries;
    if (start + 2 <= exe.size()) {
      const u32 n = u16_at(start) / 2;
      for (u32 i = 0; i < n && start + 2 * i + 2 <= exe.size(); ++i) {
        const size_t at = start + u16_at(start + 2 * i);
        size_t end = at;
        while (end < exe.size() && exe[end] != 0) {
          const u8 code = exe[end];
          const bool one_arg = code == 4 || code == 5 || code == 6 || code == 8 || code == 0xA || code == 0xB || code == 0xE || code == 0xF ||
                               code == 0x10 || code == 0x12 || (code >= 0x15 && code <= 0x19) || code == 0x1B || code == 0x1C || code == 0x1E;
          end += code == 7 ? 3 : code >= 0xF8 || one_arg ? 2 : 1;
        }
        entries.emplace_back(static_cast<u32>(at), static_cast<u32>(std::min(end, exe.size()) - at));
      }
    }
    tables_.push_back(std::move(entries));
  }
  return true;
}

ByteSpan ExeStrings::get(int table, int index) const {
  if (table < 0 || index < 0 || static_cast<size_t>(table) >= tables_.size()) return {};
  const auto& entries = tables_[static_cast<size_t>(table)];
  if (static_cast<size_t>(index) >= entries.size()) return {};
  const auto [at, size] = entries[static_cast<size_t>(index)];
  return ByteSpan(exe_.data() + at, size);
}

size_t ExeStrings::count(int table) const {
  return table < 0 || static_cast<size_t>(table) >= tables_.size() ? 0 : tables_[static_cast<size_t>(table)].size();
}

// ---------------------------------------------------------------------------------------------- PS1 stream
std::optional<DialogueBlock> parse_dialogue_block(ByteSpan block) {
  if (block.size() < 8) return std::nullopt;
  size_t first = block[0] | (block[1] << 8);
  size_t record_count = first / 8;
  if (record_count == 0 || first > block.size()) return std::nullopt;
  DialogueBlock dialogue;
  std::set<size_t> ptrs;
  for (size_t i = 0; i < record_count; ++i) {
    DialogueBlock::Record record;
    const u8* bytes = &block[i * 8];
    record.ptr = static_cast<u16>(bytes[0] | (bytes[1] << 8));
    record.width_chars = static_cast<u16>(bytes[2] | (bytes[3] << 8));
    record.lines = static_cast<u16>(bytes[4] | (bytes[5] << 8));
    record.width_px = static_cast<u16>(bytes[6] | (bytes[7] << 8));
    ptrs.insert(record.ptr);
    dialogue.records.push_back(record);
  }
  ptrs.insert(block.size());
  for (auto& record : dialogue.records) {
    if (record.ptr > block.size()) return std::nullopt;
    auto it = ptrs.upper_bound(record.ptr);
    size_t end = it == ptrs.end() ? block.size() : std::min(*it, block.size());
    record.bytes = block.subspan(record.ptr, end - record.ptr);
  }
  return dialogue;
}

namespace {
// PS1 control code -> (argument bytes). -1 = unknown/no-op without args.
int ctrl_args(u8 code) {
  switch (code) {
    case 0x00: case 0x01: case 0x02: case 0x03: case 0x1F: return 0;
    case 0x04: case 0x05: case 0x06: case 0x08: case 0x0A: case 0x0B: case 0x0E: case 0x10: case 0x12:
    case 0x15: case 0x16: case 0x17: case 0x18: case 0x19: case 0x1B: case 0x1C: case 0x1E: return 1;
    case 0x07: return 2;
    // 09 0C 0D 0F 11 13 14 1A 1D are no-ops.
    default: return 0;
  }
}
}  // namespace

Message parse_ps1(ByteSpan stream, const JpGlyphs& glyphs) {
  Builder builder;
  size_t i = 0, size = stream.size();
  bool ended = false;
  while (i < size && !ended) {
    u8 code = stream[i];
    if (code >= 0x20) {
      char32_t cp;
      if (code == 0xFF) {
        // Not a prefix: a placeholder glyph (debug string).
        cp = 0xFF03;
        i += 1;
      } else if (code >= 0xF8) {
        if (i + 1 >= size) break;
        cp = glyphs.to_unicode(code, stream[i + 1]);
        i += 2;
      } else {
        cp = glyphs.to_unicode(code, 0);
        i += 1;
      }
      builder.run.push_back(cp ? cp : U'?');
      continue;
    }
    int na = ctrl_args(code);
    if (i + 1 + static_cast<size_t>(na) > size) break;
    int arg = 0;
    if (na == 1) arg = stream[i + 1];
    else if (na == 2) arg = stream[i + 1] | (stream[i + 2] << 8);
    i += 1 + static_cast<size_t>(na);
    switch (code) {
      case 0x00: builder.push(TokKind::End); ended = true; break;
      case 0x01: builder.push(TokKind::Newline); break;
      case 0x02: builder.push(TokKind::Page); break;
      case 0x03: builder.push(TokKind::Wait); break;
      case 0x04: builder.push(TokKind::Delay, arg); break;
      case 0x05: builder.push(TokKind::Speed, arg); break;
      case 0x06: builder.push(TokKind::AutoClose, arg); break;
      case 0x07: builder.push(TokKind::Item, arg); break;
      case 0x08: builder.push(TokKind::Name, arg); break;
      case 0x0A: case 0x0B: builder.push(TokKind::Num, arg); break;
      case 0x0E: builder.push(TokKind::Color, arg); break;
      case 0x10: builder.push(TokKind::Input, arg); break;
      case 0x12: case 0x1F: builder.push(TokKind::Accent, arg); break;
      case 0x15: builder.push(TokKind::PlayWork, arg); break;
      case 0x16: builder.push(TokKind::FWait, arg); break;
      case 0x17: builder.push(TokKind::FSet, arg); break;
      case 0x18: builder.push(TokKind::PartyName, arg); break;
      case 0x19: builder.push(TokKind::ItemWork, arg); break;
      case 0x1B: builder.push(TokKind::Button, arg); break;
      case 0x1C: builder.push(TokKind::Case, arg); break;
      case 0x1E: builder.push(TokKind::Suffix, arg); break;
      default: break;
    }
  }
  Message message = builder.finish();
  // Drop the newline that follows a timed close ("06 xx 01").
  while (!message.tokens.empty() && message.tokens.back().kind == TokKind::Newline) message.tokens.pop_back();
  message.source = ps1_to_markup(stream, glyphs);
  return message;
}

std::string ps1_to_markup(ByteSpan stream, const JpGlyphs& glyphs) {
  return ps1_to_markup(stream, [&glyphs](ByteSpan bytes, size_t& length) -> char32_t {
    length = 1;
    if (bytes[0] == 0xFF) return 0xFF03;
    if (bytes[0] < 0xF8 || bytes.size() < 2) return glyphs.to_unicode(bytes[0], 0);
    length = 2;
    return glyphs.to_unicode(bytes[0], bytes[1]);
  });
}

std::string ps1_to_markup(ByteSpan stream, const GlyphDecoder& decode) {
  std::string out;
  size_t i = 0, size = stream.size();
  char buf[48];
  while (i < size) {
    u8 code = stream[i];
    if (code >= 0x20) {
      size_t len = 1;
      const char32_t cp = decode(stream.subspan(i), len);
      if (cp) {
        out += u32_to_utf8(std::u32string_view(&cp, 1));
      } else {
        out += "[";
        for (size_t k = 0; k < len && i + k < size; ++k) {
          std::snprintf(buf, sizeof buf, "%02x", stream[i + k]);
          out += buf;
        }
        out += "]";
      }
      i += len;
      continue;
    }
    int na = ctrl_args(code);
    int arg = 0;
    if (i + 1 + static_cast<size_t>(na) <= size) {
      if (na == 1) arg = stream[i + 1];
      else if (na == 2) arg = stream[i + 1] | (stream[i + 2] << 8);
    }
    i += 1 + static_cast<size_t>(na);
    switch (code) {
      case 0x00: out += "{mend}"; break;
      case 0x01: out += "\\n"; break;
      case 0x02: out += "{bpage}"; break;
      case 0x03: out += "{bwait}"; break;
      case 0x04: out += "{wait(" + std::to_string(arg) + ")}"; break;
      case 0x05: out += "{speed(" + std::to_string(arg) + ")}"; break;
      case 0x06: out += "{wend(" + std::to_string(arg) + ")}"; break;
      case 0x07: out += "{item(" + std::to_string(arg) + ")}"; break;
      case 0x08: {
        const char* tag = speaker_tag(arg);
        out += tag ? "{" + std::string(tag) + "%}" : "{name(" + std::to_string(arg) + ")}";
        break;
      }
      case 0x0A: case 0x0B: out += "{num(" + std::to_string(arg) + ")}"; break;
      case 0x0E: out += "{color(" + std::to_string(arg) + ")}"; break;
      case 0x10: out += "{input(" + std::to_string(arg) + ")}"; break;
      case 0x12: out += "{gram(" + std::to_string(arg) + ")}"; break;
      case 0x15: out += "{playwork(" + std::to_string(arg) + ")}"; break;
      case 0x16: out += "{fwait(" + std::to_string(arg) + ")}"; break;
      case 0x17: out += "{fset(" + std::to_string(arg) + ")}"; break;
      case 0x18: out += "{PARTY" + std::to_string(arg) + "%}"; break;
      case 0x19: out += "{itemwork(" + std::to_string(arg) + ")}"; break;
      case 0x1B: out += "{key(" + std::to_string(arg) + ")}"; break;
      case 0x1C: out += "{case(" + std::to_string(arg) + ")}"; break;
      case 0x1E: out += "{suffix(" + std::to_string(arg) + ")}"; break;
      case 0x1F: out += "{accent}"; break;
      default: break;
    }
  }
  return out;
}

std::optional<Bytes> read_room_dialogue_block(const vfs::Vfs& vfs, std::string_view room_name) {
  auto bin = vfs.read("cdrom/map/mapbin/" + std::string(room_name) + ".bin");
  if (!bin) return std::nullopt;
  auto cpt = parse_cpt(*bin);
  if (!cpt || cpt->entries.size() <= 8) return std::nullopt;
  ByteSpan sub = cpt->entries[8].data;
  if (!is_lzss(sub)) return std::nullopt;
  return lzss_decode(sub);
}

const char* room_name_for_id(int room_id) {
  for (const auto& entry : kRoomNames)
    if (entry.id == room_id) return entry.name;
  return nullptr;
}

int room_id_from_name(std::string_view name) {
  for (const auto& entry : kRoomNames)
    if (name == entry.name) return entry.id;
  return -1;
}

// ---------------------------------------------------------------------------------------------- tables
void FieldTable::parse(std::string_view text, bool rule) {
  text = strip_bom(text);
  long long max_room = -1;
  for_each_line(text, [&](std::string_view line) {
    if (line.empty() || line[0] == '#') return;
    size_t t1 = line.find('\t');
    if (t1 == std::string_view::npos) return;
    size_t t2 = line.find('\t', t1 + 1);
    long long room, msg;
    if (!parse_int(line.substr(0, t1), room)) return;
    std::string_view msg_text = line.substr(t1 + 1, t2 == std::string_view::npos ? std::string_view::npos : t2 - t1 - 1);
    if (!parse_int(msg_text, msg)) return;
    bool ok = !rule || room >= max_room;
    max_room = std::max(max_room, room);
    if (!ok) return;
    rows.insert_or_assign(key(static_cast<u32>(room), static_cast<u32>(msg)),
                          t2 == std::string_view::npos ? std::string() : std::string(line.substr(t2 + 1)));
  });
}

void TextTable::parse(std::string_view text) {
  header_.clear();
  rows_.clear();
  by_text_.clear();
  by_num_.clear();
  text = strip_bom(text);
  // Excel "Unicode text": TAB separates cells unless quoted; "" is a quote; line breaks in quotes become LF.
  std::vector<std::vector<std::string>> all;
  std::vector<std::string> cells;
  std::string cur;
  bool inq = false;
  size_t length = text.size();
  for (size_t i = 0; i < length; ++i) {
    char ch = text[i];
    if (inq) {
      if (ch == '"') {
        if (i + 1 < length && text[i + 1] == '"') {
          cur.push_back('"');
          ++i;
        } else {
          inq = false;
        }
      } else if (ch == '\r') {
        if (i + 1 < length && text[i + 1] == '\n') ++i;
        cur.push_back('\n');
      } else {
        cur.push_back(ch);
      }
    } else if (ch == '"' && cur.empty()) {
      inq = true;
    } else if (ch == '\t') {
      cells.push_back(std::move(cur));
      cur.clear();
    } else if (ch == '\r' || ch == '\n') {
      if (ch == '\r' && i + 1 < length && text[i + 1] == '\n') ++i;
      cells.push_back(std::move(cur));
      cur.clear();
      if (std::any_of(cells.begin(), cells.end(), [](const std::string& cell) { return !cell.empty(); }))
        all.push_back(std::move(cells));
      cells.clear();
    } else {
      cur.push_back(ch);
    }
  }
  if (!cur.empty() || !cells.empty()) {
    cells.push_back(std::move(cur));
    all.push_back(std::move(cells));
  }
  if (all.empty()) return;
  header_ = std::move(all.front());
  for (size_t row_index = 1; row_index < all.size(); ++row_index) {
    auto& row = all[row_index];
    for (auto& cell : row) {
      replace_all(cell, "{66}", "\xE2\x80\x9C");
      replace_all(cell, "{99}", "\xE2\x80\x9D");
      replace_all(cell, "\\n", "\n");
    }
    rows_.push_back(std::move(row));
    index_row(static_cast<u32>(rows_.size() - 1));
  }
}

void TextTable::add_row(std::vector<std::string> row) {
  if (row.empty()) return;
  rows_.push_back(std::move(row));
  index_row(static_cast<u32>(rows_.size() - 1));
}

void TextTable::index_row(u32 idx) {
  const std::string& key = rows_[idx][0];
  long long number;
  if (parse_int(key, number)) by_num_[static_cast<u64>(number)] = idx;
  by_text_[key] = idx;
}

void TextTable::overlay(const TextTable& rows,
                        const std::function<void(const std::string&, const std::string&, const std::string&)>& changed) {
  const auto trimmed_lower = [](std::string text) {
    while (!text.empty() && std::isspace(static_cast<unsigned char>(text.back()))) text.pop_back();
    return ascii_lower(text);
  };
  // Each column of the mod's rows -> this table's column with the same heading (-1 = none).
  std::vector<int> target(rows.header_.size(), -1);
  for (size_t col = 1; col < rows.header_.size(); ++col)
    for (size_t mine = 1; mine < header_.size(); ++mine)
      if (trimmed_lower(header_[mine]) == trimmed_lower(rows.header_[col])) target[col] = static_cast<int>(mine);
  for (const std::vector<std::string>& row : rows.rows_) {
    if (row.empty() || row[0].empty()) continue;
    auto found = by_text_.find(row[0]);
    u32 idx = 0;
    if (found != by_text_.end()) {
      idx = found->second;
    } else {
      rows_.emplace_back(header_.empty() ? 1 : header_.size());
      rows_.back()[0] = row[0];
      idx = static_cast<u32>(rows_.size() - 1);
      index_row(idx);
    }
    std::vector<std::string>& mine = rows_[idx];
    for (size_t col = 1; col < row.size() && col < target.size(); ++col) {
      if (target[col] < 0) continue;
      if (mine.size() <= static_cast<size_t>(target[col])) mine.resize(static_cast<size_t>(target[col]) + 1);
      mine[static_cast<size_t>(target[col])] = row[col];
      changed(row[0], header_[static_cast<size_t>(target[col])], row[col]);
    }
  }
}

int TextTable::column(Lang lang) const {
  std::string want = ascii_lower(lang_code(lang));
  for (size_t i = 1; i < header_.size(); ++i) {
    std::string heading = header_[i];
    while (!heading.empty() && std::isspace(static_cast<unsigned char>(heading.back()))) heading.pop_back();
    if (ascii_lower(heading) == want) return static_cast<int>(i);
  }
  return -1;
}

const std::string* TextTable::get(std::string_view key, Lang lang) const {
  int col = column(lang);
  auto it = by_text_.find(std::string(key));
  if (col < 0 || it == by_text_.end()) return nullptr;
  const auto& row = rows_[it->second];
  return static_cast<size_t>(col) < row.size() ? &row[static_cast<size_t>(col)] : nullptr;
}

const std::string* TextTable::get(u64 key, Lang lang) const {
  int col = column(lang);
  auto it = by_num_.find(key);
  if (col < 0 || it == by_num_.end()) return nullptr;
  const auto& row = rows_[it->second];
  return static_cast<size_t>(col) < row.size() ? &row[static_cast<size_t>(col)] : nullptr;
}

// ---------------------------------------------------------------------------------------------- LangTables
namespace {
// `rule` = the game's loading rule (a row after a larger room is dropped); a mod's row file is read without it.
void parse_ex(std::string_view text, std::unordered_map<u64, std::vector<std::string>>& out, bool rule = true) {
  text = strip_bom(text);
  long long max_room = -1;
  for_each_line(text, [&](std::string_view line) {
    size_t t1 = line.find('\t');
    if (t1 == std::string_view::npos) return;
    size_t t2 = line.find('\t', t1 + 1);
    if (t2 == std::string_view::npos) return;
    long long room, msg;
    if (!parse_int(line.substr(0, t1), room) || !parse_int(line.substr(t1 + 1, t2 - t1 - 1), msg)) return;
    bool ok = !rule || room >= max_room;
    max_room = std::max(max_room, room);
    if (!ok) return;
    std::string_view cells = line.substr(t2 + 1);
    std::vector<std::string> variants(50);
    int count = 0;
    size_t pos = 0;
    for (int k = 1; k <= 43; ++k) {
      size_t open = cells.find('{', pos);
      if (open == std::string_view::npos) break;
      size_t cell_end = cells.find('\t', open);
      if (cell_end == std::string_view::npos) cell_end = cells.size();
      variants[static_cast<size_t>(k)] = std::string(cells.substr(open, cell_end - open));
      pos = cell_end;
      ++count;
    }
    if (count == 0) return;
    for (int k = count + 1; k <= 43; ++k) variants[static_cast<size_t>(k)] = variants[static_cast<size_t>(k - 1)];
    for (int k = 44; k <= 48; ++k) variants[static_cast<size_t>(k)] = variants[43];
    out.insert_or_assign(FieldTable::key(static_cast<u32>(room), static_cast<u32>(msg)), std::move(variants));
  });
}

void parse_mesgen(std::string_view text, std::vector<std::pair<std::string, std::vector<std::string>>>& out) {
  out.clear();
  text = strip_bom(text);
  for_each_line(text, [&](std::string_view line) {
    // Empty fields collapse (wcstok semantics).
    std::vector<std::string> toks;
    size_t pos = 0;
    while (pos <= line.size()) {
      size_t comma = line.find(',', pos);
      std::string_view token = line.substr(pos, comma == std::string_view::npos ? std::string_view::npos : comma - pos);
      if (!token.empty()) toks.emplace_back(token);
      if (comma == std::string_view::npos) break;
      pos = comma + 1;
    }
    if (toks.empty()) return;
    std::string key = std::move(toks[0]);
    std::vector<std::string> vals(toks.begin() + 1, toks.end());
    while (vals.size() < 64) vals.push_back(vals.empty() ? std::string() : vals[0]);
    out.emplace_back(std::move(key), std::move(vals));
  });
}

std::vector<TextMod>& text_mod_list() {
  static std::vector<TextMod> mods;
  return mods;
}

// Who set each row while one table merges its mods' rows (lowest priority first): a later mod giving the row different text wins and
// the pair is logged once per run (every LangTables merges the same rows).
class RowSetters {
 public:
  explicit RowSetters(std::string_view member) : member_(member) {}
  void set(const std::string& key, const std::string& value, const std::string& mod) {
    auto [it, added] = seen_.try_emplace(key, mod, value);
    if (added) return;
    if (it->second.first != mod && it->second.second != value) {
      static std::mutex mutex;
      static std::set<std::string> logged;
      const std::string line = std::format("text: {} {}: '{}' wins over '{}'", member_, key, mod, it->second.first);
      std::lock_guard lock(mutex);
      if (logged.insert(line).second) log::info("{}", line);
    }
    it->second = {mod, value};
  }

 private:
  std::string member_;
  std::unordered_map<std::string, std::pair<std::string, std::string>> seen_;
};

// A mod's field text room -> the key its rows are stored under: a room id its [Rooms] lists is that mod room's internal id; any other
// id is the game's own row (the game's text has rows from 1000 on too: the fin_ scenes at 1000 + map id).
long long mod_text_room(const TextMod& mod, long long room) {
  const auto it = room >= 1000 ? mod.rooms.find(static_cast<int>(room)) : mod.rooms.end();
  return it == mod.rooms.end() ? room : it->second;
}

std::atomic<u32>& mods_generation() {
  static std::atomic<u32> generation{0};
  return generation;
}

// A row file's lines with the first cell (the key: 0x-prefixed hex when `hex`, else decimal) of each row `move` maps rewritten; other
// rows as they are.
std::string move_row_keys(std::string_view text, bool hex, const std::function<std::optional<std::string>(unsigned key)>& move) {
  std::string out;
  out.reserve(text.size());
  while (!text.empty()) {
    const size_t end = text.find('\n');
    const std::string_view line = text.substr(0, end == std::string_view::npos ? text.size() : end + 1);
    text.remove_prefix(line.size());
    const size_t tab = line.find('\t');
    std::string_view cell = line.substr(0, tab);
    const bool prefixed = cell.size() > 2 && cell[0] == '0' && (cell[1] == 'x' || cell[1] == 'X');
    if (prefixed) cell.remove_prefix(2);
    unsigned key = 0;
    if (tab != std::string_view::npos && prefixed == hex && !cell.empty() &&
        std::from_chars(cell.data(), cell.data() + cell.size(), key, hex ? 16 : 10).ptr == cell.data() + cell.size()) {
      if (const std::optional<std::string> moved = move(key)) {
        out += *moved;
        out += line.substr(tab);
        continue;
      }
    }
    out += line;
  }
  return out;
}

// A mod's sysmes.txt rows with the keys of its item names (0x00<id>), character names (0x01<id>), element names (0x17<id>), help
// lines (0x1A<id * 3 + line>), key item names (0x18<id>) and monster names (0x19<id>) moved to the records its [Items] / [Characters] /
// [Elements] / [KeyItems] / [Monsters] give those ids; other rows as they are.
std::string mod_record_rows(const TextMod& mod, std::string_view text) {
  if (mod.items.empty() && mod.elements.empty() && mod.key_items.empty() && mod.monsters.empty() && mod.characters.empty())
    return std::string(text);
  return move_row_keys(text, true, [&](unsigned key) -> std::optional<std::string> {
    const unsigned category = key >> 16, index = key & 0xFFFF;
    const std::map<int, int>* ids = category == 0x00                     ? &mod.items
                                    : category == 0x01                     ? &mod.characters
                                    : category == 0x17 || category == 0x1A ? &mod.elements
                                    : category == 0x18                     ? &mod.key_items
                                    : category == 0x19                     ? &mod.monsters
                                                                           : nullptr;
    if (!ids) return std::nullopt;
    const auto record = ids->find(static_cast<int>(category == 0x1A ? index / 3 : index));
    if (record == ids->end()) return std::nullopt;
    const unsigned moved = category == 0x1A ? static_cast<unsigned>(record->second) * 3 + index % 3 : static_cast<unsigned>(record->second);
    return std::format("0x{:02X}{:04X}", category, moved);
  });
}

// A mod's rows of a table keyed by record (<id * lines + line>: waa_spec.txt item and keyitem.txt key item descriptions, 3 lines; ome.txt
// character profiles, 1) moved to the records `ids` give those ids.
std::string mod_id_rows(const std::map<int, int>& ids, unsigned lines, std::string_view text) {
  if (ids.empty()) return std::string(text);
  return move_row_keys(text, false, [&](unsigned key) -> std::optional<std::string> {
    const auto record = ids.find(static_cast<int>(key / lines));
    if (record == ids.end()) return std::nullopt;
    return std::to_string(static_cast<unsigned>(record->second) * lines + key % lines);
  });
}
}  // namespace

u32 text_mods_generation() { return mods_generation().load(); }

void set_text_mods(std::vector<TextMod> mods) {
  for (TextMod& mod : mods) {
    std::map<std::string, std::function<std::optional<Bytes>()>> lower;
    for (auto& [member, read] : mod.files) lower.emplace(ascii_lower(member), std::move(read));
    mod.files = std::move(lower);
  }
  text_mod_list() = std::move(mods);
  ++mods_generation();
}

const std::vector<TextMod>& text_mods() { return text_mod_list(); }

void set_text_mod_ids(std::string_view mod, std::string_view table, std::map<int, int> ids) {
  for (TextMod& entry : text_mod_list()) {
    if (entry.name != mod) continue;
    if (table == "pgdat") entry.elements = std::move(ids);
    else if (table == "waa") entry.items = std::move(ids);
    else if (table == "keyitem") entry.key_items = std::move(ids);
    else if (table == "monster") entry.monsters = std::move(ids);
    else if (table == "scenedat") entry.battles = std::move(ids);
    else if (table == "char") entry.characters = std::move(ids);
    ++mods_generation();
    return;
  }
}

bool LangTables::read_member(std::string_view name, std::string& out) const {
  if (!vfs_) return false;
  auto raw = vfs_->read("lang/" + std::string(name));
  if (!raw) return false;
  out = decode_text_member(*raw);
  return true;
}

void LangTables::each_mod_rows(std::string_view member, const std::function<void(const TextMod&, std::string_view)>& apply) const {
  if (!vfs_) return;
  const std::string want = ascii_lower(member);
  const std::vector<TextMod>& mods = text_mod_list();
  for (auto mod = mods.rbegin(); mod != mods.rend(); ++mod) {
    const auto file = mod->files.find(want);
    if (file == mod->files.end()) continue;
    const std::optional<Bytes> raw = file->second();
    if (!raw) {
      log::warn("text: '{}' text/{} cannot be read", mod->name, member);
      continue;
    }
    apply(*mod, decode_text_member(*raw));
  }
}

void LangTables::merge_field_rows(FieldTable& table, std::string_view member, bool rooms) const {
  RowSetters setters(member);
  each_mod_rows(member, [&](const TextMod& mod, std::string_view text) {
    FieldTable rows;
    rows.parse(text, false);
    for (auto& [key, value] : rows.rows) {
      long long room = static_cast<long long>(key >> 32);
      const u32 msg = static_cast<u32>(key & 0xFFFFFFFFu);
      if (rooms) {
        room = mod_text_room(mod, room);
      } else if (const auto scene = mod.battles.find(static_cast<int>(room)); scene != mod.battles.end()) {
        room = scene->second;
      }
      setters.set(std::format("{} {}", room, msg), value, mod.name);
      table.rows.insert_or_assign(FieldTable::key(static_cast<u32>(room), msg), value);
    }
  });
}

bool LangTables::from_disc() {
  if (!disc_tried_) {
    disc_tried_ = true;
    if (vfs_ && !vfs_->has_archive("lang")) {
      auto source = std::make_shared<Ps1Text>();
      if (source->open(*vfs_)) disc_ = std::move(source);
      else log::warn("text: no lang.dat and the PS1 executable is not a known build");
    }
  }
  return disc_ != nullptr;
}

void LangTables::follow_mods() {
  const u32 now = text_mods_generation();
  if (now == mods_generation_) return;
  mods_generation_ = now;
  // Tables a test set by hand (set_field_csv, ...) stay.
  if (!vfs_) return;
  for (PerLang& per_lang : langs_) per_lang = PerLang{};
  wend_ = FieldTable();
  wend_loaded_ = false;
}

bool LangTables::load_language(Lang lang) {
  follow_mods();
  PerLang& per_lang = per(lang);
  if (per_lang.loaded) return true;
  std::string txt;
  const std::string code = lang_code(lang);
  // Without lang.dat the tables hold only the mods' rows; the rest comes from the PS1 files.
  if (!read_member(code + ".csv", txt) && !from_disc()) return false;
  per_lang.field = FieldTable();
  per_lang.field.parse(txt, true);
  merge_field_rows(per_lang.field, code + ".csv", true);
  if (lang == Lang::Fr || lang == Lang::It || lang == Lang::De || lang == Lang::Es) {
    const std::string ex_member = "Ex_" + code + ".csv";
    if (read_member(ex_member, txt)) parse_ex(txt, per_lang.ex);
    // A mod's per-speaker variants: whole rows, by (room, msg) as the field text.
    RowSetters setters(ex_member);
    each_mod_rows(ex_member, [&](const TextMod& mod, std::string_view text) {
      std::unordered_map<u64, std::vector<std::string>> rows;
      parse_ex(text, rows, false);
      for (auto& [key, variants] : rows) {
        const long long room = mod_text_room(mod, static_cast<long long>(key >> 32));
        const u32 msg = static_cast<u32>(key & 0xFFFFFFFFu);
        std::string joined;
        for (const std::string& variant : variants) joined += variant + '\t';
        setters.set(std::format("{} {}", room, msg), joined, mod.name);
        per_lang.ex.insert_or_assign(FieldTable::key(static_cast<u32>(room), msg), std::move(variants));
      }
    });
  }
  const std::string mesgen_member = lang == Lang::En ? "mesgen_en.csv" : "mesgen.csv";
  if (read_member(mesgen_member, txt)) parse_mesgen(txt, per_lang.mesgen);
  {
    // A mod's mesgen rows replace the row with their key or are added.
    RowSetters setters(mesgen_member);
    each_mod_rows(mesgen_member, [&](const TextMod& mod, std::string_view text) {
      std::vector<std::pair<std::string, std::vector<std::string>>> rows;
      parse_mesgen(text, rows);
      for (auto& [key, values] : rows) {
        std::string joined;
        for (const std::string& value : values) joined += value + ',';
        setters.set(key, joined, mod.name);
        const auto it = std::find_if(per_lang.mesgen.begin(), per_lang.mesgen.end(), [&](const auto& row) { return row.first == key; });
        if (it != per_lang.mesgen.end()) it->second = std::move(values);
        else per_lang.mesgen.emplace_back(key, std::move(values));
      }
    });
  }
  if (read_member("btel_" + code + ".csv", txt)) per_lang.battle.parse(txt, false);
  merge_field_rows(per_lang.battle, "btel_" + code + ".csv", false);
  per_lang.loaded = true;
  return true;
}

bool LangTables::ensure(Lang lang) {
  follow_mods();
  return per(lang).loaded || load_language(lang);
}

void LangTables::ensure_wend() {
  follow_mods();
  if (wend_loaded_) return;
  wend_loaded_ = true;
  std::string txt;
  if (read_member("mess_wend.csv", txt)) wend_.parse(txt, true);
  merge_field_rows(wend_, "mess_wend.csv", true);
}

void LangTables::set_field_csv(Lang lang, std::string_view csv) {
  per(lang).field = FieldTable();
  per(lang).field.parse(csv, true);
  per(lang).loaded = true;
}
void LangTables::set_ex_csv(Lang lang, std::string_view csv) {
  per(lang).ex.clear();
  parse_ex(csv, per(lang).ex);
  per(lang).loaded = true;
}
void LangTables::set_mesgen(Lang lang, std::string_view csv) {
  parse_mesgen(csv, per(lang).mesgen);
  per(lang).loaded = true;
}
void LangTables::set_wend_csv(std::string_view csv) {
  wend_ = FieldTable();
  wend_.parse(csv, true);
  wend_loaded_ = true;
}
void LangTables::set_battle_csv(Lang lang, std::string_view csv) {
  per(lang).battle = FieldTable();
  per(lang).battle.parse(csv, false);
  per(lang).loaded = true;
}

const std::string* LangTables::raw_field(int room_id, int msg, Lang lang) {
  if (!ensure(lang)) return nullptr;
  const std::string* row = per(lang).field.find(static_cast<u32>(room_id), static_cast<u32>(msg));
  return row || !from_disc() ? row : disc_->field(room_id, msg);
}

size_t LangTables::field_row_count(Lang lang) { return ensure(lang) ? per(lang).field.rows.size() : 0; }

std::optional<std::string> LangTables::lookup_field(int room_id, int msg, Lang lang, int speaker, LookupInfo* info, const SpeakerSource* source) {
  if (!ensure(lang)) return std::nullopt;
  PerLang& per_lang = per(lang);
  const std::string* row = per_lang.field.find(static_cast<u32>(room_id), static_cast<u32>(msg));
  if (!row && from_disc()) return lookup_disc_field(room_id, msg, speaker, info);
  if (!row) return std::nullopt;
  std::string base = *row;
  if (lang != Lang::Jp) {
    ensure_wend();
    if (const std::string* wend = wend_.find(static_cast<u32>(room_id), static_cast<u32>(msg))) {
      size_t at = base.find("{wend(");
      if (!wend->empty() && at != std::string::npos) base = base.substr(0, at) + *wend;
    }
  }
  std::string res;
  int sp;
  bool variant = false;
  auto ex = per_lang.ex.find(FieldTable::key(static_cast<u32>(room_id), static_cast<u32>(msg)));
  if (ex != per_lang.ex.end() && !ex->second[1].empty()) {
    sp = detect_speaker(ex->second[1], speaker, lang, source);
    variant = true;
    res = sp != 0 && sp < 50 ? ex->second[static_cast<size_t>(sp)] : base;
  } else {
    res = base;
    sp = detect_speaker(res, speaker, lang, source);
  }
  for (size_t entry = 0; entry < per_lang.mesgen.size(); ++entry) {
    const auto& [key, vals] = per_lang.mesgen[entry];
    // Every occurrence is replaced, searching again from the start after each one. The bound only stops a modded value that
    // contains its own key from growing the text forever; no real message comes near it.
    int replaced = 0;
    for (size_t at = res.find(key); at != std::string::npos && replaced < kMaxMesgenReplacements; at = res.find(key), ++replaced) {
      std::string rep = static_cast<size_t>(sp) < vals.size() ? vals[static_cast<size_t>(sp)] : vals[0];
      if (lang == Lang::En && entry == 26 && sp == 14 && room_id == 0x1D6 && (msg == 0 || msg == 3 || msg == 6)) rep = "ah";
      res.replace(at, key.size(), rep);
    }
  }
  replace_all(res, "\\n", "\n");
  replace_all(res, "{n/a}", "");
  if (lang != Lang::Jp) res = normalise_nonjp(res, lang);
  if (info) {
    info->speaker = sp;
    info->variant = variant;
  }
  return res;
}

std::optional<std::string> LangTables::lookup_disc_field(int room_id, int msg, int speaker, LookupInfo* info) {
  const std::string* markup = disc_->field(room_id, msg);
  if (!markup) return std::nullopt;
  const Lang lang = disc_->build().lang;
  const int sp = detect_speaker(*markup, speaker, lang, nullptr);
  std::string res = disc_->resolve_grammar(*markup, sp);
  // No non-JP normalisation: the disc's own font draws every code it decodes to (the choice indent stays the 12-pixel blank U+3000).
  replace_all(res, "\\n", "\n");
  if (info) {
    info->speaker = sp;
    info->variant = false;
  }
  return res;
}

Message LangTables::field_message(int room_id, int msg, Lang lang, int speaker, const SpeakerSource* source) {
  auto markup = lookup_field(room_id, msg, lang, speaker, nullptr, source);
  if (from_disc() && !per(lang).field.find(static_cast<u32>(room_id), static_cast<u32>(msg))) lang = disc_->build().lang;
  if (!markup) {
    Message message = parse_markup("MESSAGE NOT FOUND{mend}", Lang::Jp);
    message.source = "MESSAGE NOT FOUND";
    return message;
  }
  return parse_markup(*markup, lang);
}

const std::string* LangTables::battle_event(u32 battle_id, u32 msg, Lang lang) {
  if (!ensure(lang)) return nullptr;
  const std::string* row = per(lang).battle.find(battle_id, msg);
  return row || !from_disc() ? row : disc_->battle_event(battle_id, msg);
}

void LangTables::set_table(std::string_view name, std::string_view utf8) { tables_[std::string(name)].parse(utf8); }

const TextTable* LangTables::table(std::string_view name) {
  std::string key(name);
  auto it = tables_.find(key);
  if (it != tables_.end()) return &it->second;
  if (tables_tried_[key]) return nullptr;
  tables_tried_[key] = true;
  std::string txt;
  std::optional<TextTable> disc_table;
  if (!read_member(key + ".txt", txt) && !(from_disc() && (disc_table = disc_->table(key)))) return nullptr;
  TextTable& loaded = tables_[key];
  if (disc_table) loaded = std::move(*disc_table);
  else loaded.parse(txt);
  // The mods' rows (a header row naming the columns they set, then their rows).
  RowSetters setters(key + ".txt");
  each_mod_rows(key + ".txt", [&](const TextMod& mod, std::string_view text) {
    TextTable rows;
    const std::string moved = key == "sysmes"     ? mod_record_rows(mod, text)
                              : key == "waa_spec" ? mod_id_rows(mod.items, 3, text)
                              : key == "keyitem"  ? mod_id_rows(mod.key_items, 3, text)
                              : key == "ome"      ? mod_id_rows(mod.characters, 1, text)
                                                  : std::string(text);
    rows.parse(moved);
    loaded.overlay(rows, [&](const std::string& row, const std::string& heading, const std::string& value) {
      setters.set(row + " " + heading, value, mod.name);
    });
  });
  return &loaded;
}

const std::string* LangTables::sysmes(u32 key, Lang lang) {
  const TextTable* sysmes_table = table("sysmes");
  return sysmes_table ? sysmes_table->get(static_cast<u64>(key), lang) : nullptr;
}
const std::string* LangTables::menu_text(u32 addr, Lang lang) {
  const TextTable* menu_table = table("menutest");
  return menu_table ? menu_table->get(static_cast<u64>(addr), lang) : nullptr;
}
const std::string* LangTables::battle_message(u32 id, Lang lang) {
  const TextTable* battle_table = table("btmes");
  return battle_table ? battle_table->get(static_cast<u64>(id), lang) : nullptr;
}

std::u32string LangTables::default_name(int speaker, Lang lang) {
  const std::string* text = sysmes(0x10000u + static_cast<u32>(speaker), lang);
  std::u32string name;
  if (text && !text->empty()) {
    name = utf8_to_u32(*text);
  } else if (const char* tag = speaker_tag(speaker)) {
    for (const char* ch = tag; *ch; ++ch)
      name.push_back(ch == tag ? static_cast<char32_t>(*ch) : static_cast<char32_t>(std::tolower(*ch)));
  }
  if (name.size() > 15) name.resize(15);
  return name;
}

int LangTables::speaker_id_for_name(std::string_view name, Lang lang) {
  if (name.empty()) return -1;
  const std::string needle = ascii_lower(name);
  for (int id = 0; id < 50; ++id) {
    if (id >= 44 && id <= 48) continue;
    const std::string cand = ascii_lower(u32_to_utf8(default_name(id, lang)));
    if (!cand.empty() && cand == needle) return id;
  }
  return -1;
}

std::string clean_dialogue_page(std::string_view raw, std::string* speaker_name, bool strip_colon_header) {
  if (speaker_name) speaker_name->clear();
  constexpr std::string_view kOpenQuote = "\xE3\x80\x8C";
  constexpr std::string_view kCloseQuote = "\xE3\x80\x8D";
  constexpr std::string_view kFullSpace = "\xE3\x80\x80";
  constexpr std::string_view kNbsp = "\xC2\xA0";
  constexpr std::string_view kFullColon = "\xEF\xBC\x9A";
  constexpr std::string_view kInvExcl = "\xC2\xA1";
  constexpr std::string_view kEmDash = "\xE2\x80\x94";
  constexpr std::string_view kOpenGuil = "\xC2\xAB";
  constexpr std::string_view kCloseGuil = "\xC2\xBB";

  const auto blank_prefix = [&](std::string_view sv, bool include_nl) -> size_t {
    if (sv.empty()) return 0;
    const char ch = sv[0];
    if (ch == ' ' || ch == '\t' || (include_nl && (ch == '\n' || ch == '\r'))) return 1;
    if (sv.starts_with(kFullSpace)) return kFullSpace.size();
    if (sv.starts_with(kNbsp)) return kNbsp.size();
    return 0;
  };
  const auto trim_view = [&](std::string_view sv, bool include_nl) {
    while (const size_t step = blank_prefix(sv, include_nl)) sv.remove_prefix(step);
    while (!sv.empty()) {
      const char ch = sv.back();
      if (ch == ' ' || ch == '\t' || (include_nl && (ch == '\n' || ch == '\r'))) {
        sv.remove_suffix(1);
      } else if (sv.ends_with(kFullSpace)) {
        sv.remove_suffix(kFullSpace.size());
      } else if (sv.ends_with(kNbsp)) {
        sv.remove_suffix(kNbsp.size());
      } else {
        break;
      }
    }
    return sv;
  };
  const auto unclosed_open_quote = [&](std::string_view sv) {
    if (!sv.starts_with(kOpenQuote)) return false;
    int depth = 0;
    for (size_t i = 0; i < sv.size();) {
      if (sv.substr(i).starts_with(kOpenQuote)) {
        ++depth;
        i += kOpenQuote.size();
      } else if (sv.substr(i).starts_with(kCloseQuote)) {
        if (--depth == 0) return false;
        i += kCloseQuote.size();
      } else {
        ++i;
      }
    }
    return depth > 0;
  };

  std::string_view body = trim_view(raw, true);
  bool stripped_header = false;
  if (const size_t nl = body.find('\n'); nl != std::string_view::npos) {
    const std::string_view first = trim_view(body.substr(0, nl), false);
    const std::string_view rest = trim_view(body.substr(nl + 1), true);
    if (!first.empty() && unclosed_open_quote(rest)) {
      if (speaker_name) *speaker_name = std::string(first);
      body = rest.substr(kOpenQuote.size());
      stripped_header = true;
    } else if (strip_colon_header && !first.empty()) {
      std::string_view name;
      if (first.ends_with(":")) name = trim_view(first.substr(0, first.size() - 1), false);
      else if (first.ends_with(kFullColon)) name = trim_view(first.substr(0, first.size() - kFullColon.size()), false);
      const bool looks_like_sentence = name.find('!') != std::string_view::npos || name.find(kInvExcl) != std::string_view::npos ||
                                       name.starts_with(kEmDash) ||
                                       (name.starts_with(kOpenGuil) && name.find(kCloseGuil) == std::string_view::npos);
      if (!name.empty() && !looks_like_sentence) {
        if (speaker_name) *speaker_name = std::string(name);
        body = rest;
        stripped_header = true;
      }
    }
  }
  if (!stripped_header && unclosed_open_quote(body)) body.remove_prefix(kOpenQuote.size());

  std::string out;
  out.reserve(body.size());
  bool pending_space = false;
  for (size_t i = 0; i < body.size();) {
    if (const size_t step = blank_prefix(body.substr(i), true)) {
      if (!out.empty()) pending_space = true;
      i += step;
      continue;
    }
    if (pending_space) {
      out.push_back(' ');
      pending_space = false;
    }
    out.push_back(body[i++]);
  }
  return out;
}

namespace {

bool is_dialogue_formatting(TokKind kind) {
  return kind == TokKind::Color || kind == TokKind::Italic || kind == TokKind::Speed || kind == TokKind::Case ||
         kind == TokKind::Delay || kind == TokKind::Accent || kind == TokKind::Wait || kind == TokKind::AutoClose ||
         kind == TokKind::FWait || kind == TokKind::FSet;
}

bool is_blank_u32(char32_t ch) { return ch == U' ' || ch == U'\t' || ch == U'\r' || ch == 0x3000u || ch == 0x00A0u; }

struct PageHints {
  int tag_speaker = -1;
  bool item_line2 = false;
  bool jp_thought_header = false;
};

// Inspects one unflattened page slice [from, to) for a pure character-tag speaker header on line 1 and an item token on line 2.
PageHints inspect_dialogue_page(const std::vector<Token>& tokens, size_t from, size_t to, int last_speaker, const SpeakerSource* speakers) {
  PageHints hints;
  size_t cur = from;
  bool hide = false;
  while (cur < to) {
    const Token& tok = tokens[cur];
    if (is_dialogue_formatting(tok.kind) || tok.kind == TokKind::Newline) {
      ++cur;
      continue;
    }
    if (tok.kind == TokKind::HideName) {
      hide = true;
      ++cur;
      continue;
    }
    if (tok.kind == TokKind::Text && std::all_of(tok.text.begin(), tok.text.end(), is_blank_u32)) {
      ++cur;
      continue;
    }
    break;
  }
  size_t nl = cur;
  while (nl < to && tokens[nl].kind != TokKind::Newline) ++nl;
  if (nl >= to) return hints;

  size_t l2 = nl + 1;
  char32_t l2_first = 0;
  while (l2 < to) {
    const Token& tok = tokens[l2];
    if (is_dialogue_formatting(tok.kind) || tok.kind == TokKind::Newline || tok.kind == TokKind::HideName) {
      ++l2;
      continue;
    }
    if (tok.kind == TokKind::Text) {
      auto it = std::find_if_not(tok.text.begin(), tok.text.end(), is_blank_u32);
      if (it == tok.text.end()) {
        ++l2;
        continue;
      }
      l2_first = *it;
    }
    break;
  }
  if (l2 < to && (tokens[l2].kind == TokKind::ItemWork || tokens[l2].kind == TokKind::Item)) hints.item_line2 = true;

  if (hide || cur >= nl) return hints;
  const Token& first = tokens[cur];
  int cand = -1;
  if (first.kind == TokKind::Name) cand = first.arg == 10 && last_speaker == 18 ? 18 : first.arg;
  else if (first.kind == TokKind::PartyName && speakers && speakers->party_char) cand = speakers->party_char(first.arg);
  else if (first.kind == TokKind::PlayWork && first.arg == 0 && speakers && speakers->script_char) cand = speakers->script_char();
  if (cand < 0) return hints;

  std::u32string trail;
  for (size_t k = cur + 1; k < nl; ++k) {
    const Token& tok = tokens[k];
    if (is_dialogue_formatting(tok.kind)) continue;
    if (tok.kind != TokKind::Text) return hints;
    for (char32_t ch : tok.text)
      if (!is_blank_u32(ch)) trail.push_back(ch);
  }
  if (trail == U":" || trail == U"\xFF1A") {
    hints.tag_speaker = cand;
  } else if (trail.empty() && (l2_first == 0x300Cu || l2_first == 0xFF08u)) {
    hints.tag_speaker = cand;
    hints.jp_thought_header = l2_first == 0xFF08u;
  }
  return hints;
}

}  // namespace

std::vector<DialoguePage> extract_dialogue_pages(const Message& raw, const Message& flat, LangTables& tables, Lang lang,
                                                 int show_speaker, int last_speaker, const SpeakerSource* speakers,
                                                 const std::function<std::string(int)>& button_name) {
  std::vector<std::string> raw_pages(1);
  for (const Token& token : flat.tokens) {
    if (token.kind == TokKind::Text) {
      raw_pages.back() += u32_to_utf8(token.text);
    } else if (token.kind == TokKind::Newline) {
      raw_pages.back() += '\n';
    } else if (token.kind == TokKind::Page) {
      raw_pages.emplace_back();
    } else if (token.kind == TokKind::End) {
      break;
    } else if (token.kind == TokKind::Button && token.arg >= 0 && token.arg <= 3 && button_name) {
      raw_pages.back() += button_name(token.arg);
    }
  }

  std::vector<std::pair<size_t, size_t>> msg_pages;
  size_t start = 0;
  for (size_t i = 0; i < raw.tokens.size(); ++i) {
    if (raw.tokens[i].kind == TokKind::Page) {
      msg_pages.emplace_back(start, i);
      start = i + 1;
    } else if (raw.tokens[i].kind == TokKind::End) {
      msg_pages.emplace_back(start, i);
      start = raw.tokens.size();
      break;
    }
  }
  if (start < raw.tokens.size() || msg_pages.empty()) msg_pages.emplace_back(start, raw.tokens.size());

  std::vector<DialoguePage> pages;
  pages.reserve(raw_pages.size());
  int cur_speaker = show_speaker > 0 ? show_speaker : -1;
  for (size_t i = 0; i < raw_pages.size(); ++i) {
    const PageHints hints =
        i < msg_pages.size() ? inspect_dialogue_page(raw.tokens, msg_pages[i].first, msg_pages[i].second, last_speaker, speakers) : PageHints{};
    std::string_view page_raw = raw_pages[i];
    if (hints.jp_thought_header) {
      while (!page_raw.empty() && (page_raw.front() == '\n' || page_raw.front() == '\r')) page_raw.remove_prefix(1);
      if (const size_t nl = page_raw.find('\n'); nl != std::string_view::npos) page_raw.remove_prefix(nl + 1);
    }
    std::string header_name;
    const bool strip_colon = !hints.item_line2 && (i == 0 || hints.tag_speaker >= 0);
    std::string cleaned = clean_dialogue_page(page_raw, &header_name, strip_colon);
    if (i > 0 && !hints.item_line2 && !strip_colon && header_name.empty()) {
      std::string cand_name;
      std::string cand_cleaned = clean_dialogue_page(page_raw, &cand_name, true);
      if (!cand_name.empty() && tables.speaker_id_for_name(cand_name, lang) >= 0) {
        header_name = std::move(cand_name);
        cleaned = std::move(cand_cleaned);
      }
    }
    if (hints.tag_speaker >= 0) {
      cur_speaker = hints.tag_speaker;
    } else if (!header_name.empty()) {
      if (const int id = tables.speaker_id_for_name(header_name, lang); id >= 0) cur_speaker = id;
      else if (i == 0 && show_speaker <= 0) cur_speaker = -1;
    }
    pages.push_back({std::move(cleaned), cur_speaker});
  }
  return pages;
}

std::u32string LangTables::item_name(int item_id, Lang lang) {
  const std::string* text = sysmes(static_cast<u32>(item_id), lang);
  return text ? utf8_to_u32(*text) : std::u32string();
}

TextContext LangTables::make_context(Lang lang) {
  TextContext context;
  context.speaker_name = [this, lang](int id) { return default_name(id, lang); };
  context.party_name = [this, lang](int slot) { return default_name(slot < 0 ? 0 : slot, lang); };
  context.item_name = [this, lang](int id) { return item_name(id, lang); };
  context.script_name = [this, lang](int var) { return default_name(var, lang); };
  context.script_item = [this, lang](int var) { return item_name(var, lang); };
  return context;
}

}  // namespace oc::import
