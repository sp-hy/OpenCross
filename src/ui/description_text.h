#pragma once
// The texts the Detail panel tweaks boxes add to an element's description (feature kDetailedDescriptions, its StatusChance and
// ConsumIcon settings; SmallText is the menu's box layout), shared by the menu, the shops and the battle element window.
#include <string>
#include <string_view>

#include "data/tables.h"
#include "import/text.h"

namespace oc::ui {

// The feature's settings as the screens use them.
struct DescriptionOptions {
  bool enabled = false;
  // A line with the chance of the statuses the element inflicts ("15 % Poison").
  bool status_chance = true;
  // A consumable's "(Consum.)" drawn as the x1 icon its name starts with.
  bool consum_icon = false;
  // The equipment and Elements boxes in the small text, 5 rows (otherwise the game's text size).
  bool small_text = false;
};

// The status chance of an element whose effect rolls the record's +0x18 statuses at its +0xA percent (battle modes 0, 1 unless it
// cures, 2, 7, 14, 15, 32, 33, 40): "<percent> % <status> / <status>", the statuses that have a battle plate (game/battle/status_plates.h)
// named by the cmnmes rows as the plates are. Empty for any other element or when no such status is set.
std::u32string status_chance_line(const data::ElemRec& record, import::LangTables& tables, import::Lang lang);

// `target` (description row 0) with its closing parenthesis group ("Single Ally (Consum.)") replaced by the x1 icon `name` starts with
// (α a consumable, γ a trap); unchanged for any other name (β a tech, δ a material, no icon) or a target without such a group.
std::u32string consum_icon_target(std::u32string target, std::u32string_view name);

}  // namespace oc::ui
