#pragma once
// The Floating text addon: the kinds of label, each with its settings key (the defaults are the feature table's), and the label
// colours.
#include <array>
#include <string>

#include "core/types.h"

namespace oc::game::bfloat {

enum Kind { kApplied, kResisted, kCured, kEnded, kStats, kSteals, kTraps, kAffinity, kCounters, kCritical, kTicks, kStamina, kGauge, kSeals, kGuards, kKindCount };

// Where a kind shows, a sum: over the unit it is about when that is an enemy, when it is a party member, and on that party member's
// panel.
enum Place { kOff = 0, kOverEnemy = 1, kOverParty = 2, kOverUnit = 3, kOnPanel = 4, kEverywhere = 7 };

// Whether a label of a kind placed at `place` shows at all for a unit of that side.
constexpr bool shows_for(int place, bool party) { return (place & (party ? kOverParty | kOnPanel : kOverEnemy)) != 0; }

// The addon's settings key of each kind.
inline constexpr std::array<const char*, kKindCount> kKindKeys = {"StatusApplied", "StatusResisted", "StatusCured", "StatusEnded",
                                                                  "StatChanges",   "Steals",         "Traps",       "WeakResist",
                                                                  "Counters",      "Critical",       "StatusTicks", "Stamina",
                                                                  "Gauge",         "Seals",          "GuardEffects"};

// Whether a label already says what the game's status message would (the system message plate at an action's end) for a target of
// that side: `mode` is the mode of the element whose message row it is, -1 for the Frozen row; `cures` its status cure bit. Mode 1
// lands or cures statuses (a colour seal's label is a Seals one), mode 7 sets a stat; any other message (Magnify, Diminish) has no label.
inline bool label_covers_message(int mode, bool cures, bool party, const std::array<u8, kKindCount>& places) {
  switch (mode) {
    case -1:
      return shows_for(places[kApplied], party);
    case 1:
      return shows_for(places[cures ? kCured : kApplied], party) || shows_for(places[kSeals], party) || shows_for(places[kGuards], party);
    case 7:
      return shows_for(places[kStats], party);
    default:
      return false;
  }
}

// Label colours as drawn (white = the damage sheet's white, 248), 0x00BBGGRR; the addon's colour settings (kToneKeys, 0xRRGGBB) replace
// them.
// kWeak is the red colour seal's red (kColourRgb[3]).
enum Tone { kGood, kBad, kMuted, kPlain, kGold, kLoot, kWeak, kToneCount };
inline constexpr std::array<u32, kToneCount> kToneColour = {0x009BF89Bu, 0x00F8BAF8u, 0x00B4B4B4u, 0x00F8F8F8u,
                                                            0x004DD1F8u, 0x00F8F87Cu, 0x005060F8u};
inline constexpr std::array<const char*, kToneCount> kToneKeys = {"ColourGain", "ColourHarm", "ColourFaded",  "ColourPlain",
                                                                  "ColourHighlight", "ColourLoot", "ColourWeak"};
// 0xRRGGBB (a colour setting) <-> 0x00BBGGRR.
constexpr u32 swap_rb(u32 colour) { return ((colour & 0xFF) << 16) | (colour & 0xFF00) | ((colour >> 16) & 0xFF); }

// Colour switches inside a label's text: kToneMark + t draws what follows in tone t, kColourMark + c in colour c (0 green, 1 white,
// 2 black, 3 red, 4 yellow, 5 blue: the menu text's order of the colour names).
constexpr char32_t kToneMark = 0xE000, kColourMark = 0xE010;
inline constexpr std::array<u32, 6> kColourRgb = {0x0060E060u, 0x00F8F8F8u, 0x00A07888u, 0x005060F8u, 0x0050E0F8u, 0x00F8A050u};
constexpr bool is_mark(char32_t ch) { return (ch >= kToneMark && ch < kToneMark + kToneCount) || (ch >= kColourMark && ch < kColourMark + 6); }
inline std::u32string tone_mark(int tone) { return std::u32string(1, static_cast<char32_t>(kToneMark + tone)); }

// The labels' own words, which no game text holds, per language (en fr it de es jp): instant death (KO) and a counter-attack.
inline constexpr std::array<const char32_t*, 6> kWordKo = {U"KO", U"K.O.", U"KO", U"K.O.", U"KO", U"戦闘不能"};
inline constexpr std::array<const char32_t*, 6> kWordCounter = {U"counter", U"riposte", U"contrattacco", U"Konter", U"contraataque", U"カウンター"};
// The guard effects (Negate Physical / Negate Magic: hi bits 15 / 16), short forms of their element names after a cross (immune to).
inline constexpr std::array<const char32_t*, 6> kWordPhysical = {U"×PHY", U"×PHYS", U"×FIS", U"×PHYS", U"×FÍS", U"×物理"};
inline constexpr std::array<const char32_t*, 6> kWordMagic = {U"×MAG", U"×MAG", U"×MAG", U"×MAG", U"×MAG", U"×魔法"};
// Frozen has no plate: its word is the one its message colours (btmes row 6), but for Spanish, whose coloured part is the whole sentence.
inline constexpr const char32_t* kWordFrozenEs = U"Congelado";
// The colour seals' Anti elements (vanilla ids), in the menu text's colour order; a seal's label is its element's name.
inline constexpr std::array<int, 6> kSealElement = {68, 80, 74, 50, 62, 56};
// Weak / resisted element hits: the Japanese fonts' triangles (no word, every language; drawn from kb outside Japanese).
inline constexpr const char32_t* kWeakMark = U"▲";
inline constexpr const char32_t* kResistMark = U"▼";
constexpr bool is_triangle(char32_t ch) { return ch == U'▲' || ch == U'▼'; }

}  // namespace oc::game::bfloat
