#include "core/features.h"

#include <algorithm>
#include <array>
#include <charconv>
#include <format>

#include "core/song_titles.h"

namespace oc::features {

namespace {

// Party swap: a battle command that trades the acting PC with a reserve member; the formation is restored after the battle unless
// KeepLineup (battles started by A3; never after a C9 story fight). Reserve = the reserve slots set on the Party screen (FE 5B) and by
// SET_RESERVE; 0 = everyone recruited outside the party. NeedsTelePorter (on by default) = no Swap command before the Tele-Porter is
// owned; TelePorterAnywhere (on by default) = the Tele-Porter works wherever the key-item list opens.
constexpr std::array<Setting, 5> kPartySwapSettings = {{
    {"Enabled", 0, 0, 1, "Party swap in battle"},
    {"KeepLineup", 0, 0, 1, "Keep the swapped party after ordinary battles"},
    {"Reserve", 0, 0, 41, "Reserve slots (0 = everyone outside the party)"},
    {"NeedsTelePorter", 1, 0, 1, "Swap only once the Tele-Porter is found"},
    {"TelePorterAnywhere", 1, 0, 1, "The Tele-Porter works anywhere"},
}};

// Party screen behaviour that differs from the game: ReturnToSlot = a pick returns the cursor to the slot it filled.
constexpr std::array<Setting, 2> kPartyScreenSettings = {{
    {"Enabled", 0, 0, 1, "Party screen tweaks"},
    {"ReturnToSlot", 1, 0, 1, "A pick returns the cursor to the slot it filled"},
}};

// The randomizer (game/randomizer.h): every placement follows from Seed and the stable ids alone. Spread 0 swaps a thing only with one
// of similar value and stage, 100 anywhere. Items / Elements are the tiers, the rest the extras; the randomizer is on while any switch is.
constexpr std::array<Setting, 7> kRandomizerSettings = {{
    {"Seed", 1, 0, 999999999, "Seed: the same seed gives the same game"},
    {"Spread", 0, 0, 100, "Spread: 0 = similar value and stage only, 100 = anywhere"},
    {"Items", 0, 0, 1, "Items: chests and pickups, kill drops and steals, smith stock"},
    {"Elements", 0, 0, 1, "Elements: found in the world (summons too), drops and steals, element shop stock"},
    {"Enemies", 0, 0, 1, "Enemy shuffle: normal encounter groups change areas, scaled to the area they land in"},
    {"StartGear", 0, 0, 1, "Starting equipment (New Game)"},
    {"StartElements", 0, 0, 1, "Starting elements (New Game)"},
}};

// Floating text for what a battle does without a text of its own. One setting per kind of label, the places it shows as switches: bit 0
// over an enemy it is about, bit 1 over a party member, bit 2 on the party member's panel. HideStatusMessages leaves out the game's status
// message when a label says the same, HideSealMessages / HideGuardMessages a colour seal's / guard effect's; HideStealMessages a steal's
// message when its Steals label shows (the miss pop of a failed steal then is that label). The Colour settings are the labels' colours
// by what they tell (0xRRGGBB).
constexpr std::array<const char*, 3> kLabelPlaces = {"Enemies", "Party", "Panel"};
constexpr std::array<Setting, 27> kFloatingTextSettings = {{
    {"Enabled", 0, 0, 1, "Floating text"},
    {"StatusApplied", 3, 0, 7, "Status applied", kLabelPlaces},
    {"StatusResisted", 3, 0, 7, "Status resisted / immune", kLabelPlaces},
    {"StatusCured", 3, 0, 7, "Status cured", kLabelPlaces},
    {"StatusEnded", 3, 0, 7, "Status ended", kLabelPlaces},
    {"StatChanges", 3, 0, 7, "Stat up / down", kLabelPlaces},
    {"Seals", 3, 0, 7, "Colour seals (Anti-Red ...)", kLabelPlaces},
    {"GuardEffects", 3, 0, 7, "Guard effects (Negate Physical / Magic)", kLabelPlaces},
    {"Steals", 3, 0, 7, "Steals", kLabelPlaces},
    {"Traps", 3, 0, 7, "Traps sprung", kLabelPlaces},
    {"WeakResist", 3, 0, 7, "Weak / resist (element colour)", kLabelPlaces},
    {"Counters", 3, 0, 7, "Counter-attacks", kLabelPlaces},
    {"Critical", 3, 0, 7, "Critical hits", kLabelPlaces},
    {"StatusTicks", 4, 0, 7, "Status ticks (poison, regen)", kLabelPlaces},
    {"Stamina", 0, 0, 7, "Stamina gained / lost", kLabelPlaces},
    {"Gauge", 0, 0, 7, "Element level up / down", kLabelPlaces},
    {"HideStatusMessages", 1, 0, 1, "Hide the vanilla status message"},
    {"HideStealMessages", 1, 0, 1, "Hide the vanilla steal outcome text"},
    {"HideSealMessages", 1, 0, 1, "Hide the vanilla colour seal message"},
    {"HideGuardMessages", 1, 0, 1, "Hide the vanilla guard effect message"},
    {"ColourGain", 0x9BF89B, 0, 0xFFFFFF, "Colour: gains (a raised stat, a cure, HP gained)", {}, true},
    {"ColourHarm", 0xF8BAF8, 0, 0xFFFFFF, "Colour: harm (a status, a lowered stat)", {}, true},
    {"ColourFaded", 0xB4B4B4, 0, 0xFFFFFF, "Colour: faded (resisted, ended, a failed steal)", {}, true},
    {"ColourPlain", 0xF8F8F8, 0, 0xFFFFFF, "Colour: plain (counter, stamina, HP lost)", {}, true},
    {"ColourHighlight", 0xF8D14D, 0, 0xFFFFFF, "Colour: highlight (critical, element level)", {}, true},
    {"ColourLoot", 0x7CF8F8, 0, 0xFFFFFF, "Colour: loot (steals, traps)", {}, true},
    {"ColourWeak", 0xF86050, 0, 0xFFFFFF, "Colour: weakness (a weak element hit, a status on a target weak to it)", {}, true},
}};

// Detail panel tweaks (ui/scroll_text.h): the description boxes of the equipment, element, shop and battle element screens show their
// whole text reflowed to the box, scrolled by line. StatusChance adds a line with the chance of an element's statuses (ui/description_text.h);
// ConsumIcon draws a consumable's "(Consum.)" as the x1 icon of its name. SmallText sets the equipment and Elements boxes in the small text,
// 5 rows (without: the game's text size, 4 rows in the Elements box).
constexpr std::array<Setting, 4> kDetailedDescriptionsSettings = {{
    {"Enabled", 0, 0, 1, "Detail panel tweaks"},
    {"StatusChance", 1, 0, 1, "Show hidden element effects"},
    {"ConsumIcon", 0, 0, 1, "(Consum.) replaced by 1x/trap icons"},
    {"SmallText", 0, 0, 1, "Smaller font, 5 rows of text"},
}};

// Pressing A on a save point opens a small Save / Load / Tele-Porter popup.
constexpr std::array<Setting, 1> kEnhancedSavePointsSettings = {{
    {"Enabled", 0, 0, 1, "Save points open a small Save / Load / Tele-Porter popup"},
}};

// Touching a save point heals everyone recruited to full HP (status effects stay).
constexpr std::array<Setting, 1> kSavePointsHealSettings = {{
    {"Enabled", 0, 0, 1, "Save Points Heal"},
}};

// Party swap, the party screen tweaks, the randomizer, floating text and the detail panel tweaks work on the game as shipped (addons).
// The mod UI and model source ops have no setting: a mod's own scripts use them (and check the level first), and name them in Requires
// (mod kits). So does the button panel: the engine's own correction of kji_b01i uses it for the story's code machine, and a mod's script
// can use it for a code of its own.
constexpr std::array<Feature, 11> kFeatures = {{
    {kExtensionRange, 1, "", "Extension ops (FE C0-FE FF)", {}},
    {kPartySwap, 3, "PartySwap", "Party swap", kPartySwapSettings, true,
     "Party swapping made available almost everywhere in the game, including battles. Reserve slots set in the party select menu can "
     "hold a customizable amount of characters (or simply all of them) that are available to swap to during battle. Optionally, these "
     "features are limited to only after party management is unlocked in the vanilla game."},
    {kModUi, 3, "ModUi", "Mod UI", {}, false,
     "Script ops a mod builds its own screens from: panels, text, images, ovals, lists and a cursor the script reads the pick from. Field "
     "script FE C1 to FE CB, FE CE and FE CF."},
    {kPartyScreen, 1, "PartyScreen", "Party screen tweaks", kPartyScreenSettings, true,
     "Party screen (Tele-Porter) behaviour that differs from the game."},
    {kModelSources, 1, "ModelSources", "Models from elsewhere", {}, false,
     "Lets an NPC wear a model from somewhere else: a playable character, another room's model or any battle model. Field script FE D0 "
     "MODEL_SOURCE."},
    {kButtonPanel, 1, "ButtonPanel", "Button panel", {}, false,
     "RDE's on-screen button picker for a code a script reads from the pad: a Circle, Cross or Triangle opens it, and the button picked "
     "on its grid is what the script's key-latch tests read. Field script FE D1 BUTTON_PANEL, just before the tests."},
    {kRandomizer, 1, "Randomizer", "Randomizer", kRandomizerSettings, true,
     "Shuffles what chests, enemies and shops hold, and optionally the encounters and the starting gear, from a seed. Nothing goes into "
     "your saves: switch it on or off at any time."},
    {kFloatingText, 1, "FloatingText", "Floating text", kFloatingTextSettings, true,
     "Floating text in battle for everything the vanilla game has no display for, optionally replacing the vanilla status and steal "
     "messages. Each type can filter by enemies, party members and party panels."},
    {kDetailedDescriptions, 1, "DetailedDescriptions", "Detail panel tweaks", kDetailedDescriptionsSettings, true,
     "The description panels of the equipment, element, shop and battle element screens wrap their text to fit the box. If the text "
     "exceeds the box, it becomes scrollable with the right stick or the keyboard's Page Up and Page Down. Additional toggles include: "
     "display hidden element effects, a smaller font size that allows for showing 5 lines at once, and hiding the (Consum.) tag in favor "
     "of a symbol added to the first line."},
    {kEnhancedSavePoints, 1, "EnhancedSavePoints", "Enhanced Save Points", kEnhancedSavePointsSettings, true,
     "Pressing A on a save point opens a small Save / Load / Use Tele-Porter / Cancel window instead of the full-screen pause menu.",
     Menu::Qol},
    {kSavePointsHeal, 1, "SavePointsHeal", "Save Points Heal", kSavePointsHealSettings, true,
     "Touching a save point restores the HP of every recruited character to full (status effects stay), rings the heal sound and floats a "
     "green counter with the amount over each healed party member.",
     Menu::Qol},
}};

std::string_view trim(std::string_view text) {
  while (!text.empty() && (text.front() == ' ' || text.front() == '\t' || text.front() == '\r')) text.remove_prefix(1);
  while (!text.empty() && (text.back() == ' ' || text.back() == '\t' || text.back() == '\r')) text.remove_suffix(1);
  return text;
}

bool same(std::string_view lhs, std::string_view rhs) {
  return std::equal(lhs.begin(), lhs.end(), rhs.begin(), rhs.end(),
                    [](char a, char b) { return (a >= 'A' && a <= 'Z' ? a + 32 : a) == (b >= 'A' && b <= 'Z' ? b + 32 : b); });
}

// An integer (0x before a hex one, as colours are written), or on / off words for 1 / 0.
bool parse_value(std::string_view text, int& out) {
  if (same(text, "on") || same(text, "true") || same(text, "yes")) return out = 1, true;
  if (same(text, "off") || same(text, "false") || same(text, "no")) return out = 0, true;
  const bool hex = text.size() > 2 && text[0] == '0' && (text[1] == 'x' || text[1] == 'X');
  if (hex) text.remove_prefix(2);
  const auto result = std::from_chars(text.data(), text.data() + text.size(), out, hex ? 16 : 10);
  return result.ec == std::errc() && result.ptr == text.data() + text.size();
}

int setting_index(const Feature& feature, std::string_view key) {
  for (size_t k = 0; k < feature.settings.size(); ++k)
    if (same(feature.settings[k].key, key)) return static_cast<int>(k);
  return -1;
}

// The randomizer's former master switch: 0 turns every switch off, 1 changes nothing.
bool legacy_switch(const Feature& feature, std::string_view key) {
  return feature.id == kRandomizer && same(key, "Enabled") && setting_index(feature, key) < 0 && setting_index(feature, "Items") >= 0;
}

}  // namespace

std::span<const Feature> table() { return kFeatures; }

const Feature* find(std::span<const Feature> features, int id) {
  for (const Feature& feature : features)
    if (feature.id == id) return &feature;
  return nullptr;
}

const Feature* find(std::span<const Feature> features, std::string_view section) {
  for (const Feature& feature : features)
    if (*feature.section && same(feature.section, section)) return &feature;
  return nullptr;
}

int level(int id) {
  const Feature* feature = find(table(), id);
  return feature ? feature->level : 0;
}

std::span<const OwnIdSection> own_id_sections() {
  static constexpr OwnIdSection kSections[] = {{"Elements", "pgdat", kModElementFirst, kModElementLast},
                                               {"ElementShops", "el_shop", kModShopFirst, kModShopLast},
                                               {"Smiths", "waa_shop", kModShopFirst, kModShopLast},
                                               {"TradingPosts", "trade", kModShopFirst, kModShopLast},
                                               {"Monsters", "monster", kModMonsterFirst, kModMonsterLast},
                                               {"Formations", "scenedat", kModFormationFirst, kModFormationLast},
                                               {"Items", "waa", kModItemFirst, kModItemLast},
                                               {"KeyItems", "keyitem", kModKeyItemFirst, kModKeyItemLast},
                                               {"Characters", "char", kModCharacterFirst, kModCharacterLast}};
  return kSections;
}

bool is_record_name(std::string_view name) {
  if (name.empty() || name.front() < 'a' || name.front() > 'z') return false;
  return std::all_of(name.begin(), name.end(),
                     [](char letter) { return (letter >= 'a' && letter <= 'z') || (letter >= '0' && letter <= '9') || letter == '_'; });
}

// Comments are whole lines (; or #), as in opencross.ini. Keys before the first section, lines without '=' and a [Mod] key that is not
// one of the four are problems; repeated sections are merged.
Manifest parse_manifest(std::string_view text) {
  Manifest out;
  Manifest::Section* current = nullptr;
  bool in_mod = false, in_rooms = false, in_vars = false, in_jukebox = false, any_section = false;
  const OwnIdSection* in_ids = nullptr;
  int line_no = 0;
  while (!text.empty()) {
    const size_t nl = text.find('\n');
    const std::string_view line = trim(text.substr(0, nl));
    text = nl == std::string_view::npos ? std::string_view{} : text.substr(nl + 1);
    ++line_no;
    if (line.empty() || line.front() == ';' || line.front() == '#') continue;
    if (line.front() == '[') {
      const size_t close = line.find(']');
      const std::string_view name = trim(line.substr(1, close == std::string_view::npos ? std::string_view::npos : close - 1));
      if (close == std::string_view::npos || name.empty()) {
        out.problems.push_back(std::format("line {}: bad section header", line_no));
        current = nullptr, in_mod = in_rooms = in_vars = in_jukebox = false, in_ids = nullptr;
        continue;
      }
      any_section = true;
      in_mod = same(name, "Mod");
      in_rooms = same(name, "Rooms");
      in_vars = same(name, "Variables");
      in_jukebox = same(name, "Jukebox");
      in_ids = nullptr;
      for (const OwnIdSection& section : own_id_sections())
        if (same(name, section.section)) in_ids = &section;
      current = nullptr;
      if (in_mod || in_rooms || in_vars || in_jukebox || in_ids) continue;
      const auto it = std::find_if(out.sections.begin(), out.sections.end(), [&](const Manifest::Section& section) { return same(section.name, name); });
      if (it != out.sections.end()) {
        current = &*it;
      } else {
        out.sections.push_back({std::string(name), {}});
        current = &out.sections.back();
      }
      continue;
    }
    const size_t eq = line.find('=');
    if (eq == std::string_view::npos || !any_section) {
      out.problems.push_back(std::format("line {}: {}", line_no, any_section ? "no '='" : "a key before any section"));
      continue;
    }
    const std::string_view key = trim(line.substr(0, eq)), value = trim(line.substr(eq + 1));
    if (in_mod) {
      if (same(key, "Name")) out.name = value;
      else if (same(key, "Version")) out.version = value;
      else if (same(key, "Author")) out.author = value;
      else if (same(key, "Requires")) {
        std::string_view rest = value;
        while (!rest.empty()) {
          const size_t comma = rest.find(',');
          const std::string_view item = trim(rest.substr(0, comma));
          if (!item.empty()) out.requires_features.emplace_back(item);
          rest = comma == std::string_view::npos ? std::string_view{} : rest.substr(comma + 1);
        }
      } else {
        out.problems.push_back(std::format("line {}: unknown [Mod] key '{}'", line_no, key));
      }
      continue;
    }
    if (in_rooms) {
      // "<id> = <stem>": a room id from kModRoomFirst, a bare file stem (no folder, no extension).
      int id = 0;
      const auto parsed = std::from_chars(key.data(), key.data() + key.size(), id);
      if (parsed.ec != std::errc() || parsed.ptr != key.data() + key.size() || id < kModRoomFirst || id > kModRoomLast) {
        out.problems.push_back(std::format("line {}: [Rooms] '{}' is not a room id {}..{}", line_no, key, kModRoomFirst, kModRoomLast));
      } else if (value.empty() || value.find_first_of("/\\.: ") != std::string_view::npos) {
        out.problems.push_back(std::format("line {}: [Rooms] {}: '{}' is not a file stem", line_no, id, value));
      } else if (std::any_of(out.rooms.begin(), out.rooms.end(), [&](const auto& room) { return room.first == id; })) {
        out.problems.push_back(std::format("line {}: [Rooms] {} is named twice", line_no, id));
      } else {
        std::string stem(value);
        for (char& letter : stem) letter = (letter >= 'A' && letter <= 'Z') ? static_cast<char>(letter + 32) : letter;
        out.rooms.emplace_back(id, std::move(stem));
      }
      continue;
    }
    if (in_ids) {
      // "<id> = <record name>": an id in the section's range, the name of a record a mod adds (tables\<table>.txt).
      int id = 0;
      const auto parsed = std::from_chars(key.data(), key.data() + key.size(), id);
      std::vector<std::pair<int, std::string>>& ids = out.own_ids[in_ids->table];
      if (parsed.ec != std::errc() || parsed.ptr != key.data() + key.size() || id < in_ids->first || id > in_ids->last) {
        out.problems.push_back(
            std::format("line {}: [{}] '{}' is not an id {}..{}", line_no, in_ids->section, key, in_ids->first, in_ids->last));
      } else if (!is_record_name(value)) {
        out.problems.push_back(std::format("line {}: [{}] {}: '{}' is not a record name", line_no, in_ids->section, id, value));
      } else if (std::any_of(ids.begin(), ids.end(), [&](const auto& entry) { return entry.first == id; })) {
        out.problems.push_back(std::format("line {}: [{}] {} is named twice", line_no, in_ids->section, id));
      } else {
        ids.emplace_back(id, std::string(value));
      }
      if (ids.empty()) out.own_ids.erase(in_ids->table);
      continue;
    }
    if (in_vars) {
      // "<handle> = <name>": an even handle from kModVarFirst, a variable name; a name or a handle only once.
      const bool hex = key.size() > 2 && key[0] == '0' && (key[1] == 'x' || key[1] == 'X');
      const std::string_view digits = hex ? key.substr(2) : key;
      int handle = 0;
      const auto parsed = std::from_chars(digits.data(), digits.data() + digits.size(), handle, hex ? 16 : 10);
      const auto& vars = out.variables;
      if (parsed.ec != std::errc() || parsed.ptr != digits.data() + digits.size() || handle < kModVarFirst || handle > kModVarLast ||
          (handle & 1)) {
        out.problems.push_back(
            std::format("line {}: [Variables] '{}' is not an even handle 0x{:X}..0x{:X}", line_no, key, kModVarFirst, kModVarLast));
      } else if (!is_record_name(value)) {
        out.problems.push_back(std::format("line {}: [Variables] 0x{:X}: '{}' is not a variable name", line_no, handle, value));
      } else if (std::any_of(vars.begin(), vars.end(), [&](const auto& entry) { return entry.first == handle; })) {
        out.problems.push_back(std::format("line {}: [Variables] 0x{:X} is named twice", line_no, handle));
      } else if (std::any_of(vars.begin(), vars.end(), [&](const auto& entry) { return entry.second == value; })) {
        out.problems.push_back(std::format("line {}: [Variables] '{}' has two handles", line_no, value));
      } else {
        out.variables.emplace_back(handle, std::string(value));
      }
      continue;
    }
    if (in_jukebox) {
      if (!jukebox::parse_key(key))
        out.problems.push_back(std::format("line {}: [Jukebox] '{}' is not Name<number> or Name<number>.<language>", line_no, key));
      else if (value.empty())
        out.problems.push_back(std::format("line {}: [Jukebox] {} has no title", line_no, key));
      else
        out.jukebox.emplace_back(std::string(key), std::string(value));
      continue;
    }
    if (current) current->values.emplace_back(std::string(key), std::string(value));
  }
  return out;
}

bool Resolved::enabled(int id) const {
  const auto it = values.find(id);
  return it != values.end() && !it->second.empty() && it->second.front() != 0;
}

int Resolved::value(int id, std::string_view key, std::span<const Feature> features) const {
  const Feature* feature = find(features, id);
  const int index = feature ? setting_index(*feature, key) : -1;
  if (index < 0) return 0;
  const auto it = values.find(id);
  return it != values.end() && static_cast<size_t>(index) < it->second.size() ? it->second[static_cast<size_t>(index)] : feature->settings[static_cast<size_t>(index)].def;
}

// Every feature starts at its defaults; the mods are applied lowest priority first, so the first mod in the list ends up winning each key,
// and the overrides last. A key two mods set to different values is a conflict (the higher mod wins).
Resolved resolve(std::span<const ModInput> mods, std::span<const std::pair<std::string, std::string>> overrides, std::span<const Feature> features) {
  Resolved out;
  for (const Feature& feature : features) {
    std::vector<int>& values = out.values[feature.id];
    for (const Setting& setting : feature.settings) values.push_back(setting.def);
    out.sources[feature.id].assign(feature.settings.size(), std::string());
  }
  auto apply = [&](const std::string& from, const Feature& feature, std::string_view key, std::string_view text) {
    if (legacy_switch(feature, key)) {
      int on = 1;
      if (!parse_value(text, on) || on != 0) return;
      for (const char* name : {"Items", "Elements", "Enemies", "StartGear", "StartElements"}) {
        const size_t slot = static_cast<size_t>(setting_index(feature, name));
        out.values[feature.id][slot] = 0;
        out.sources[feature.id][slot] = from;
      }
      return;
    }
    const int index = setting_index(feature, key);
    if (index < 0) {
      out.issues.push_back({from, std::format("[{}] has no setting '{}'", feature.section, key)});
      return;
    }
    const Setting& setting = feature.settings[static_cast<size_t>(index)];
    int value = 0;
    if (!parse_value(text, value)) {
      out.issues.push_back({from, std::format("[{}] {}: '{}' is not a number", feature.section, setting.key, text)});
      return;
    }
    if (value < setting.min || value > setting.max) {
      out.issues.push_back({from, std::format("[{}] {}: {} is outside {}..{}", feature.section, setting.key, value, setting.min, setting.max)});
      value = std::clamp(value, setting.min, setting.max);
    }
    std::string& source = out.sources[feature.id][static_cast<size_t>(index)];
    int& slot = out.values[feature.id][static_cast<size_t>(index)];
    if (!source.empty() && source != from && slot != value && from != "opencross.ini")
      out.conflicts.push_back({feature.section, setting.key, from, source});
    slot = value;
    source = from;
  };
  for (const ModInput& mod : mods) {
    if (!mod.manifest) continue;
    auto use = [&](std::string_view section) {
      const Feature* feature = find(features, section);
      if (!feature) return;
      std::vector<std::string>& users = out.users[feature->id];
      if (std::find(users.begin(), users.end(), mod.name) == users.end()) users.push_back(mod.name);
    };
    for (const std::string& required : mod.manifest->requires_features) use(required);
    for (const Manifest::Section& section : mod.manifest->sections) use(section.name);
  }
  for (auto mod = mods.rbegin(); mod != mods.rend(); ++mod) {
    if (!mod->manifest) continue;
    for (const std::string& required : mod->manifest->requires_features)
      if (!find(features, required)) out.issues.push_back({mod->name, std::format("needs a newer OpenCross (feature '{}')", required)});
    for (const Manifest::Section& section : mod->manifest->sections) {
      const Feature* feature = find(features, section.name);
      if (!feature) {
        out.issues.push_back({mod->name, std::format("needs a newer OpenCross (feature '{}')", section.name)});
        continue;
      }
      for (const bool legacy : {false, true})
        for (const auto& [key, text] : section.values)
          if (legacy_switch(*feature, key) == legacy) apply(mod->name, *feature, key, text);
    }
  }
  for (const bool legacy : {false, true}) {
    for (const auto& [name, text] : overrides) {
      const size_t dot = name.find('.');
      const Feature* feature = dot == std::string::npos ? nullptr : find(features, std::string_view(name).substr(0, dot));
      if (!feature) {
        if (!legacy) out.issues.push_back({"opencross.ini", std::format("[Features] {}: no such feature", name)});
        continue;
      }
      const std::string_view key = std::string_view(name).substr(dot + 1);
      if (legacy_switch(*feature, key) == legacy) apply("opencross.ini", *feature, key, text);
    }
  }
  return out;
}

bool party_swap_command(const Resolved& resolved, bool has_tele_porter) {
  return resolved.enabled(kPartySwap) && (resolved.value(kPartySwap, "NeedsTelePorter") == 0 || has_tele_porter);
}

bool tele_porter_anywhere(const Resolved& resolved) {
  return resolved.enabled(kPartySwap) && resolved.value(kPartySwap, "TelePorterAnywhere") != 0;
}

}  // namespace oc::features
