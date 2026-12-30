#include "data/char_name.h"

#include <algorithm>
#include <mutex>
#include <string_view>

namespace oc::data {

bool usable_name(const std::u32string& name, import::Lang lang) {
  if (name.empty() || name.find(U'�') != std::u32string::npos || name.find_first_not_of(U"　 ") == std::u32string::npos) return false;
  if (lang != import::Lang::Jp)
    for (char32_t ch : name)
      if (ch >= 0x3000) return false;
  return true;
}

bool shows_lynx(int char_id, int body, NameContext context, bool keep_custom) {
  if (char_id != 0 || body != kLynxBody) return false;
  return context == NameContext::Menu || !keep_custom;
}

std::u32string own_name(int char_id, const CharNames& names, bool title) {
  std::u32string name;
  if (names.custom)
    if (const auto it = names.custom->find(char_id); it != names.custom->end() && usable_name(it->second, names.lang)) name = it->second;
  if (name.empty() && names.tables) name = names.tables->default_name(char_id, names.lang);
  if (title && names.lang == import::Lang::Jp && char_id == 5) name += U"大佐";
  return name;
}

namespace {
std::mutex razzly_mutex;
std::string razzly_prefix;
bool razzly_jp = false;
}  // namespace

void set_razzly_prefix(const std::u32string& name, import::Lang lang) {
  const bool jp = lang == import::Lang::Jp;
  const std::u32string head = name.substr(0, jp ? 2 : 3);
  std::lock_guard<std::mutex> lock(razzly_mutex);
  razzly_prefix = import::u32_to_utf8(head);
  razzly_jp = jp;
}

std::string tech_label(int element_id, std::string row) {
  constexpr int kFirstRazzlyTech = 199, kLastRazzlyTech = 201;
  if (element_id < kFirstRazzlyTech || element_id > kLastRazzlyTech || row.empty()) return row;
  constexpr std::string_view kGlyph = "\xCE\xB2";
  constexpr std::string_view kNameCode = "{RAZ%}";
  std::string prefix;
  bool jp = false;
  {
    std::lock_guard<std::mutex> lock(razzly_mutex);
    prefix = razzly_prefix;
    jp = razzly_jp;
  }
  std::string rest = row.rfind(kGlyph, 0) == 0 ? row.substr(kGlyph.size()) : row;
  // The row may still hold the name code itself: it expands to her first glyphs, as in the game's own text.
  if (const size_t code = rest.find(kNameCode); code != std::string::npos) {
    if (prefix.empty()) return std::string(kGlyph) + rest;
    rest.replace(code, kNameCode.size(), prefix);
    return std::string(kGlyph) + rest;
  }
  if (jp || prefix.empty()) return std::string(kGlyph) + rest;
  const auto lower = [](char ch) { return static_cast<char>(ch >= 'A' && ch <= 'Z' ? ch + 32 : ch); };
  const std::string want = prefix + "-";
  const bool has_prefix = rest.size() >= want.size() && std::equal(want.begin(), want.end(), rest.begin(), [&](char a, char b) { return lower(a) == lower(b); });
  return std::string(kGlyph) + (has_prefix ? rest : want + rest);
}

std::u32string character_name(int char_id, int body, NameContext context, bool keep_custom, const CharNames& names, bool title) {
  if (shows_lynx(char_id, body, context, keep_custom) && names.tables) return names.tables->default_name(kLynxBody, names.lang);
  return own_name(char_id, names, title);
}

bool is_default_name(int char_id, const std::u32string& name, const CharNames& names) {
  return names.tables && name == names.tables->default_name(char_id, names.lang);
}

std::u32string learned_tech_name(const CharNames& names) {
  if (!names.tables || (names.custom && names.custom->contains(kMojo))) return {};
  const import::TextTable* rows = names.tables->table("cmnmes");
  const std::string* text = rows ? rows->get(std::string_view("ハッピーダン"), names.lang) : nullptr;
  return text ? import::utf8_to_u32(*text) : std::u32string();
}

const char* unnamed_kid_label(import::Lang lang) {
  switch (lang) {
    case import::Lang::Fr: return "???";
    case import::Lang::It: return "Ragazza";
    case import::Lang::De: return "Mädchen";
    case import::Lang::Es: return "Chica";
    case import::Lang::Jp: return "旅の娘";
    default: return "Girl";
  }
}

}  // namespace oc::data
