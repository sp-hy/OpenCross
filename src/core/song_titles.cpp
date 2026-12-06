#include "core/song_titles.h"

#include <charconv>

namespace oc::jukebox {

namespace {

constexpr const char* kLanguageCodes[kLanguages] = {"en", "fr", "it", "de", "es", "jp"};
constexpr int kLastNumber = 9999;

char lower(char letter) { return letter >= 'A' && letter <= 'Z' ? static_cast<char>(letter + 32) : letter; }

bool same(std::string_view left, std::string_view right) {
  if (left.size() != right.size()) return false;
  for (size_t i = 0; i < left.size(); ++i)
    if (lower(left[i]) != lower(right[i])) return false;
  return true;
}

}  // namespace

std::optional<TitleKey> parse_key(std::string_view key) {
  constexpr std::string_view kPrefix = "Name";
  if (key.size() <= kPrefix.size() || !same(key.substr(0, kPrefix.size()), kPrefix)) return std::nullopt;
  key.remove_prefix(kPrefix.size());
  const size_t dot = key.find('.');
  const std::string_view digits = key.substr(0, dot);
  int number = 0;
  const auto parsed = std::from_chars(digits.data(), digits.data() + digits.size(), number);
  if (digits.empty() || parsed.ec != std::errc() || parsed.ptr != digits.data() + digits.size() || number < 1 || number > kLastNumber)
    return std::nullopt;
  TitleKey out{number - 1, -1};
  if (dot == std::string_view::npos) return out;
  const std::string_view code = key.substr(dot + 1);
  for (int language = 0; language < kLanguages; ++language)
    if (same(code, kLanguageCodes[language])) out.language = language;
  if (out.language < 0) return std::nullopt;
  return out;
}

std::vector<std::string> add(Titles& titles, std::span<const std::pair<std::string, std::string>> lines) {
  std::vector<std::string> refused;
  std::map<int, std::array<std::string, kLanguages + 1>> source;
  for (const auto& [key, value] : lines) {
    const std::optional<TitleKey> parsed = parse_key(key);
    if (!parsed || value.empty()) {
      refused.push_back(key);
      continue;
    }
    source[parsed->song][parsed->language < 0 ? kLanguages : parsed->language] = value;
  }
  for (auto& [song, names] : source) titles.songs.try_emplace(song, std::move(names));
  return refused;
}

std::string title(const Titles& titles, int song, int language) {
  const auto it = titles.songs.find(song);
  if (it == titles.songs.end()) return {};
  if (language >= 0 && language < kLanguages && !it->second[static_cast<size_t>(language)].empty())
    return it->second[static_cast<size_t>(language)];
  return it->second[kLanguages];
}

}  // namespace oc::jukebox
