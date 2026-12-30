// Engine features (core/features.h): the mod.ini parser, the build's table and the resolution of mods and the player's overrides.
#include <array>
#include <cstdio>
#include <string>
#include <utility>
#include <vector>

#include "core/features.h"

using namespace oc;

static int failures = 0;
#define CHECK(cond)                                                \
  do {                                                             \
    if (!(cond)) {                                                 \
      std::printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond); \
      ++failures;                                                  \
    }                                                              \
  } while (0)

namespace {

bool has_issue(const features::Resolved& resolved, const std::string& mod, const std::string& part) {
  for (const features::Resolved::Issue& issue : resolved.issues)
    if (issue.mod == mod && issue.text.find(part) != std::string::npos) return true;
  return false;
}

void test_parse() {
  const features::Manifest manifest = features::parse_manifest(
      "; a comment\r\n"
      "[Mod]\r\n"
      "Name = Party Swap\r\n"
      "Version=1.2\r\n"
      "Author=Someone\r\n"
      "Requires=PartySwap, Other ,\r\n"
      "Colour=blue\r\n"
      "[PartySwap]\r\n"
      "Enabled=on\r\n"
      "no equals sign\r\n"
      "[partyswap]\r\n"
      "Reserve=3\r\n"
      "[Broken\r\n");
  CHECK(manifest.name == "Party Swap" && manifest.version == "1.2" && manifest.author == "Someone");
  CHECK((manifest.requires_features == std::vector<std::string>{"PartySwap", "Other"}));
  // Repeated sections merge (any case); the problems are the unknown [Mod] key, the line without '=' and the bad header.
  CHECK(manifest.sections.size() == 1 && manifest.sections[0].name == "PartySwap" && manifest.sections[0].values.size() == 2);
  CHECK(manifest.problems.size() == 3);
  CHECK(features::parse_manifest("Key=before any section\n").problems.size() == 1);
}

void test_table() {
  // Feature 0 is the extension range itself: level 1, no section (no mod sets it).
  CHECK(features::level(0) == 1);
  CHECK(features::level(9999) == 0);
  CHECK(features::find(features::table(), 0) && !features::find(features::table(), ""));
  // Settings start with Enabled (the randomizer has none: it is on while any switch is); an addon (the Mods tab's toggle) has settings, a mod kit none.
  for (const features::Feature& feature : features::table()) {
    if (!feature.settings.empty() && feature.id != features::kRandomizer) CHECK(*feature.section && std::string(feature.settings[0].key) == "Enabled");
    CHECK(feature.player == !feature.settings.empty());
    // A set of switches spans exactly its bits.
    for (const features::Setting& setting : feature.settings)
      CHECK(setting.bits.empty() || (setting.min == 0 && setting.max == (1 << setting.bits.size()) - 1));
  }
  // The tiers: party swap is the player's, the mod UI a mod's (named in Requires by its section).
  CHECK(features::find(features::table(), "PartySwap")->player && !features::find(features::table(), "ModUi")->player);
  const features::Resolved defaults = features::resolve({}, {});
  const features::Feature* popup = features::find(features::table(), "EnhancedSavePoints");
  CHECK(popup && popup->id == features::kEnhancedSavePoints && popup->player && popup->menu == features::Menu::Qol);
  const features::Feature* heal = features::find(features::table(), "SavePointsHeal");
  CHECK(heal && heal->id == features::kSavePointsHeal && heal->player && heal->menu == features::Menu::Qol);
  CHECK(!defaults.enabled(features::kEnhancedSavePoints) && !defaults.enabled(features::kSavePointsHeal));
  const std::pair<std::string, std::string> on[] = {{"EnhancedSavePoints.Enabled", "1"}};
  const features::Resolved only_popup = features::resolve({}, on);
  CHECK(only_popup.enabled(features::kEnhancedSavePoints) && !only_popup.enabled(features::kSavePointsHeal));
  const std::pair<std::string, std::string> heal_on[] = {{"SavePointsHeal.Enabled", "1"}};
  CHECK(features::resolve({}, heal_on).enabled(features::kSavePointsHeal));
}

void test_resolve() {
  constexpr std::array<features::Setting, 2> kSettings = {{{"Enabled", 0, 0, 1, "On"}, {"Reserve", 3, 1, 9, "Reserve size"}}};
  const std::array<features::Feature, 2> table = {{{0, 1, "", "Extension ops", {}}, {7, 1, "Swap", "Swap", kSettings}}};
  const features::Manifest top = features::parse_manifest("[Swap]\nEnabled=1\nReserve=5\n");
  const features::Manifest bottom = features::parse_manifest("[Mod]\nRequires=Nope\n[Swap]\nReserve=2\nColour=7\n[Future]\nOn=1\n");
  const features::Manifest wild = features::parse_manifest("[Swap]\nReserve=50\nEnabled=maybe\n");
  // Nothing: the defaults.
  const features::Resolved none = features::resolve({}, {}, table);
  CHECK(!none.enabled(7) && none.value(7, "Reserve", table) == 3 && none.issues.empty());
  // The first mod in the list wins a key (a conflict when another sets it differently); what the build lacks is an issue of that mod.
  const std::array<features::ModInput, 2> mods = {{{"Top", &top}, {"Bottom", &bottom}}};
  const features::Resolved both = features::resolve(mods, {}, table);
  CHECK(both.enabled(7) && both.value(7, "reserve", table) == 5);
  CHECK(both.sources.at(7)[1] == "Top");
  CHECK(both.conflicts.size() == 1 && both.conflicts[0].winner == "Top" && both.conflicts[0].loser == "Bottom" && both.conflicts[0].key == "Reserve");
  CHECK(has_issue(both, "Bottom", "feature 'Nope'") && has_issue(both, "Bottom", "feature 'Future'") && has_issue(both, "Bottom", "no setting 'Colour'"));
  CHECK(both.issues.size() == 3);
  // Who uses a feature: every mod that sets its section or requires it, in list order (a feature nobody names has none).
  CHECK(both.users.at(7) == std::vector<std::string>({"Top", "Bottom"}) && !both.users.count(0));
  // The player's overrides win over every mod; a value out of range is clamped, a word that is no number is ignored.
  const std::vector<std::pair<std::string, std::string>> overrides = {{"Swap.Enabled", "off"}, {"Swap.Reserve", "4"}, {"Gone.Enabled", "1"}};
  const features::Resolved player = features::resolve(mods, overrides, table);
  CHECK(!player.enabled(7) && player.value(7, "Reserve", table) == 4 && player.sources.at(7)[0] == "opencross.ini");
  CHECK(has_issue(player, "opencross.ini", "Gone.Enabled"));
  // A value may be written in hex (0x), as colours are.
  const std::vector<std::pair<std::string, std::string>> hex_override = {{"Swap.Reserve", "0x7"}};
  const features::Resolved hex = features::resolve(mods, hex_override, table);
  CHECK(hex.value(7, "Reserve", table) == 7 && hex.issues.size() == 3);
  const std::array<features::ModInput, 1> wild_mod = {{{"Wild", &wild}}};
  const features::Resolved clamped = features::resolve(wild_mod, {}, table);
  CHECK(clamped.value(7, "Reserve", table) == 9 && !clamped.enabled(7));
  CHECK(has_issue(clamped, "Wild", "outside 1..9") && has_issue(clamped, "Wild", "not a number"));
}

void test_party_swap_settings() {
  // Off by default: no Swap command and no Tele-Porter anywhere, whatever the other settings say.
  const features::Resolved none = features::resolve({}, {});
  CHECK(!features::party_swap_command(none, true) && !features::tele_porter_anywhere(none));
  const std::vector<std::pair<std::string, std::string>> others_on = {{"PartySwap.NeedsTelePorter", "0"}, {"PartySwap.TelePorterAnywhere", "1"}};
  const features::Resolved off = features::resolve({}, others_on);
  CHECK(!features::party_swap_command(off, true) && !features::tele_porter_anywhere(off));
  // On with its defaults: Swap only once the Tele-Porter is owned; the Tele-Porter anywhere.
  const std::vector<std::pair<std::string, std::string>> enabled = {{"PartySwap.Enabled", "1"}};
  const features::Resolved on = features::resolve({}, enabled);
  CHECK(!features::party_swap_command(on, false) && features::party_swap_command(on, true) && features::tele_porter_anywhere(on));
  // A mod turns both off: Swap from the start, the Tele-Porter where the room allows it.
  const features::Manifest mod = features::parse_manifest("[PartySwap]\nEnabled=1\nNeedsTelePorter=0\nTelePorterAnywhere=0\n");
  const std::array<features::ModInput, 1> mods = {{{"Swap", &mod}}};
  const features::Resolved plain = features::resolve(mods, {});
  CHECK(features::party_swap_command(plain, false) && !features::tele_porter_anywhere(plain));
}

void test_rooms() {
  // [Rooms] is not a feature: "<id> = <stem>" lines, ids 1000..0x7FFF, a bare stem (lower-cased); bad lines are problems.
  const features::Manifest top = features::parse_manifest(
      "[Rooms]\n1001 = Flux1001\n1002=hub\n999=low\n40000=high\nabc=x\n1003=map/x\n1004=x.bin\n1001=again\n");
  CHECK((top.rooms == std::vector<std::pair<int, std::string>>{{1001, "flux1001"}, {1002, "hub"}}));
  CHECK(top.sections.empty() && top.problems.size() == 6);
  // The ids are each mod's own (game/mod_rooms.h): two mods using 1001 for different rooms is no conflict, no issue, no feature user.
  const features::Manifest bottom = features::parse_manifest("[Rooms]\n1001=other\n");
  const std::array<features::ModInput, 2> mods = {{{"Top", &top}, {"Bottom", &bottom}}};
  const features::Resolved both = features::resolve(mods, {});
  CHECK(both.conflicts.empty() && both.issues.empty() && both.users.empty());
}

void test_elements() {
  // [Elements] is not a feature either: "<id> = <record name>" lines, ids 527..0x3FFF, names [a-z][a-z0-9_]*; bad lines are problems.
  const features::Manifest manifest =
      features::parse_manifest("[Elements]\n527 = role_taunt\n600=zap2\n526=low\n20000=high\n601=Caps\n602=9lives\n527=again\n");
  CHECK((manifest.own_ids.at("pgdat") == std::vector<std::pair<int, std::string>>{{527, "role_taunt"}, {600, "zap2"}}));
  CHECK(manifest.sections.empty() && manifest.problems.size() == 5);
  CHECK(features::is_record_name("a_b9") && !features::is_record_name("_a") && !features::is_record_name(""));
  // [ElementShops] / [Smiths]: shop ids from 32 (the game's rows are 0..31).
  const features::Manifest shops =
      features::parse_manifest("[ElementShops]\n32=hub_shop\n31=low\n[Smiths]\n40=hub_smith\n[TradingPosts]\n33=bazaar\n");
  CHECK((shops.own_ids.at("el_shop") == std::vector<std::pair<int, std::string>>{{32, "hub_shop"}}));
  CHECK((shops.own_ids.at("waa_shop") == std::vector<std::pair<int, std::string>>{{40, "hub_smith"}}));
  CHECK((shops.own_ids.at("trade") == std::vector<std::pair<int, std::string>>{{33, "bazaar"}}));
  CHECK(shops.problems.size() == 1 && !shops.own_ids.contains("pgdat"));
  // [Monsters] from 222, [Formations] from 513 (a script starts formation n as battle 0x200 + n).
  const features::Manifest battle = features::parse_manifest("[Monsters]\n222=big_boss\n221=low\n[Formations]\n513=boss_fight\n512=low\n");
  CHECK((battle.own_ids.at("monster") == std::vector<std::pair<int, std::string>>{{222, "big_boss"}}));
  CHECK((battle.own_ids.at("scenedat") == std::vector<std::pair<int, std::string>>{{513, "boss_fight"}}));
  CHECK(battle.problems.size() == 2);
  // [Items] from 256 (the game's items are 0..255) to 0x7FF (a script reaches item n as 0x800 + n).
  const features::Manifest items = features::parse_manifest("[Items]\n256=star_blade\n2047=last_ring\n255=low\n2048=high\n");
  CHECK((items.own_ids.at("waa") == std::vector<std::pair<int, std::string>>{{256, "star_blade"}, {2047, "last_ring"}}));
  CHECK(items.problems.size() == 2);
  // [KeyItems] from 65 (the game's are 1..64) to 0x3FF (a script reaches key item n as 0x400 + n).
  const features::Manifest keys = features::parse_manifest("[KeyItems]\n65=sky_key\n1023=last_key\n64=low\n1024=high\n");
  CHECK((keys.own_ids.at("keyitem") == std::vector<std::pair<int, std::string>>{{65, "sky_key"}, {1023, "last_key"}}));
  CHECK(keys.problems.size() == 2);
  // [Characters] from 51 (the game's character records are 0..50) to 0x7A (an entity reference 0x80 + id stops below 0xFB).
  const features::Manifest chars = features::parse_manifest("[Characters]\n51=alice\n122=bob\n50=low\n123=high\n");
  CHECK((chars.own_ids.at("char") == std::vector<std::pair<int, std::string>>{{51, "alice"}, {122, "bob"}}));
  CHECK(chars.problems.size() == 2);
}

void test_variables() {
  // [Variables]: "<handle> = <name>", even handles 0x800..0xFFE (hex or decimal), one handle per name and one name per handle.
  const features::Manifest manifest = features::parse_manifest(
      "[Variables]\n0x800 = run_depth\n2050=best_depth\n0x7FE=low\n0x1000=high\n0x805=odd\n0x806=Caps\n0x800=again\n0x808=run_depth\n");
  CHECK((manifest.variables == std::vector<std::pair<int, std::string>>{{0x800, "run_depth"}, {0x802, "best_depth"}}));
  CHECK(manifest.sections.empty() && manifest.problems.size() == 6);
}

}  // namespace

int main() {
  test_parse();
  test_table();
  test_resolve();
  test_party_swap_settings();
  test_rooms();
  test_elements();
  test_variables();
  if (failures) {
    std::printf("%d failure(s)\n", failures);
    return 1;
  }
  std::printf("feature tests ok\n");
  return 0;
}
