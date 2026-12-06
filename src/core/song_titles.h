#pragma once
// The jukebox's song titles. The game data names none of its songs, so titles come only from the player's opencross.ini [Jukebox] and
// the enabled mods' mod.ini [Jukebox]: one line per title, "Name<N> = <title>" or "Name<N>.<language> = <title>" (N = the number the
// jukebox shows, the song id + 1; language en fr it de es jp, the [Game] Language codes; the title UTF-8).
#include <array>
#include <map>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace oc::jukebox {

// The text languages in [Game] Language order (0 en, 1 fr, 2 it, 3 de, 4 es, 5 jp).
inline constexpr int kLanguages = 6;

// A title line's key: the song id (N - 1) and the language (0..kLanguages - 1, or -1 for the line without one).
struct TitleKey {
  int song = 0;
  int language = -1;
};
// "Name<N>" or "Name<N>.<language>", any case, N 1..9999; nullopt for anything else.
std::optional<TitleKey> parse_key(std::string_view key);

// Per song id: the title of each language, then the language-less one; empty = not given.
struct Titles {
  std::map<int, std::array<std::string, kLanguages + 1>> songs;
};

// Adds one source's lines. A song an earlier source already names keeps that source's titles, so the sources go in in precedence order
// (the player's ini, then the mods in list order); within one source a repeated key keeps its last title. Returns the keys of the lines
// that give no title (a key parse_key refuses, an empty title).
std::vector<std::string> add(Titles& titles, std::span<const std::pair<std::string, std::string>> lines);

// The title of song id `song` in `language` (0..kLanguages - 1), else its language-less one; empty when it has neither.
std::string title(const Titles& titles, int song, int language);

}  // namespace oc::jukebox
