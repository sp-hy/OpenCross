#include "battle/battle.h"

#include <algorithm>
#include <bit>
#include <cmath>
#include <cstdlib>
#include <format>
#include <limits>
#include <string_view>
#include <tuple>
#include <utility>

#include "core/hash.h"
#include "data/char_name.h"

namespace oc::battle {

namespace {

constexpr int kMaxChain = 4;
// The scheduler's pass limit: a battle that uses them all up is stalled.
constexpr int kSchedulerPasses = 20000;
constexpr int kVaryInnateElement = 336;
// The scene whose enemy element casts are not reduced (Battle::do_element).
constexpr int kFullValueScene = 0x1D9;
constexpr int kChronoCrossElement = 0x7E;
// Lo statuses that keep a PC out of a double / triple tech (KO, confusion, defeat ...).
constexpr u32 kComboPartnerBlockLo = 0x203000C0u;

// The shiny material a summon kill gives, by colour index: Leaf, Salt, Soot, Ember, Sand, Dew.
constexpr std::array<u16, 6> kShinyMaterial = {0x13, 0x15, 0x16, 0x11, 0x14, 0x12};

// An action's target (a PC or an enemy) has its colour-seal flags judged again once the action has run, whatever the action was.
struct SealRefreshOnExit {
  Battle& battle;
  int target;
  ~SealRefreshOnExit() { battle.refresh_seal_flags(target); }
};

// The armour colour byte's x150/100 step looks its colour MASK up in the six-entry opposite-colour table that is indexed by colour index
// everywhere else: the green, white and black masks (1, 2, 4) land inside it and raise black, white and green elements; red and yellow (8, 16)
// read the multiplier table's low bytes (0x99, 0x65: never a colour); blue (32) reads a flag that is 0 whenever damage is computed: green.
int armour_boost_colour(u8 armour_colour) {
  if (!(armour_colour & 2)) return -1;
  const int mask = armour_colour >> 2;
  if (mask == 0x20) return 0;
  return mask < 6 ? kOpp[static_cast<size_t>(mask)] : -1;
}

int stat_hp_cap(int value) { return std::min(value, 999); }

// A party member's grid holds the Chrono Cross element (the HUD's colour history row).
bool holds_chrono_cross(const std::vector<PartyMember>& party) {
  return std::any_of(party.begin(), party.end(), [](const PartyMember& member) {
    return std::any_of(member.cells.begin(), member.cells.end(), [](u16 cell) { return (cell & 0x7FFF) == kChronoCrossElement; });
  });
}

// Starting kit: the populated cells of grid rows 0..1 are unlocked whatever the star unlocks say.
void unlock_starting_kit(PartyMember& member) {
  for (int cell = 0; cell < data::kGridCells; ++cell)
    if (cell / data::kGridCols <= 1 && (member.cells[static_cast<size_t>(cell)] & 0x3FFF) != 0) member.unlocked[static_cast<size_t>(cell)] = true;
}

Equip equip_of(const data::GameTables& tables, const data::StatRec& rec) {
  return make_equip(tables, rec.weapon(), rec.armour(),
                    {static_cast<u16>(rec.accessory(0)), static_cast<u16>(rec.accessory(1)), static_cast<u16>(rec.accessory(2))});
}

// A grid cell is usable when it holds a valid element id.
void mark_usable_cells(Unit& unit, size_t element_count) {
  for (size_t cell = 0; cell < data::kGridCells; ++cell) {
    const int id = unit.cells[cell] & 0x3FFF;
    unit.usable[cell] = id != 0 && id < static_cast<int>(element_count);
  }
}

// The hero set: weapon 0x3D (Hero's Blade) and two accessories that are 0xC1 (Hero's Shield) or 0xC0 (Hero's Medal).
bool wears_hero_set(const Equip& eq) {
  if (eq.weapon_id != 0x3D) return false;
  return std::count_if(eq.acc.begin(), eq.acc.end(), [](u16 id) { return id == 0xC0 || id == 0xC1; }) == 2;
}

// The attacker's weapon term of every weapon hit, weapon tech and ATK-based element: weapon power through Att%, then +10 % per hi
// status bit 29..31 level, doubled by the hero set, then x300/400 for a sprained attacker.
int weapon_term(const Unit& unit) {
  const int term = ceil100(ceil100(unit.eq.wp, unit.mod[0]), 100 + 10 * static_cast<int>(unit.hi >> 29));
  const int doubled = unit.hero_set ? term * 2 : term;
  return (unit.lo & st::kSprain) ? doubled * 300 / 400 : doubled;
}

// Element mode 13 moves these lo statuses from the caster to the target.
constexpr u32 kRevengeStatuses = 0xAA9EED39u;

// Inflicted bits outside the keep masks leave the merged words together with their timers.
void drop_inflicted(Unit& unit, u32 keep_lo, u32 keep_hi) {
  unit.lo = unit.perm_lo | (unit.lo & keep_lo);
  unit.hi = unit.perm_hi | (unit.hi & keep_hi);
  for (auto it = unit.timers.begin(); it != unit.timers.end();) {
    const u32 word = it->first < 32 ? unit.lo : unit.hi;
    it = (word >> (it->first % 32) & 1u) ? std::next(it) : unit.timers.erase(it);
  }
}

}  // namespace

// ------------------------------------------------------------------------------------------------ party setup
void unlock_grid(PartyMember& member, const data::GameTables& tables, int star) {
  const int last = std::min<int>(star, static_cast<int>(tables.growth.size()) - 1);
  for (int row = 0; row <= last; ++row) {
    const int cell = tables.growth[static_cast<size_t>(row)][static_cast<size_t>(member.growth_col & 7)];
    if (cell == 0xFF || cell >= data::kGridCells) continue;
    if (member.cells[static_cast<size_t>(cell)] != 0) member.unlocked[static_cast<size_t>(cell)] = true;
  }
}

Equip make_equip(const data::GameTables& tables, int weapon, int armour, const std::array<u16, 3>& acc) {
  Equip equip;
  equip.weapon_id = weapon;
  equip.acc = acc;
  const data::GearRec* weapon_rec = tables.gear_rec(weapon);
  const data::GearRec* armour_rec = tables.gear_rec(armour);
  if (tables.gear.empty() || (!weapon_rec && !armour_rec)) return equip;
  equip.wp = equip.wp_acc = equip.wp_var = equip.wp_class = equip.arm = equip.arm_var = equip.mag_gear = equip.mdef_gear = equip.evd_gear = 0;
  auto add_flags = [&](const data::GearRec& rec) { equip.gear_flags |= static_cast<u16>(rec.flags() & 0xF); };
  if (weapon_rec) {
    equip.wp = weapon_rec->power(), equip.wp_acc = weapon_rec->acc(), equip.wp_var = weapon_rec->var(), equip.wp_class = weapon_rec->klass(),
    equip.mag_gear = weapon_rec->mag();
    equip.wp_sweeps = weapon_rec->sweeps();
    equip.slayer = weapon_rec->mask_hi();
    equip.status_lo |= weapon_rec->status_lo(), equip.status_hi |= weapon_rec->status_hi();
    add_flags(*weapon_rec);
  }
  if (armour_rec) {
    equip.arm = armour_rec->power(), equip.arm_var = armour_rec->var(), equip.mdef_gear = armour_rec->mag(), equip.evd_gear = armour_rec->acc();
    equip.resist_lo |= armour_rec->mask_lo(), equip.resist_hi |= armour_rec->mask_hi();
    equip.guard_hi |= armour_rec->mask_hi();
    equip.armour_colour = armour_rec->colour();
    equip.status_lo |= armour_rec->status_lo(), equip.status_hi |= armour_rec->status_hi();
    add_flags(*armour_rec);
  }
  for (u16 id : acc) {
    const data::GearRec* rec = tables.gear_rec(id);
    if (!rec || id == 0) continue;
    const u16 flags = rec->flags();
    add_flags(*rec);
    equip.status_lo |= rec->status_lo(), equip.status_hi |= rec->status_hi();
    if (flags & data::gearflag::kOffence) equip.wp += rec->power(), equip.wp_acc += rec->acc(), equip.mag_gear += rec->mag();
    if (flags & data::gearflag::kDefence) {
      equip.arm += rec->power(), equip.mdef_gear += rec->mag(), equip.evd_gear += rec->acc();
      equip.resist_lo |= rec->mask_lo(), equip.resist_hi |= rec->mask_hi();
      equip.guard_hi |= rec->mask_hi();
    }
    if (flags & data::gearflag::kHpPct) equip.hp_pct.push_back(rec->power());
    if (flags & data::gearflag::kStamina) {
      equip.stamina_mod += rec->mag();
      equip.dur_mod += rec->power() < 0x50 ? rec->power() : -(rec->power() & 0x7F);
    }
    if (flags & data::gearflag::kStartGauge) equip.start_gauge += rec->power();
  }
  return equip;
}

// The pending star-up deltas are rolled here with a per-character seed: the minor growth of every fight is
// 0.5 * ((snap + 0.7 * pending) - cur) * sqrt(P / S), so a member without them would never grow. The session uses the same seed rule for a
// fresh save record.
std::array<int, 7> lv99_targets(const data::GameTables& tables, int record, const std::string& set) {
  const auto it = tables.char_sets.find(set);
  if (it == tables.char_sets.end() || record < 0 || static_cast<size_t>(record) >= it->second.rec.size()) return {};
  const auto& lv99 = it->second.lv99[static_cast<size_t>(record)];
  return {lv99.hp, lv99.atk, lv99.def, lv99.hit, lv99.evd, lv99.mag, lv99.mdef};
}

PartyMember make_party_member(const data::GameTables& tables, int char_id, int star, const std::string& set) {
  PartyMember member;
  const auto& chars = tables.chars(set);
  const auto& rec = chars.rec[static_cast<size_t>(char_id)];
  member.char_id = char_id;
  member.name = member.own_name = tables.char_name(char_id);
  member.stat = {rec.max_hp(), rec.atk(), rec.def(), rec.hit(), rec.evd(), rec.mag(), rec.mdef()};
  member.base = member.stat;
  member.lv99 = lv99_targets(tables, char_id, set);
  member.hp = member.stat[0];
  member.snap = member.stat;
  member.innate = rec.innate();
  member.growth_col = rec.growth_col();
  member.dur = rec.status_dur();
  member.rate = rec.stamina_rate();
  member.hit_med = rec.hit_med();
  member.hit_heavy = rec.hit_heavy();
  member.cells = rec.grid();
  unlock_starting_kit(member);
  member.eq = equip_of(tables, rec);
  unlock_grid(member, tables, star);
  // Consumable stacks (flags0 bit 0x10): battle-available copies, capped at 5; table kits start full.
  for (size_t cell = 0; cell < member.cells.size(); ++cell) {
    const int id = member.cells[cell] & 0x3FFF;
    if (id <= 0 || id >= static_cast<int>(tables.elements.size())) continue;
    if ((tables.elements[static_cast<size_t>(id)].flags0() & 0x10) == 0) continue;
    member.stack[cell] = true;
    if (member.qty[cell] == 0) member.qty[cell] = 5;
  }
  GameRng prng(0x5EED0000u + static_cast<u32>(char_id) * 977u);
  member.pending[0] = next_pending_hp(prng, member.stat[0], member.lv99[0], star);
  for (size_t k = 1; k < 7; ++k) member.pending[k] = next_pending_stat(prng, member.stat[k], member.lv99[k], star);
  return member;
}

// Pip's tech cells follow his CURRENT form whatever the record holds: ids 0x11F / 0x121 / 0x123 become the form's first tech,
// 0x120 / 0x122 / 0x124 its second, and his 18 techs take his innate colour. A gear HP% flag scales max HP by (100 + n) / 100 (+1 when
// that changes nothing), cap 999.
// The Lynx duel: the party's leader fights alone against three dummy enemies drawn as Serge, Kid and a party member. Serge and Kid take the
// weapon of their party member, or their defaults when they are not in the party, and their gender word from their character record. The
// third changes only when that character is in the party: it also takes the member's colour, and Pip keeps his form as the kind.
std::optional<Battle::DuelBody> Battle::duel_body(int slot, int monster_id, int third) const {
  const auto member_of = [&](int char_id) {
    return std::find_if(duel_roster_.begin(), duel_roster_.end(), [&](const PartyMember& member) { return member.char_id == char_id; });
  };
  const u16 own_gender = tables_.enemies[static_cast<size_t>(monster_id)].rd16(0x14);
  const auto gender_of = [&](int char_id) {
    const auto chars = tables_.char_sets.find("char");
    if (chars == tables_.char_sets.end() || char_id < 0 || static_cast<size_t>(char_id) >= chars->second.rec.size()) return own_gender;
    return static_cast<u16>(chars->second.rec[static_cast<size_t>(char_id)].rd16(0x14));
  };
  const auto fixed = [&](int char_id, u16 fallback_weapon) {
    const auto member = member_of(char_id);
    return DuelBody{char_id, member != duel_roster_.end() ? static_cast<u16>(member->eq.weapon_id) : fallback_weapon, gender_of(char_id), -1};
  };
  if (slot == kPcSlots) return fixed(0, 0x22);
  if (slot == kPcSlots + 1) return fixed(1, 0x29);
  const auto member = member_of(third);
  if (slot != kPcSlots + 2 || member == duel_roster_.end()) return std::nullopt;
  const int kind = pip_form(third) && member->kind >= 0 ? member->kind : third;
  return DuelBody{kind, static_cast<u16>(member->eq.weapon_id), gender_of(third), member->innate};
}

// Every number a member brings is held to a range far past any record's, so no value can overflow the rules' arithmetic.
void Battle::init_pc(int slot, const PartyMember& member) {
  constexpr int kHpLimit = 30000, kStatLimit = 9999, kByteLimit = 255;
  const auto stat = [&](size_t k) { return std::clamp(member.stat[k], 0, k == 0 ? kHpLimit : kStatLimit); };
  Unit& unit = units_[static_cast<size_t>(slot)];
  unit = Unit{};
  unit.present = unit.pc = true;
  unit.src_id = member.char_id;
  unit.name = member.name;
  unit.max_hp = stat(0);
  unit.hp = std::clamp(member.hp, 0, unit.max_hp);
  unit.atk = stat(1), unit.def = stat(2), unit.hit = stat(3), unit.evd = stat(4), unit.mag = stat(5), unit.mdef = stat(6);
  unit.hit_med = std::clamp(member.hit_med, 0, kByteLimit), unit.hit_heavy = std::clamp(member.hit_heavy, 0, kByteLimit);
  unit.innate = member.innate;
  unit.dur = std::clamp(member.dur, 0, kByteLimit), unit.rate = std::clamp(member.rate, 0, kByteLimit);
  unit.ap = 8, unit.countdown = 8, unit.stamina = 70, unit.gauge = -1;
  unit.lo = member.lo_persist;
  unit.cells = member.cells;
  unit.qty = member.qty;
  unit.stack = member.stack;
  unit.kind = member.kind >= 0 ? member.kind : member.char_id;
  if (pip_form(unit.kind)) {
    const size_t tech_base = static_cast<size_t>(unit.kind - 0x2B) * 3;
    for (u16& cell : unit.cells) {
      const int id = cell & 0x3FFF;
      if (id == 0x11F || id == 0x121 || id == 0x123) cell = static_cast<u16>((cell & 0xC000) | kPipTechs[tech_base]);
      else if (id == 0x120 || id == 0x122 || id == 0x124) cell = static_cast<u16>((cell & 0xC000) | kPipTechs[tech_base + 1]);
    }
    pip_tech_colour_[static_cast<size_t>(side_of(slot))] = member.innate;
  }
  // The gauge tops out at the deepest grid row with an unlocked cell holding an element; -1 (no gauge) when there is none.
  unit.gauge_max = -1;
  for (size_t cell = 0; cell < data::kGridCells; ++cell) {
    const int id = member.cells[cell] & 0x3FFF;
    unit.usable[cell] = member.unlocked[cell] && id != 0 && id < static_cast<int>(tables_.elements.size());
    if (member.unlocked[cell] && (unit.cells[cell] & 0x3FFF) != 0) unit.gauge_max = static_cast<int>(cell) / data::kGridCols;
  }
  unit.eq = member.eq;
  unit.perm_lo = unit.eq.status_lo | st::kPartyShown, unit.perm_hi = unit.eq.status_hi;
  unit.skip_lo = unit.eq.resist_lo, unit.skip_hi = unit.eq.resist_hi;
  unit.lo |= unit.perm_lo, unit.hi |= unit.perm_hi;
  unit.hero_set = wears_hero_set(unit.eq);
  if (const auto chars = tables_.char_sets.find("char"); chars != tables_.char_sets.end() && member.char_id >= 0 && static_cast<size_t>(member.char_id) < chars->second.rec.size())
    unit.gender = static_cast<u16>(chars->second.rec[static_cast<size_t>(member.char_id)].rd16(0x14));
  unit.rate = static_cast<int>(std::clamp<s64>(static_cast<s64>(unit.rate) + unit.eq.stamina_mod, 0, kStatLimit));
  unit.gauge = std::clamp(std::clamp(unit.eq.start_gauge, 0, data::kGridRows) - 1, -1, unit.gauge_max);
  // Gear HP% raises the current HP only, so it may start above max HP; an HP of 0 becomes 1.
  for (int pct : unit.eq.hp_pct) {
    const int scaled = static_cast<int>(std::clamp<s64>(static_cast<s64>(unit.hp) * (static_cast<s64>(pct) + 100) / 100, 0, kHpLimit));
    unit.hp = std::min(999, scaled == unit.hp ? scaled + 1 : scaled);
  }
  // Only the record's KO bit knocks the member out; an HP of 0 alone leaves it in the fight.
  unit.record_ko = (unit.lo & st::kKO) != 0;
}

// The fields a unit takes from a monster record (enemy spawn and a Dopplegang form): stats, colour, status words (`perm_lo_bits` are OR-ed
// into the permanent lo word), weakness / skip masks, element grid and gear.
void Battle::load_monster_record(Unit& unit, const data::StatRec& rec, u32 perm_lo_bits) const {
  unit.perm_lo = rec.rd32(0xA8) | perm_lo_bits;
  unit.perm_hi = rec.rd32(0xAC);
  unit.weak_lo = rec.rd32(0x04), unit.weak_hi = rec.rd32(0x08);
  unit.lo = unit.perm_lo, unit.hi = unit.perm_hi;
  unit.atk = rec.atk(), unit.def = rec.def(), unit.hit = rec.hit(), unit.evd = rec.evd(), unit.mag = rec.mag(), unit.mdef = rec.mdef();
  unit.hit_med = rec.hit_med(), unit.hit_heavy = rec.hit_heavy();
  unit.innate = rec.innate();
  unit.dur = rec.status_dur();
  unit.rate = rec.stamina_rate();
  unit.cells = rec.grid();
  mark_usable_cells(unit, tables_.elements.size());
  unit.eq = equip_of(tables_, rec);
  unit.skip_lo = rec.rd32(0x0C) | unit.eq.resist_lo, unit.skip_hi = rec.rd32(0x10) | unit.eq.resist_hi;
}

// Max HP: NG+ doubles it (cap 30000, not in the final battle), a rolled / recorded gender scales it x105/100 (male) or x95/100 (female);
// the unit HP field is a signed 16-bit word, so it is clamped to 32767. AP gets + rnd(0, AP / 4); the first countdown is rnd(0 or 1, AP).
std::string Battle::enemy_label(int monster_id) const {
  const size_t index = static_cast<size_t>(monster_id);
  return index < opt_.enemy_names.size() && !opt_.enemy_names[index].empty() ? opt_.enemy_names[index] : tables_.enemy_name(monster_id);
}

// A group the randomizer moved scales its record's max HP before NG+ and the gender, its four battle stats and gold after the record is
// read, and rolls its drops on the given row.
void Battle::init_enemy(int slot, int monster_id, const BattleOptions& opt, const EnemyTuning& tuning) {
  Unit& unit = units_[static_cast<size_t>(slot)];
  const auto& rec = tables_.enemies[static_cast<size_t>(monster_id)];
  unit = Unit{};
  unit.present = true;
  unit.pc = false;
  unit.src_id = monster_id;
  unit.name = enemy_label(monster_id);
  if (unit.name.empty()) unit.name = std::format("monster{}", monster_id);
  int max_hp = std::min<int>(scale_percent(rec.max_hp(), tuning.hp_percent), 32767);
  if (opt.ng_plus && scene_ != 0x1DD) max_hp = std::min(max_hp * 2, 30000);
  // The duel's bodies replace the gender word before it is rolled and scales the HP.
  const std::optional<DuelBody> duel = scene_ == 0x1DD ? duel_body(slot, monster_id, opt.duel_third) : std::nullopt;
  const u16 gender_word = duel ? duel->gender : rec.rd16(0x14);
  int gender = (gender_word >> 8) & 0xC0;
  if (gender == 0) gender = rng_.rnd(1, 2) << 6;
  if (gender & 0x40) max_hp = max_hp * 0x69 / 100;
  else if (gender & 0x80) max_hp = std::max(1, max_hp * 0x5F / 100);
  max_hp = std::min(max_hp, 32767);
  if (difficulty_applies()) max_hp = scaled_enemy_hp(max_hp, cheats_.hp_percent);
  unit.max_hp = unit.hp = max_hp;
  unit.gender = static_cast<u16>((gender_word & 0x3FFF) | (gender << 8));
  load_monster_record(unit, rec, st::kInfoShown);
  if (tuning.stat_percent != 100)
    for (int* stat : {&unit.atk, &unit.def, &unit.mag, &unit.mdef}) *stat = std::clamp(scale_percent(*stat, tuning.stat_percent), 1, 255);
  if (monster_party_) unlock_monster_grid(unit);
  // The gauge tops out at the deepest grid row holding an element in a cell without the lock bit (0x4000); every stock monster cell
  // carries that bit, so an enemy gauge stays at -1.
  unit.gauge_max = -1;
  for (size_t cell = 0; cell < data::kGridCells; ++cell)
    if (!(unit.cells[cell] & 0x4000) && (unit.cells[cell] & 0x7FFF) != 0) unit.gauge_max = static_cast<int>(cell) / data::kGridCols;
  int ap = rec.ap();
  ap += rng_.rnd(0, ap >> 2);
  unit.ap = ap;
  unit.countdown = rng_.rnd(scene_ > 0x17F ? 1 : 0, ap);
  if (tables_.gear.empty()) unit.eq.wp = 22;
  unit.gold = scale_percent(rec.gold(), tuning.gold_percent);
  unit.drop_row = tuning.drop_row >= 0 ? tuning.drop_row : rec.drop_row();
  unit.kind = rec.model();
  unit.drop_base = rec.drop_base();
  if (duel) {
    unit.body = unit.kind = duel->kind;
    unit.eq.weapon_id = duel->weapon;
    if (duel->innate >= 0) unit.innate = static_cast<u8>(duel->innate);
    if (!opt.duel_names.empty()) unit.name = static_cast<size_t>(duel->kind) < opt.duel_names.size() ? opt.duel_names[static_cast<size_t>(duel->kind)] : std::string();
  }
}

// A monster-party scene: every monster record's grid cells of rows 1..7 outside column 8 lose their flag bits (0xC000), so the
// elements in them can be cast; row 0 and column 8 keep theirs.
void Battle::unlock_monster_grid(Unit& unit) const {
  for (int row = 1; row < data::kGridRows; ++row)
    for (int col = 0; col < data::kGridCols; ++col)
      if (col != 8) unit.cells[static_cast<size_t>(row * data::kGridCols + col)] &= 0x3FFF;
}

// A party slot of a monster-party scene: the whole monster record (stats, colour, status words with lo 0x400400, weakness / skip masks,
// grid, gear, name, record gender) under the slot's character id, shown as the creature (form = the record). Max HP = the record's
// (NG+ doubles it outside the final battle, cap 30000), then capped at 999 like the current HP. AP and the first countdown 8, stamina 70;
// the gauge starts at -1 plus the gear's start bonus, its top is the deepest row with an element in an unlocked cell (the usable cells).
void Battle::init_party_monster(int slot, int monster_id, const BattleOptions& opt) {
  Unit& unit = units_[static_cast<size_t>(slot)];
  const int char_id = unit.src_id;
  const auto& rec = tables_.enemies[static_cast<size_t>(monster_id)];
  unit = Unit{};
  unit.present = unit.pc = true;
  unit.src_id = char_id;
  unit.form = monster_id;
  unit.name = enemy_label(monster_id);
  if (unit.name.empty()) unit.name = std::format("monster{}", monster_id);
  int max_hp = rec.max_hp();
  if (opt.ng_plus && scene_ != 0x1DD) max_hp = std::min(max_hp * 2, 30000);
  unit.max_hp = unit.hp = std::min(max_hp, 999);
  unit.gender = rec.rd16(0x14);
  load_monster_record(unit, rec, st::kPartyShown);
  unlock_monster_grid(unit);
  unit.gauge_max = -1;
  for (size_t cell = 0; cell < data::kGridCells; ++cell) {
    const int id = unit.cells[cell] & 0x3FFF;
    unit.usable[cell] = id != 0 && !(unit.cells[cell] & 0x4000) && id < static_cast<int>(tables_.elements.size());
    if (unit.usable[cell]) unit.gauge_max = static_cast<int>(cell) / data::kGridCols;
  }
  unit.ap = 8, unit.countdown = 8, unit.stamina = 70;
  unit.gauge = std::clamp(-1 + unit.eq.start_gauge, -1, unit.gauge_max);
  unit.kind = rec.model();
}

void Battle::reset_battle_state() {
  outcome_ = Outcome::Ongoing;
  result_code_ = -1;
  attacked_.clear();
  kill_script_run_ = {};
  summon_kills_ = {};
  summon_colour_ = -1;
  field_state_ = 0;
  trap_ = {};
  trap_state_ = 0;
  trap_before_ = {};
  ring_repainted_ = fizzled_ = false;
  vary_innate_colour_ = 0;
  rewards_ = {};
  log_.clear();
  actions_ = 0;
  cursor_ = 0;
  turn_claimed_ = {};
  reset_chain();
  chain_owner_ = -1;
  active_pc_ = 0;
  confirm_actor_ = -1;
  confirm_target_.fill(-1);
  units_ = {};
  form_restore_ = {};
  form_max_hp_ = {};
  form_body_unit_ = {-1, -1};
  benched_units_.clear();
  swapped_out_.clear();
  swaps_ = 0;
  duel_roster_.clear();
  versus_ = false;
  party_b_.clear();
  stars_b_ = 0;
  dopple_b_ = {};
  turn_side_ = 0;
  turn_fresh_ = true;
  done_ = {};
  timeouts_ = {};
  versus_end_ = VersusEnd::None;
  form_owed_ = -1;
}

bool Battle::start(std::vector<PartyMember> party, int scene, const BattleOptions& opt) {
  if (scene < 0 || scene >= static_cast<int>(tables_.scenes.size())) return false;
  if (party.empty() || party.size() > kPcSlots) return false;
  scene_ = scene;
  opt_ = opt;
  growth_ = opt.growth;
  reset_battle_state();
  party_ = std::move(party);
  if (scene_ == 0x1DD) {
    duel_roster_ = party_;
    // The list the bodies search comes from the fight before, where the relief member stood in for Serge.
    if (const auto relief = std::find_if(opt.bench.begin(), opt.bench.end(), [&](const PartyMember& member) { return member.char_id == opt.duel_relief; }); relief != opt.bench.end())
      for (PartyMember& member : duel_roster_)
        if (member.char_id == 0) member = *relief;
    party_.erase(party_.begin() + 1, party_.end());
  }
  colour_row_ = holds_chrono_cross(party_);
  bench_ = opt.bench;
  dopple_mask_ = opt.dopple_mask;
  saved_vars_ = opt.saved_vars;
  const auto& scene_rec = tables_.scenes[static_cast<size_t>(scene)];
  boss_ = scene_rec.boss();
  cast_mask_ = ~(static_cast<u32>(scene_rec.raw[0x1B]) << 3) & 0x1FFu;

  // Field ring: the btbgdat row of the stage the fight is drawn on, i.e. the battlefield operand when it names a row, else the scene's
  // background.
  ring_ = {-1, -1, -1};
  const bool operand_row = opt.battlefield >= 0 && static_cast<size_t>(opt.battlefield) < tables_.btbgdat.size();
  const size_t ring_bg = operand_row ? static_cast<size_t>(opt.battlefield) : static_cast<size_t>(scene_rec.bg());
  if (ring_bg < tables_.btbgdat.size())
    for (size_t k = 0; k < 3; ++k) {
      const int colour = tables_.btbgdat[ring_bg][k];
      ring_[k] = colour < 6 ? colour : -1;
    }
  ring_summon_colour_ = -1;
  judge_ring_summon_colour();

  for (size_t i = 0; i < party_.size(); ++i) {
    if (scene_ == data::kUnnamedKidScene && party_[i].char_id == data::kKid && !opt.unnamed_kid_label.empty()) party_[i].name = opt.unnamed_kid_label;
    init_pc(static_cast<int>(i), party_[i]);
    if (scene_ == 0x1DD && party_[i].char_id == 0 && opt.duel_names.size() > data::kLynxBody) units_[i].name = opt.duel_names[data::kLynxBody];
  }
  // Monster-party scene: each party slot takes its pick, a slot without one stays empty. Without any pick (dev tools) the party fights.
  monster_party_ = (scene_rec.raw[0x0F] & 1) &&
                   std::any_of(opt.monster_party.begin(), opt.monster_party.end(), [&](int record) {
                     return record >= 0 && static_cast<size_t>(record) < tables_.enemies.size();
                   });
  if (monster_party_)
    for (size_t i = 0; i < party_.size(); ++i) {
      const int record = opt.monster_party[i];
      if (record >= 0 && static_cast<size_t>(record) < tables_.enemies.size()) init_party_monster(static_cast<int>(i), record, opt);
      else units_[i] = Unit{};
    }
  int slot = kPcSlots;
  for (int group = 0; group < 3; ++group) {
    if (scene_rec.enemy_id(group) == 0xFF || scene_rec.enemy_count(group) == 0) continue;
    if (scene_rec.enemy_id(group) >= tables_.enemies.size()) continue;
    for (int copy = 0; copy < scene_rec.enemy_count(group) && slot < kUnits; ++copy) {
      init_enemy(slot, scene_rec.enemy_id(group), opt, opt.enemy_tuning[static_cast<size_t>(group)]);
      // The instances of a group of more than one are numbered 1, 2, 3 ... (letters A, B, C ...) in slot order, restarting per group; a
      // group of one gets none.
      if (scene_rec.enemy_count(group) > 1) units_[static_cast<size_t>(slot)].letter = static_cast<u8>(copy + 1);
      ++slot;
    }
  }
  if (slot == kPcSlots) return false;
  // The scene record's facing byte of each slot (0x11 + slot, yaw byte << 9) is kept in the finer home facing unit (yaw byte << 6).
  for (int i = 0; i < kUnits; ++i) units_[static_cast<size_t>(i)].home_facing = static_cast<u8>(scene_rec.raw[static_cast<size_t>(0x11 + i)] << 3);
  for (int pc = 0; pc < kPcSlots; ++pc) refresh_seal_flags(pc);
  say(std::format("battle start: scene {}  ring [{} {} {}]", scene, data::colour_name(ring_[0]), data::colour_name(ring_[1]),
                  data::colour_name(ring_[2])));
  brain_.begin_battle(*this, rng_);
  settle();
  return true;
}

// ------------------------------------------------------------------------------------------------ versus
// Both parties are built as the field builds a party member, then healed and cleared: a versus battle is a sandbox. No scene record takes
// part (no enemies, no boss flag, no off-stage units, every unit in reach of an all-target cast), and the cheats are off.
bool Battle::start_versus(const VersusSide& side_a, const VersusSide& side_b, int battlefield, int opening_stamina, bool text_events) {
  for (const VersusSide* side : {&side_a, &side_b})
    if (side->party.empty() || side->party.size() > kPcSlots) return false;
  scene_ = -1;
  opt_ = {};
  opt_.text_events = text_events;
  opt_.battlefield = battlefield;
  growth_ = {};
  growth_.counter = side_a.stars;
  reset_battle_state();
  versus_ = true;
  cheats_ = {};
  inv_party_ = inv_enemies_ = false;
  boss_ = monster_party_ = false;
  cast_mask_ = 0x1FF;
  evo_pending_ = 0;
  saved_vars_ = {};
  pip_tech_colour_ = {};
  colour_row_ = false;
  bench_.clear();
  party_ = side_a.party;
  party_b_ = side_b.party;
  stars_b_ = side_b.stars;
  dopple_mask_ = side_a.dopple;
  dopple_b_ = side_b.dopple;
  for (std::vector<PartyMember>* party : {&party_, &party_b_})
    for (PartyMember& member : *party) {
      member.hp = member.stat[0];
      member.lo_persist = 0;
    }
  ring_ = {-1, -1, -1};
  if (battlefield >= 0 && static_cast<size_t>(battlefield) < tables_.btbgdat.size())
    for (size_t k = 0; k < 3; ++k) {
      const int colour = tables_.btbgdat[static_cast<size_t>(battlefield)][k];
      ring_[k] = colour < 6 ? colour : -1;
    }
  ring_summon_colour_ = -1;
  judge_ring_summon_colour();
  for (size_t i = 0; i < party_.size(); ++i) {
    init_pc(static_cast<int>(i), party_[i]);
    units_[i].stamina = opening_stamina;
  }
  for (size_t i = 0; i < party_b_.size(); ++i) init_pc(kPcSlots + static_cast<int>(i), party_b_[i]);
  for (int unit = 0; unit < kPlayerUnits; ++unit) refresh_seal_flags(unit);
  say(std::format("versus start: field {}  ring [{} {} {}]", battlefield, data::colour_name(ring_[0]), data::colour_name(ring_[1]),
                  data::colour_name(ring_[2])));
  settle();
  return true;
}

PartyMember* Battle::record_of(int unit) {
  if (versus_ && unit >= kPcSlots && unit < kPlayerUnits)
    return static_cast<size_t>(unit - kPcSlots) < party_b_.size() ? &party_b_[static_cast<size_t>(unit - kPcSlots)] : nullptr;
  return unit >= 0 && static_cast<size_t>(unit) < party_.size() ? &party_[static_cast<size_t>(unit)] : nullptr;
}

bool Battle::side_ready(int side) const {
  for (int i = side_first(side); i < side_first(side) + kPcSlots; ++i)
    if (unit(i).can_open_menu() && !(side == turn_side_ && done(i))) return true;
  return false;
}

bool Battle::time_helps(int side) const {
  for (int i = side_first(side); i < side_first(side) + kPcSlots; ++i) {
    const Unit& member = unit(i);
    if (member.pc && member.alive() && !(member.lo & st::kCannotMenuLo) && member.stamina < 10 && member.rate > 0) return true;
  }
  return false;
}

void Battle::versus_time_advance(int side) {
  int step = 255;
  for (int i = 0; i < kUnits; ++i) {
    const Unit& unit = units_[static_cast<size_t>(i)];
    if (side >= 0 && side_of(i) == side) continue;
    if (unit.in_turn_order() && unit.countdown > 0 && unit.countdown != 0xFFFF) step = std::min(step, unit.countdown);
  }
  for (int i = 0; i < kUnits; ++i) {
    Unit& unit = units_[static_cast<size_t>(i)];
    if (!unit.in_turn_order()) continue;
    if (unit.countdown != 0xFFFF) unit.countdown = std::max(0, unit.countdown - step);
    if (unit.pc && (side < 0 || side_of(i) == side))
      unit.stamina = cap_stamina(static_cast<int>(std::min<s64>(static_cast<s64>(unit.stamina) + static_cast<s64>(step) * unit.rate, std::numeric_limits<int>::max())));
  }
}

void Battle::pass_turn(bool timeout) {
  int& run = timeouts_[static_cast<size_t>(turn_side_)];
  run = timeout ? run + 1 : 0;
  say(std::format("side {} ends its turn{}", turn_side_ == 0 ? 'A' : 'B', timeout ? " (timeout)" : ""));
  if (run >= kVersusTimeoutLimit) {
    finish_versus(turn_side_ == 0 ? Outcome::Wiped : Outcome::Victory, VersusEnd::Timeouts);
    return;
  }
  turn_side_ ^= 1;
  turn_fresh_ = true;
  for (int i = side_first(turn_side_); i < side_first(turn_side_) + kPcSlots; ++i) done_[static_cast<size_t>(i)] = false;
}

// The ready scheduled turns (a confused or frozen character at countdown 0, either side) run first. Then the turn side keeps the turn while
// one of its characters can act. A side that ran out during its turn passes it. A side whose turn starts with nobody able to act advances
// time while that can help it; otherwise it passes when the other side can act or be helped by time, and when neither can, time runs for
// every unit so that the scheduled turns come. A battle in which that never ends is a draw.
void Battle::settle_versus() {
  for (int guard = 0; guard < kSchedulerPasses && outcome_ == Outcome::Ongoing; ++guard) {
    check_end();
    if (outcome_ != Outcome::Ongoing) return;
    if (const int actor = next_ready_unit(); actor >= 0) {
      run_scheduled_turn(actor);
      continue;
    }
    if (side_ready(turn_side_)) return;
    const int other = 1 - turn_side_;
    if (turn_fresh_ && time_helps(turn_side_)) versus_time_advance(turn_side_);
    else if (!turn_fresh_ || side_ready(other) || time_helps(other)) pass_turn(false);
    else versus_time_advance(-1);
  }
  if (outcome_ == Outcome::Ongoing) finish_versus(Outcome::Draw, VersusEnd::Stalled);
}

void Battle::finish_versus(Outcome outcome, VersusEnd end) {
  if (outcome_ != Outcome::Ongoing) return;
  versus_end_ = end;
  finish(outcome);
}

void Battle::concede(int side) {
  if (versus_) finish_versus(side == 0 ? Outcome::Wiped : Outcome::Victory, VersusEnd::Conceded);
}

void Battle::apply_state_command(const Command& cmd) {
  switch (cmd.kind) {
    case Command::Kind::EndTurn:
      pass_turn(cmd.timeout);
      form_owed_ = -1;
      settle();
      break;
    case Command::Kind::Focus: open_menu(cmd.actor); break;
    case Command::Kind::ElementMenu: open_element_menu(cmd.actor); break;
    case Command::Kind::Form:
      transform(cmd.actor, cmd.form);
      form_owed_ = -1;
      break;
    default: break;
  }
}

namespace {

void hash_equip(Fnv64& hash, const Equip& eq) {
  for (const int value : {eq.wp, eq.wp_acc, eq.wp_var, eq.wp_class, static_cast<int>(eq.wp_sweeps), eq.weapon_id, eq.arm, eq.arm_var, eq.mag_gear,
                          eq.mdef_gear, eq.evd_gear, static_cast<int>(eq.gear_flags), static_cast<int>(eq.armour_colour), eq.stamina_mod, eq.start_gauge,
                          eq.dur_mod})
    hash.add(static_cast<u64>(value));
  for (const u32 mask : {eq.slayer, eq.resist_lo, eq.resist_hi, eq.status_lo, eq.status_hi, eq.guard_hi}) hash.add(mask);
  for (const u16 acc : eq.acc) hash.add(acc);
  hash.add(eq.hp_pct.size());
  for (const int pct : eq.hp_pct) hash.add(static_cast<u64>(pct));
}

template <class T, size_t N>
void hash_array(Fnv64& hash, const std::array<T, N>& values) {
  for (const T& value : values) hash.add(static_cast<u64>(value));
}

void hash_unit(Fnv64& hash, const Unit& unit) {
  for (const int value : {static_cast<int>(unit.present), static_cast<int>(unit.pc), unit.src_id, unit.max_hp, unit.hp, unit.atk, unit.def, unit.hit, unit.evd,
                          unit.mag, unit.mdef, unit.hit_med, unit.hit_heavy, static_cast<int>(unit.innate), unit.dur, unit.rate, unit.ap, unit.stamina,
                          unit.countdown, unit.gauge, unit.gauge_max, static_cast<int>(unit.gender), static_cast<int>(unit.hero_set), static_cast<int>(unit.guard),
                          static_cast<int>(unit.home_facing), unit.gold, unit.drop_row, unit.drop_base, unit.ctrl12, static_cast<int>(unit.stolen),
                          static_cast<int>(unit.letter), unit.form, unit.body, unit.kind, static_cast<int>(unit.hp_written_zero),
                          static_cast<int>(unit.freeze_pending), unit.result_code})
    hash.add(static_cast<u64>(value));
  for (const u32 word : {unit.lo, unit.hi, unit.perm_lo, unit.perm_hi, unit.weak_lo, unit.weak_hi, unit.skip_lo, unit.skip_hi}) hash.add(word);
  hash_array(hash, unit.hit_ovr);
  hash.add(unit.timers.size());
  for (const auto& [index, left] : unit.timers) hash.add(static_cast<u64>(index) << 32 | static_cast<u32>(left));
  hash_array(hash, unit.mod);
  hash_array(hash, unit.cells);
  hash_array(hash, unit.usable);
  hash_array(hash, unit.used);
  hash_array(hash, unit.combo_word);
  hash_array(hash, unit.seal_flag);
  hash_array(hash, unit.qty);
  hash_array(hash, unit.stack);
  hash_array(hash, unit.menu_cursor);
  hash_equip(hash, unit.eq);
}

void hash_member(Fnv64& hash, const PartyMember& member) {
  for (const int value : {member.char_id, member.hp, static_cast<int>(member.innate), member.growth_col, member.dur, member.rate, member.hit_med, member.hit_heavy,
                          static_cast<int>(member.lo_persist), member.kind, static_cast<int>(member.evolved)})
    hash.add(static_cast<u64>(value));
  for (const auto* stats : {&member.stat, &member.snap, &member.pending, &member.lv99, &member.base}) hash_array(hash, *stats);
  hash_array(hash, member.cells);
  hash_array(hash, member.unlocked);
  hash_array(hash, member.qty);
  hash_array(hash, member.stack);
  hash_equip(hash, member.eq);
}

void hash_plans(Fnv64& hash, const std::vector<std::pair<int, std::vector<EnemyAction>>>& plans) {
  hash.add(plans.size());
  for (const auto& [unit, plan] : plans) {
    hash.add(static_cast<u64>(unit));
    hash.add(plan.size());
    for (const EnemyAction& action : plan) {
      for (const int value : {static_cast<int>(action.kind), action.strength, action.element, action.target, action.seq, static_cast<int>(action.trap_fizzle)})
        hash.add(static_cast<u64>(value));
      hash.add(action.targets);
      hash_array(hash, action.group);
    }
  }
}

}  // namespace

u64 Battle::state_hash() const {
  Fnv64 hash;
  hash.add(rng_.fingerprint());
  for (const Unit& unit : units_) hash_unit(hash, unit);
  for (const Unit& unit : form_backup_) hash_unit(hash, unit);
  hash.add(benched_units_.size());
  for (const auto& [char_id, unit] : benched_units_) {
    hash.add(static_cast<u64>(char_id));
    hash_unit(hash, unit);
  }
  for (const std::vector<PartyMember>* records : {&party_, &party_b_, &bench_, &duel_roster_}) {
    hash.add(records->size());
    for (const PartyMember& member : *records) hash_member(hash, member);
  }
  hash_plans(hash, death_plans_);
  hash_plans(hash, idle_plans_);
  hash.add(attacked_.size());
  for (const int unit : attacked_) hash.add(static_cast<u64>(unit));
  hash.add(swapped_out_.size());
  for (const int char_id : swapped_out_) hash.add(static_cast<u64>(char_id));
  hash_array(hash, ring_);
  hash_array(hash, ring_repaint_);
  hash_array(hash, trap_);
  hash_array(hash, death_pending_);
  hash_array(hash, turn_claimed_);
  hash_array(hash, kill_script_run_);
  hash_array(hash, summon_kills_);
  hash_array(hash, cur_group_);
  hash_array(hash, dopple_mask_);
  hash_array(hash, dopple_b_);
  hash_array(hash, form_restore_);
  hash_array(hash, form_max_hp_);
  hash_array(hash, form_body_unit_);
  hash_array(hash, saved_vars_);
  hash_array(hash, pip_tech_colour_);
  hash_array(hash, confirm_target_);
  hash_array(hash, timeouts_);
  hash_array(hash, done_);
  for (const int value :
       {static_cast<int>(outcome_), result_code_, growth_.star, growth_.progress, growth_.counter, scene_, actions_, cursor_, action_id_, hit_counter_,
        summon_colour_, ring_summon_colour_, cur_script_seq_, gated_target_, creature_state_, creature_model_, creature_slot_, evo_pending_, seal_swap_,
        drain_.first, drain_.second, chain_actor_, chain_target_, chain_hits_, chain_owner_, active_pc_, confirm_actor_, field_state_, trap_state_,
        trap_before_.pc, trap_before_.enemy, static_cast<int>(trap_before_.shown), static_cast<int>(vary_innate_colour_), swaps_, stars_b_, turn_side_,
        static_cast<int>(versus_end_), form_owed_, opt_.battlefield, static_cast<int>(versus_), static_cast<int>(turn_fresh_), static_cast<int>(boss_),
        static_cast<int>(monster_party_), static_cast<int>(in_death_cast_), static_cast<int>(cast_all_), static_cast<int>(ring_repainted_),
        static_cast<int>(colour_row_), static_cast<int>(fizzled_), static_cast<int>(trap_fizzle_), static_cast<int>(inv_party_), static_cast<int>(inv_enemies_)})
    hash.add(static_cast<u64>(value));
  hash.add(cast_mask_);
  hash.add(boost_cancelled_);
  for (const bool cheat : {cheats_.god_mode, cheats_.boost, cheats_.max_stamina, cheats_.free_elements, cheats_.always_hit, cheats_.always_loot,
                           cheats_.instant_growth, cheats_.shared_growth})
    hash.add(cheat);
  // The summon bypasses enter the hash only while one is set.
  if (cheats_.summon_any_ring || cheats_.summon_repeat) hash.add(static_cast<u64>(cheats_.summon_any_ring ? 1 : 0) | (cheats_.summon_repeat ? 2 : 0));
  // The boosts and the difficulty enter the hash only while one is set.
  // The rare-loot multiplier enters as its count of half steps.
  const int rare_halves = static_cast<int>(std::lround(cheats_.rare_loot * 2.0f));
  if (cheats_.gold_percent != 100 || rare_halves != 2 || cheats_.hp_percent != 100 || cheats_.taken_percent != 100 || cheats_.dealt_percent != 100)
    for (const int value : {cheats_.gold_percent, rare_halves, cheats_.hp_percent, cheats_.taken_percent, cheats_.dealt_percent, static_cast<int>(cheats_.difficulty_bosses_only)})
      hash.add(static_cast<u64>(value));
  hash.add(static_cast<u64>(rewards_.gold));
  for (const std::vector<u16>* words : {&rewards_.drops, &rewards_.stolen, &rewards_.trapped}) {
    hash.add(words->size());
    for (const u16 word : *words) hash.add(word);
  }
  return hash.value();
}

// ------------------------------------------------------------------------------------------------ queries
std::vector<int> Battle::defeated_enemies() const {
  std::vector<int> out;
  for (int i = kPcSlots; i < kUnits; ++i) {
    const Unit& unit = units_[static_cast<size_t>(i)];
    if (unit.present && !unit.pc && (!unit.alive() || brain_.defeated(i))) out.push_back(unit.src_id);
  }
  return out;
}

int Battle::alive_count(bool pcs) const {
  int count = 0;
  for (int i = pcs ? 0 : kPcSlots; i < (pcs ? kPcSlots : kUnits); ++i)
    if (units_[static_cast<size_t>(i)].alive()) ++count;
  return count;
}

// Rainbow (0xFC) and colourless cells are never sealed.
// A sealed cell is judged by the element it casts now (a tech that became a double / triple tech takes that tech's colour).
bool Battle::element_sealed(int pc, int cell) const {
  if (!player_unit(pc) || cell < 0 || cell >= data::kGridCells) return false;
  return colour_sealed(pc, cell_element(pc, cell));
}

bool Battle::summon_blocked(int pc, int cell) const {
  if (!player_unit(pc) || cell < 0 || cell >= data::kGridCells) return false;
  const int id = cell_element(pc, cell);
  if (id <= 0 || static_cast<size_t>(id) >= tables_.elements.size()) return false;
  const data::ElemRec& element = tables_.elements[static_cast<size_t>(id)];
  if (!(element.b(0) & 0x40)) return false;
  const bool ring_allows = cheats_.summon_any_ring || (ring_summon_colour_ >= 0 && ring_summon_colour_ == ring_colour_of(element.colour_bit()));
  return !ring_allows || star_counter(side_of(pc)) <= 0;
}

bool Battle::colour_sealed(int pc, int id) const {
  if (id <= 0 || static_cast<size_t>(id) >= tables_.elements.size()) return false;
  const int colour = data::colour_index_of_bit(element_colour(id, side_of(pc)) & 0xFC);
  return colour >= 0 && (unit(pc).lo & (0x800u << (4 * colour))) != 0;
}

// The partner's cell for a double / triple tech: the first open grid cell whose word is exactly `tech`; it counts only while that cell is
// unused and its seal flag is clear, the partner's gauge reaches the cell's row, it has 1.0 stamina and none of the lo statuses 0x203000C0.
int Battle::combo_partner_cell(int pc, int tech) const {
  const Unit& partner = unit(pc);
  if (!partner.present || !partner.pc) return -1;
  for (int cell = 0; cell < data::kGridCells; ++cell) {
    if (!partner.usable[static_cast<size_t>(cell)] || partner.cells[static_cast<size_t>(cell)] != tech) continue;
    if (partner.used[static_cast<size_t>(cell)] || partner.seal_flag[static_cast<size_t>(cell)]) return -1;
    if (partner.gauge < cell / data::kGridCols || partner.stamina < 10 || (partner.lo & kComboPartnerBlockLo)) return -1;
    return cell;
  }
  return -1;
}

// A tech record names its double-tech partner tech at +0x20 (the result at +0x26), or its two triple-tech partner techs at +0x22 / +0x24
// (the result at +0x28). The other two party slots are searched in slot order: a double tech takes the first of them that holds the partner
// tech; a triple tech needs each of them to hold one of its two partner techs. The casting PCs are the record's character bytes +0x14..+0x16
// matched against the party; each gives up the cell that offered the tech. A versus side's techs are judged within that side.
ComboTech Battle::combo_at(int pc, int cell) const {
  ComboTech combo;
  if (!player_unit(pc) || cell < 0 || cell >= data::kGridCells) return combo;
  const Unit& caster = unit(pc);
  const int id = caster.cells[static_cast<size_t>(cell)] & 0x3FFF;
  if (!caster.usable[static_cast<size_t>(cell)] || id <= 0 || static_cast<size_t>(id) >= tables_.elements.size()) return combo;
  const data::ElemRec& tech = tables_.elements[static_cast<size_t>(id)];
  const int base = side_first(side_of(pc)), slot_of_pc = pc - base;
  const std::array<int, 2> others{slot_of_pc == 0 ? 1 : 0, slot_of_pc == 2 ? 1 : 2};
  std::array<int, kPcSlots> given{-1, -1, -1};
  given[static_cast<size_t>(slot_of_pc)] = cell;
  if (tech.rd16(0x22) == 0) {
    const int partner_tech = tech.rd16(0x20);
    if (partner_tech == 0) return combo;
    for (int other : others) {
      const int partner_cell = combo_partner_cell(base + other, partner_tech);
      if (partner_cell < 0) continue;
      given[static_cast<size_t>(other)] = partner_cell;
      combo.element = tech.rd16(0x26);
      break;
    }
  } else {
    for (int other : others) {
      int partner_cell = -1;
      for (const size_t offset : {size_t{0x22}, size_t{0x24}}) {
        const int found = combo_partner_cell(base + other, tech.rd16(offset));
        if (found >= 0) partner_cell = found;
      }
      if (partner_cell < 0) return combo;
      given[static_cast<size_t>(other)] = partner_cell;
    }
    combo.element = tech.rd16(0x28);
  }
  if (combo.element <= 0 || static_cast<size_t>(combo.element) >= tables_.elements.size()) return ComboTech{};
  combo.slot_cells = given;
  const data::ElemRec& result = tables_.elements[static_cast<size_t>(combo.element)];
  for (size_t k = 0; k < combo.units.size(); ++k) {
    const int char_id = result.b(0x14 + k);
    if (char_id == 0xFF) continue;
    for (int slot = 0; slot < kPcSlots; ++slot)
      if (given[static_cast<size_t>(slot)] >= 0 && unit(base + slot).src_id == char_id) {
        combo.units[k] = base + slot;
        combo.cells[k] = given[static_cast<size_t>(slot)];
      }
  }
  return combo;
}

// The element menu of a PC. Every PC's table starts again from its own cells; each cell of `pc` that offers a double / triple tech puts
// it into its own cell and into the cell each partner gives up, and `pc`'s seal flags are judged anew by what its cells show. The
// partners' flags stay as they were. A versus side's menus touch that side only.
void Battle::open_element_menu(int pc) {
  if (!player_unit(pc)) return;
  const int base = side_first(side_of(pc));
  for (int slot = 0; slot < kPcSlots; ++slot) units_[static_cast<size_t>(base + slot)].combo_word.fill(0);
  for (int cell = 0; cell < data::kGridCells; ++cell) {
    const ComboTech combo = combo_at(pc, cell);
    if (!combo.element) continue;
    for (int slot = 0; slot < kPcSlots; ++slot)
      if (combo.slot_cells[static_cast<size_t>(slot)] >= 0)
        units_[static_cast<size_t>(base + slot)].combo_word[static_cast<size_t>(combo.slot_cells[static_cast<size_t>(slot)])] = static_cast<u16>(combo.element);
  }
  Unit& unit = units_[static_cast<size_t>(pc)];
  for (size_t cell = 0; cell < data::kGridCells; ++cell)
    if (unit.stack[cell] && unit.qty[cell] == 0) unit.used[cell] = true;
  unit.seal_flag.fill(false);
  refresh_seal_flags(pc);
}

void Battle::refresh_seal_flags(int pc) {
  if (pc < 0 || pc >= kUnits) return;
  Unit& unit = units_[static_cast<size_t>(pc)];
  for (size_t cell = 0; cell < data::kGridCells; ++cell) {
    const int id = unit.combo_word[cell] ? unit.combo_word[cell] : unit.cells[cell] & 0x3FFF;
    if (!unit.usable[cell] || id <= 0 || static_cast<size_t>(id) >= tables_.elements.size() || (element_colour(id, side_of(pc)) & 0xFC) == 0xFC) continue;
    unit.seal_flag[cell] = colour_sealed(pc, id);
  }
}

int Battle::cell_element(int pc, int cell) const {
  if (!player_unit(pc) || cell < 0 || cell >= data::kGridCells) return 0;
  const ComboTech combo = combo_at(pc, cell);
  return combo.element ? combo.element : unit(pc).cells[static_cast<size_t>(cell)] & 0x3FFF;
}

bool Battle::element_usable(int pc, int cell) const {
  if (!player_unit(pc) || cell < 0 || cell >= data::kGridCells) return false;
  const Unit& caster = unit(pc);
  if (element_sealed(pc, cell) || summon_blocked(pc, cell)) return false;
  if (!caster.can_open_menu() || caster.stamina <= 0) return false;
  if (!caster.usable[static_cast<size_t>(cell)] || caster.used[static_cast<size_t>(cell)]) return false;
  return caster.gauge >= cell / data::kGridCols;
}

int Battle::auto_hit_level(int actor, int target, bool fallback_weak) const {
  const Unit& attacker = unit(actor);
  const bool fatigued = (attacker.lo & st::kFatigued) != 0;
  static const int kNeedNormal[3] = {10, 20, 30}, kNeedFatigued[3] = {10, 22, 35};
  const bool fresh = player_unit(actor) && (confirm_actor_ != actor || confirm_target_[static_cast<size_t>(actor)] != target);
  for (int k = 2; k >= 0; --k) {
    const int figure = fresh ? hit_figure_fresh(actor, target, k) : hit_chance_shown_for(actor, target, k);
    if (figure > 79 && attacker.stamina >= (fatigued ? kNeedFatigued[k] : kNeedNormal[k])) return k;
  }
  return fallback_weak && chain_cost(0, attacker) <= attacker.stamina ? 0 : -1;
}

int Battle::hit_chance_for(int actor, int target, int strength, bool any_target) const {
  const Unit& attacker = unit(actor);
  const Unit& target_unit = unit(target);
  if (cheats_.always_hit && attacker.pc) return 100;
  ChanceIn in;
  const int stat = strength == 0 ? attacker.hit : strength == 1 ? attacker.hit_med : attacker.hit_heavy;
  const int scripted_base = attacker.hit_ovr[static_cast<size_t>(std::clamp(strength, 0, 2))];
  in.base = scripted_base >= 0 ? scripted_base : hit_base(stat, attacker.eq.wp_acc);
  in.hit_mod = attacker.mod[1];
  in.evd = target_unit.evd + target_unit.eq.evd_gear;
  in.evd_mod = target_unit.mod[3];
  in.attacker_hero_set = attacker.hero_set;
  in.target_dizzy = (target_unit.lo & st::kDizzy) != 0;
  in.pc_attacker = attacker.pc;
  in.hits = (attacker.pc && chain_actor_ == actor && (any_target || chain_target_ == target)) ? chain_hits_ : 0;
  in.strength = strength;
  in.always_hit = (attacker.hi & st::kHiAlwaysHit) != 0;
  in.dark = player_unit(active_pc_) && (unit(active_pc_).lo & st::kDark) != 0;
  in.target_asleep = (target_unit.lo & st::kAsleep) != 0;
  return battle::hit_chance(in);
}

int Battle::hit_figure_fresh(int actor, int target, int strength) const {
  const Unit& attacker = unit(actor);
  const Unit& target_unit = unit(target);
  const int stat = strength <= 0 ? attacker.hit : strength == 1 ? attacker.hit_med : attacker.hit_heavy;
  return stat - target_unit.evd * target_unit.mod[3] / 100;
}

int Battle::hit_chance_shown_for(int actor, int target, int strength) const {
  const Unit& attacker = unit(actor);
  const Unit& target_unit = unit(target);
  if (cheats_.always_hit && attacker.pc) return 100;
  const size_t row = static_cast<size_t>(std::clamp(strength, 0, 2));
  const int stat = row == 0 ? attacker.hit : row == 1 ? attacker.hit_med : attacker.hit_heavy;
  ChanceIn in;
  in.base = attacker.hit_ovr[row] >= 0 ? attacker.hit_ovr[row] : hit_base(stat, attacker.eq.wp_acc);
  in.hit_mod = attacker.mod[1];
  in.evd = target_unit.evd;
  in.evd_mod = target_unit.mod[3];
  in.hits = (attacker.pc && chain_actor_ == actor && chain_target_ == target) ? chain_hits_ : 0;
  in.strength = static_cast<int>(row);
  in.always_hit = (attacker.hi & st::kHiAlwaysHit) != 0;
  in.dark = (attacker.lo & st::kDark) != 0;
  return battle::hit_chance_shown(in);
}

int Battle::hit_budget(int actor) const {
  const Unit& actor_unit = unit(actor);
  if (!costs_waived(actor_unit)) return actor_unit.stamina;
  const auto timer = actor_unit.timers.find(32 + std::countr_zero(st::kHiNoStaminaCost));
  return actor_unit.stamina + 10 * (timer == actor_unit.timers.end() ? 0 : timer->second);
}

// A hidden / off-stage enemy (ops 34 / 35 / 5B) is not on the cursor ring, so a single-target command cannot aim at it.
bool Battle::validate(const Command& cmd, std::string* why) const {
  auto no = [&](const char* reason) {
    if (why) *why = reason;
    return false;
  };
  if (outcome_ != Outcome::Ongoing) return no("battle is over");
  if (!player_unit(cmd.actor)) return no("actor cannot act");
  const Unit& actor_unit = unit(cmd.actor);
  // A versus command belongs to the acting side; while a Dopplegang pick is open, only that pick may come.
  if (versus_ && form_owed_ >= 0 && (cmd.kind != Command::Kind::Form || cmd.actor != form_owed_)) return no("a Dopplegang pick is open");
  if (versus_ && side_of(cmd.actor) != acting_side()) return no("not this side's turn");
  // The state commands. In a versus battle the menu ones belong to the side whose turn it is, and a Dopplegang pick to the cast that
  // opened it (whichever side holds the turn once the cast is over).
  switch (cmd.kind) {
    case Command::Kind::EndTurn:
      if (!versus_) return no("only a versus battle has turns");
      return side_of(cmd.actor) == turn_side_ ? true : no("not this side's turn");
    case Command::Kind::Focus:
    case Command::Kind::ElementMenu: return !versus_ || can_act(cmd.actor) ? true : no("actor cannot act");
    case Command::Kind::Form:
      if (versus_ && form_owed_ != cmd.actor) return no("no Dopplegang pick is open");
      if (!actor_unit.present || !actor_unit.pc) return no("actor cannot act");
      // A versus pick may keep the character's own form: it still closes the pick, which the other game waits for.
      if (cmd.form < 0) return actor_unit.form >= 0 || versus_ ? true : no("already in the character's own form");
      if (static_cast<size_t>(cmd.form) >= tables_.enemies.size() || (versus_ && !dopple_has(cmd.form, side_of(cmd.actor)))) return no("not in the pool");
      return true;
    case Command::Kind::Engage:
      if (!versus_) return no("only a versus battle stages an engage");
      if (side_of(cmd.actor) != turn_side_ || !can_act(cmd.actor)) return no("actor cannot act");
      if (cmd.target < 0 || cmd.target >= kPlayerUnits || side_of(cmd.target) == side_of(cmd.actor) || !unit(cmd.target).standing())
        return no("bad engage target");
      return true;
    default: break;
  }
  if (!can_act(cmd.actor)) return no("actor cannot act");
  switch (cmd.kind) {
    case Command::Kind::Attack: {
      if (cmd.chain.empty() || cmd.chain.size() > kMaxChain) return no("chain length must be 1..4");
      // A hit starts only while the stamina covers its unfatigued cost; while the costs are waived nothing is paid, so no fatigue term
      // either.
      const bool free = costs_waived(actor_unit);
      int budget = actor_unit.stamina;
      for (int strength : cmd.chain) {
        if (strength < 0 || strength > 2) return no("bad strength");
        const int cost = free ? weapon_stamina_cost(strength, false) : chain_cost(strength, actor_unit);
        if (cost > budget) return no("not enough stamina for the chain");
        if (!free) budget -= cost;
      }
      break;
    }
    case Command::Kind::Element:
      if (!element_usable(cmd.actor, cmd.cell)) return no("element not usable");
      break;
    case Command::Kind::Defend:
    case Command::Kind::Run: break;
    case Command::Kind::Swap: {
      if (!swap_enabled()) return no("party swap is off in this battle");
      const std::vector<int> candidates = swap_candidates(cmd.actor);
      if (std::find(candidates.begin(), candidates.end(), cmd.swap_in) == candidates.end()) return no("that character cannot swap in");
      break;
    }
    default: break;
  }
  if (cmd.target >= kUnits) return no("bad target");
  if (cmd.target >= 0 && cmd.kind != Command::Kind::Defend && cmd.kind != Command::Kind::Run && !is_pc_slot(cmd.target) && brain_.untargetable(cmd.target))
    return no("the target is off-stage");
  if (cmd.kind == Command::Kind::Element && cmd.target >= 0 && element_usable(cmd.actor, cmd.cell)) {
    const int id = cell_element(cmd.actor, cmd.cell);
    if (id > 0 && static_cast<size_t>(id) < tables_.elements.size()) {
      const TargetSpec spec = target_spec(tables_.elements[static_cast<size_t>(id)]);
      const Unit& target_unit = units_[static_cast<size_t>(cmd.target)];
      if (!target_unit.present) return no("no such target");
      if (side_of(cmd.target) == side_of(cmd.actor) ? !spec.party : !spec.enemies) return no("this element cannot be aimed at that side");
      if (spec.self_only && cmd.target != cmd.actor) return no("this element only affects its caster");
      if (spec.ko_only ? !(target_unit.lo & st::kKO) : !target_unit.standing()) return no(spec.ko_only ? "this element needs a knocked-out target" : "the target is knocked out");
    }
  }
  return true;
}

// ------------------------------------------------------------------------------------------------ party swap
const Unit* Battle::benched_unit(int char_id) const {
  const auto kept = benched_units_.find(char_id);
  return kept != benched_units_.end() ? &kept->second : nullptr;
}

std::vector<int> Battle::swap_candidates(int pc) const {
  std::vector<int> out;
  if (!swap_enabled() || !is_pc_slot(pc) || static_cast<size_t>(pc) >= party_.size() || !can_act(pc)) return out;
  const Unit& leaving = unit(pc);
  if (leaving.form >= 0) return out;
  for (const PartyMember& member : bench_) {
    // A character that left the field in this battle can always come back; the others must be in the reserve.
    const auto kept = benched_units_.find(member.char_id);
    if (kept == benched_units_.end() && std::find(opt_.swap_reserve.begin(), opt_.swap_reserve.end(), member.char_id) == opt_.swap_reserve.end()) continue;
    if (kept != benched_units_.end() ? !kept->second.alive() : member.hp <= 0) continue;
    out.push_back(member.char_id);
  }
  return out;
}

// ------------------------------------------------------------------------------------------------ Dopplegang / Pip
std::vector<int> Battle::dopple_pool(int side) const {
  std::vector<int> out;
  for (int i = 0; i < 256; ++i)
    if (dopple_has(i, side)) out.push_back(i);
  return out;
}

bool Battle::dopple_credit(int enemy_unit, int last_pc) {
  if (enemy_unit < kPcSlots || enemy_unit >= kUnits || last_pc < 0 || last_pc >= kPcSlots) return false;
  const Unit& last_unit = units_[static_cast<size_t>(last_pc)];
  const Unit& enemy = units_[static_cast<size_t>(enemy_unit)];
  if (!last_unit.present || !enemy.present || enemy.pc || enemy.src_id < 0 || static_cast<size_t>(enemy.src_id) >= tables_.enemies.size()) return false;
  bool eligible = last_unit.pc && last_unit.src_id == 26;
  for (const u16 acc_id : last_unit.eq.acc) eligible = eligible || acc_id == 0xFC;
  const auto& rec = tables_.enemies[static_cast<size_t>(enemy.src_id)];
  if (!eligible || (rec.raw[0xA6] & 0x80)) return false;
  const int slot = rec.raw[0x2B];
  const u16 bit = static_cast<u16>(1u << (slot & 15));
  u16& word = dopple_mask_[static_cast<size_t>(slot >> 4)];
  const bool added = (word & bit) == 0;
  word = static_cast<u16>(word | bit);
  return added;
}

// A creature form grows with the stars left: extra = stars left - (record +0xA6 & 0x7F); when positive, ATK / DEF / MAG / MDEF each add
// extra >> 4, >> 3 or >> 2 by their 2-bit selector in record +0xA7 (bits 0-1, 2-3, 4-5, 6-7; 0 = no growth), capped at 255.
void Battle::scale_creature_form(Unit& unit, const data::StatRec& rec, int side) const {
  const int extra = static_cast<int>(std::clamp<s64>(static_cast<s64>(star_counter(side)) - rec.star_threshold(), 0, 0xFFFF));
  if (extra <= 0) return;
  const u8 selectors = rec.star_growth();
  int* stats[4] = {&unit.atk, &unit.def, &unit.mag, &unit.mdef};
  for (int k = 0; k < 4; ++k) {
    const int selector = selectors >> (2 * k) & 3;
    if (selector != 0) *stats[k] = std::min(255, *stats[k] + (extra >> (5 - selector)));
  }
}

bool Battle::transform(int unit_index, int form) {
  if (!player_unit(unit_index) || !units_[static_cast<size_t>(unit_index)].present || !units_[static_cast<size_t>(unit_index)].pc) return false;
  Unit& unit = units_[static_cast<size_t>(unit_index)];
  const size_t side = static_cast<size_t>(side_of(unit_index));
  if (form < 0) {
    if (unit.form < 0) return false;
    const int hp = unit.hp;
    unit = form_backup_[static_cast<size_t>(unit_index)];
    unit.hp = hp, unit.max_hp = form_max_hp_[side];
    unit.countdown = 8;
    if (PartyMember* member = record_of(unit_index)) member->stat[0] = form_max_hp_[side];
    form_restore_[side] = false;
    return true;
  }
  if (static_cast<size_t>(form) >= tables_.enemies.size()) return false;
  if (unit.form < 0) form_backup_[static_cast<size_t>(unit_index)] = unit, form_max_hp_[side] = unit.max_hp, form_body_unit_[side] = unit_index;
  form_restore_[side] = true;
  const auto& rec = tables_.enemies[static_cast<size_t>(form)];
  const Unit old = unit;
  Unit fresh{};
  fresh.present = fresh.pc = true;
  fresh.src_id = old.src_id;
  fresh.form = form;
  fresh.name = enemy_label(form);
  if (fresh.name.empty()) fresh.name = std::format("monster{}", form);
  fresh.max_hp = form_max_hp_[side], fresh.hp = old.hp;
  fresh.ap = 8, fresh.countdown = 8, fresh.stamina = old.stamina, fresh.gauge = -1;
  fresh.gender = old.gender;
  fresh.hero_set = old.hero_set;
  fresh.home_facing = old.home_facing;
  load_monster_record(fresh, rec, st::kPartyShown);
  scale_creature_form(fresh, rec, static_cast<int>(side));
  // The form's grid loses its lock bits, so the gauge tops out at the deepest row holding an element.
  fresh.gauge_max = -1;
  for (size_t cell = 0; cell < data::kGridCells; ++cell) {
    fresh.cells[cell] &= 0x3FFF;
    if (fresh.cells[cell] != 0) fresh.gauge_max = static_cast<int>(cell) / data::kGridCols;
  }
  unit = std::move(fresh);
  return true;
}

Unit Battle::exit_unit(int unit_index) const {
  const Unit& unit = units_.at(static_cast<size_t>(unit_index));
  if (!player_unit(unit_index) || !unit.pc || unit.form < 0) return unit;
  Unit own = form_backup_[static_cast<size_t>(unit_index)];
  const size_t side = static_cast<size_t>(side_of(unit_index));
  if (form_restore_[side] && form_body_unit_[side] == unit_index) own.hp = unit.hp;
  return own;
}

// Pip's form change (pgdat mode 45): the innate colour becomes the colour with the most colour points (script vars 4..0xE = green white
// black red yellow blue; the last of equal ones), the six counters are zeroed, the kind byte, AP 8, countdown 21, the form's tech cells
// (bits 14-15 kept; the third only for a second form) and the growth column are written to the unit and the party record. A non-empty
// unit cell that takes a new tech loses its used bit; an empty one stays empty (the party record cell is written either way).
void Battle::evolve(int unit_index, int form) {
  if (!player_unit(unit_index) || !pip_form(form)) return;
  Unit& unit = units_[static_cast<size_t>(unit_index)];
  const size_t side = static_cast<size_t>(side_of(unit_index));
  int best_points = 0, best_colour = 0;
  for (int k = 0; k < 6; ++k) {
    const int points = saved_var(2 + k);
    if (best_points <= points) best_points = points, best_colour = k;
  }
  unit.innate = static_cast<u8>((unit.innate & 3) | (4 << best_colour));
  for (int k = 0; k < 6; ++k) set_saved_var(2 + k, 0);
  evo_pending_ = 0;
  form_restore_[side] = false;
  form_max_hp_[side] = unit.max_hp;
  form_body_unit_[side] = unit_index;
  unit.kind = form;
  unit.ap = 8, unit.countdown = 21;
  const size_t tech_base = static_cast<size_t>(form - 0x2B) * 3;
  for (size_t k = 0; k < kPipTechCells.size(); ++k) {
    if (k == 2 && form <= 0x2D) break;
    u16& cell = unit.cells[static_cast<size_t>(kPipTechCells[k])];
    if (cell != 0) {
      cell = static_cast<u16>((cell & 0xC000) | kPipTechs[tech_base + k]);
      unit.used[static_cast<size_t>(kPipTechCells[k])] = false;
    }
    if (PartyMember* member = record_of(unit_index)) {
      u16& record_cell = member->cells[static_cast<size_t>(kPipTechCells[k])];
      record_cell = static_cast<u16>((record_cell & 0xC000) | kPipTechs[tech_base + k]);
    }
  }
  pip_tech_colour_[side] = unit.innate;
  if (PartyMember* record = record_of(unit_index)) {
    PartyMember& member = *record;
    member.kind = form;
    member.evolved = true;
    member.growth_col = kPipGrowthCol[static_cast<size_t>(form - 0x2B)];
    member.lv99 = lv99_targets(tables_, form);
  }
  say(std::format("{} changes form: kind {:#x}, innate {:#x}", unit.name, form, unit.innate));
}

int Battle::saved_var(int index) const {
  return (brain_.has_script_vars() ? brain_.script_var(2 * index) : saved_vars_[static_cast<size_t>(index)]) & 0xFFFF;
}

void Battle::set_saved_var(int index, int value) {
  if (brain_.has_script_vars()) brain_.set_script_var(2 * index, value & 0xFFFF);
  else saved_vars_[static_cast<size_t>(index)] = static_cast<u16>(value);
}

std::array<u16, 8> Battle::saved_vars() const {
  std::array<u16, 8> out{};
  for (size_t k = 0; k < out.size(); ++k) out[k] = static_cast<u16>(saved_var(static_cast<int>(k)));
  return out;
}

void Battle::count_colour_point(int actor, const data::ElemRec& element) {
  auto is_pip = [](const PartyMember& member) { return member.char_id == kPipCharId; };
  if (std::none_of(party_.begin(), party_.end(), is_pip)) return;
  const int colour = data::colour_index_of_bit(static_cast<u8>(element.colour_bit() & 0xFC));
  if (colour < 0) return;
  const PartyMember* caster = record_of(actor);
  const bool pip_casts = caster && pip_form(caster->char_id);
  set_saved_var(2 + colour, saved_var(2 + colour) + (pip_casts ? 2 : 1));
}

u8 Battle::element_colour(int id, int side) const {
  if (id < 0 || id >= static_cast<int>(tables_.elements.size())) return 0;
  const u8 colour_bit = tables_.elements[static_cast<size_t>(id)].colour_bit();
  if (id == kVaryInnateElement && vary_innate_colour_) return static_cast<u8>((colour_bit & 3) | vary_innate_colour_);
  const u8 pip_colour = pip_tech_colour_[versus_ && side == 1 ? 1 : 0];
  return pip_colour && pip_tech(id) ? static_cast<u8>((colour_bit & 3) | (pip_colour & 0xFC)) : colour_bit;
}

int Battle::seq_colour(int element_id, int side) const {
  if (element_id < 0 || element_id >= static_cast<int>(tables_.elements.size())) return -1;
  if (tables_.elements[static_cast<size_t>(element_id)].b(0) & 0x80) return -1;
  const u8 colour_mask = element_colour(element_id, side) & 0xFC;
  if (colour_mask == 0) return 0;
  if (colour_mask == 0xFC) return 6;
  return data::colour_index_of_bit(colour_mask);
}

void Battle::finish_ring(const data::ElemRec& element, int colour) {
  if (ring_repainted_) ring_ = ring_repaint_;
  else if (!(element.b(0) & 0x80) && element.mode() != 5) ring_push(ring_, colour);
  ring_repainted_ = false;
  judge_ring_summon_colour();
}

void Battle::judge_ring_summon_colour() {
  int shared = -1;
  for (int colour : ring_) {
    if (colour < 0) continue;
    if (shared >= 0 && colour != shared) {
      ring_summon_colour_ = -1;
      return;
    }
    shared = colour;
  }
  if (shared >= 0) ring_summon_colour_ = shared;
}

// ------------------------------------------------------------------------------------------------ damage plumbing
// A knocked-out enemy runs its kill script; the death element it queues (a scripted death) is cast by the dying unit once the killing
// action has ended (run_reactions). An invincible unit (Debug tab) stays up at 1 HP.
// An enemy that dies while a summon is the current action is noted under the summon's colour; the first colour to claim it keeps it.
void Battle::note_summon_kill(int unit_index) {
  if (summon_colour_ < 0) return;
  const u16 bit = static_cast<u16>(1u << unit_index);
  if (std::none_of(summon_kills_.begin(), summon_kills_.end(), [&](u16 mask) { return (mask & bit) != 0; }))
    summon_kills_[static_cast<size_t>(summon_colour_)] |= bit;
}

void Battle::kill(int unit_index) {
  Unit& victim = units_[static_cast<size_t>(unit_index)];
  if (invincible(unit_index) || undying(unit_index)) {
    victim.hp = std::max(victim.hp, 1);
    return;
  }
  victim.hp = 0;
  victim.hp_written_zero = false;
  // A PC loses its inflicted statuses except lo 0x400480 / hi 0x1FE00000; the permanent ones stay. The stat modifiers keep their values.
  if (victim.pc) drop_inflicted(victim, st::kKoKeepLo, st::kKoKeepHi);
  victim.lo |= st::kKO;
  victim.guard = victim.guard_pose = false;
  say(std::format("  {} is knocked out", victim.name));
  if (!victim.pc) run_kill_script(unit_index);
}

// Any hit on a unit that already has the KO bit (a revive clears it first) knocks it out once more: HP 0, the guard and a PC's inflicted
// statuses go as in kill, and it takes the death flag, so a member knocked out by its save record falls down at its first hit. No kill
// script starts again.
void Battle::knock_out_again(int unit_index) {
  Unit& victim = units_[static_cast<size_t>(unit_index)];
  victim.hp = 0;
  if (victim.pc) drop_inflicted(victim, st::kKoKeepLo, st::kKoKeepHi);
  victim.guard = victim.guard_pose = false;
  victim.record_ko = false;
}

KoRoster Battle::knocked_out_roster() const {
  KoRoster roster;
  for (int i = 0; i < kUnits; ++i) {
    const Unit& unit = units_[static_cast<size_t>(i)];
    if (!unit.present || !(unit.lo & st::kKO)) continue;
    roster.down |= 1u << i;
    if (unit.pc || death_pending_[static_cast<size_t>(i)]) roster.again |= 1u << i;
  }
  return roster;
}

// A member knocked out by its save record falls here when the action did not hit it or missed it: its event of this action shows the
// KO, or the action's last event notes it. A status roll that landed the KO bit left the HP alone: that unit is killed here (HP 0, a
// PC's inflicted statuses, an enemy's kill script), and its event of this action carries the HP 0 and the owed scripted death.
void Battle::knock_out_rest(const KoRoster& before) {
  u32 unhit = 0;
  for (int i = 0; i < kUnits; ++i) {
    const Unit& unit = units_[static_cast<size_t>(i)];
    if (!unit.present || !(unit.lo & st::kKO)) continue;
    const auto own = std::find_if(events_.rbegin(), events_.rend(), [&](const ActionEvent& event) { return event.action == action_id_ && event.target == i; });
    if (!(before.down >> i & 1u)) {
      if (unit.hp == 0) continue;
      kill(i);
      if (own == events_.rend()) continue;
      own->hp_after = unit.hp;
      own->ko_owed = own->ko && death_pending_[static_cast<size_t>(i)];
      continue;
    }
    if (!(before.again >> i & 1u)) continue;
    const bool first_fall = unit.record_ko;
    knock_out_again(i);
    if (!first_fall) continue;
    if (own == events_.rend()) unhit |= 1u << i;
    else own->ko = true;
  }
  if (unhit && !events_.empty() && events_.back().action == action_id_) events_.back().ko_again |= unhit;
}

// The poison step's KO of a PC keeps the inflicted hi word and lo bits 1..15 (poison itself goes) and empties the stamina.
void Battle::poison_kill(int unit_index) {
  Unit& victim = units_[static_cast<size_t>(unit_index)];
  if (invincible(unit_index)) {
    victim.hp = std::max(victim.hp, 1);
    return;
  }
  victim.hp = 0;
  victim.hp_written_zero = false;
  drop_inflicted(victim, st::kPoisonKoKeepLo, 0xFFFFFFFFu);
  victim.lo |= st::kKO;
  victim.stamina = 0;
  victim.guard = victim.guard_pose = false;
  say(std::format("  {} is knocked out by poison", victim.name));
}

void Battle::run_kill_script(int unit_index) {
  note_summon_kill(unit_index);
  kill_script_run_[static_cast<size_t>(unit_index)] = true;
  std::vector<EnemyAction> plan;
  brain_.on_killed(*this, unit_index, rng_, plan);
  if (!plan.empty()) {
    death_plans_.emplace_back(unit_index, std::move(plan));
    death_pending_[static_cast<size_t>(unit_index)] = true;
  }
}

// The kill script starts for every enemy at HP 0 (or KO'd), however it got there: a battle script can write the HP to 0 itself.
void Battle::scan_kills() {
  for (int i = kPcSlots; i < kUnits && outcome_ == Outcome::Ongoing; ++i) {
    const Unit& unit = units_[static_cast<size_t>(i)];
    if (!unit.present || unit.pc) continue;
    if (unit.hp > 0 && !(unit.lo & st::kKO)) {
      kill_script_run_[static_cast<size_t>(i)] = false;
      continue;
    }
    if (kill_script_run_[static_cast<size_t>(i)]) continue;
    say(std::format("  {} is knocked out", unit.name));
    run_kill_script(i);
  }
}

// An undying unit's damage is cut to HP - 1 (the number shows the cut value). Cheats tab, God mode: a hit (weapon / element damage, not a
// heal) on a PC does nothing -- value 0, code 1 ("no damage": no number, HP kept).
void Battle::god_filter(int target, DamageOut& dmg) const {
  if (undying(target) && dmg.code != 2 && dmg.code != 3) dmg.value = std::min(dmg.value, std::max(0, units_[static_cast<size_t>(target)].hp - 1));
  if (!cheats_.god_mode || target < 0 || target >= kPcSlots || dmg.code == 3) return;
  dmg.value = 0;
  dmg.code = 1;
}

int Battle::hit_percent(int actor, int target) const {
  if (!difficulty_applies()) return 100;
  if (target < kPcSlots) return actor == target ? 100 : cheats_.taken_percent;
  return actor >= 0 && actor < kPcSlots ? cheats_.dealt_percent : 100;
}

// Code 3 heals, code 2 and negative values do nothing; a self-inflicted KO leaves the actor at 1 HP. Battle boost cancels the damage
// (code 0 or 1, the value 0 included) a PC would take; its heals still land.
void Battle::damage_unit(int actor, int target, int value, int code) {
  Unit& target_unit = units_[static_cast<size_t>(target)];
  if (target == gated_target_) value = 0;
  // A KO'd unit takes neither damage nor healing: it is knocked out again (only a revive clears the KO).
  if (target_unit.lo & st::kKO) {
    knock_out_again(target);
    return;
  }
  if (code == 3) {
    target_unit.hp = std::min(target_unit.max_hp, target_unit.hp + value);
    return;
  }
  if (code == 2 || value < 0) return;
  if (boost_shields(target)) {
    boost_cancelled_ |= 1u << target;
    return;
  }
  target_unit.hp -= value;
  if (target_unit.lo & st::kCursed) {
    target_unit.stamina -= 10;
    note_text(TextEvent::Kind::Stamina, target, 0, -1, -10);
  }
  if (target_unit.hp <= 0 && invincible(target)) target_unit.hp = 1;
  if (target_unit.hp <= 0) {
    if (target == actor) target_unit.hp = 1;
    else kill(target);
  }
}

// The gate is checked after the mode has written the target's result word: a weapon hit always, an element whose colour is not the gate's.
bool Battle::colour_gated(int actor, int target, int element_id) const {
  const int gate = brain_.colour_gate();
  if (gate == 0 || !is_pc_slot(actor) || is_pc_slot(target)) return false;
  return element_id < 0 || data::colour_index_of_bit(static_cast<u8>(element_colour(element_id, side_of(actor)) & 0xFC)) + 1 != gate;
}

// The queued death casts of the units killed during the last action (kill script, slot 3). The dying unit is still in the alive mask until
// its script ends, so the plan runs without the actor's alive test and the unit keeps blocking the victory test (death_pending_) until
// it has been cast.
void Battle::run_death_plans() {
  scan_kills();
  run_idle_plans();
  for (int guard = 0; guard < 16 && !death_plans_.empty() && outcome_ == Outcome::Ongoing; ++guard) {
    auto [unit, plan] = std::move(death_plans_.front());
    death_plans_.erase(death_plans_.begin());
    begin_action();
    in_death_cast_ = true;
    int poison_step = 1, timer_steps = 1;
    for (size_t i = 0; i < plan.size(); ++i) {
      const EnemyAction& action = plan[i];
      if (outcome_ != Outcome::Ongoing) break;
      // Every op 67 of a kill script is its own executor action (the Time Devourer's 341, then 526); its targets share one.
      if (i > 0 && action.seq != plan[i - 1].seq) begin_action();
      cur_script_seq_ = action.seq;
      cur_group_ = action.group;
      std::tie(poison_step, timer_steps) = exec_action(unit, action);
      cur_script_seq_ = -1;
      cur_group_.fill(0xFF);
    }
    in_death_cast_ = false;
    death_pending_[static_cast<size_t>(unit)] = false;
    post_action(unit, poison_step, timer_steps);
    check_end();
  }
}

// What the idle loops queued while the scripts settled (a hidden unit's arrival cast) is one action per unit; casting can wake further loops.
void Battle::run_idle_plans() {
  brain_.take_idle_plans(*this, idle_plans_);
  for (int guard = 0; guard < 16 && !idle_plans_.empty() && outcome_ == Outcome::Ongoing; ++guard) {
    auto [unit, plan] = std::move(idle_plans_.front());
    idle_plans_.erase(idle_plans_.begin());
    if (units_[static_cast<size_t>(unit)].present) {
      begin_action();
      run_plan(unit, plan, false);
      check_end();
    }
    brain_.take_idle_plans(*this, idle_plans_);
  }
}

// After a PC-led action whose lowest target is an enemy (no PC among the targets) the target list is walked in ascending order and every
// unit still alive gets its "attacked" script (slot 4); the attacks it queues are executed like any queued action (counter-attacks).
// Those are enemy-led, so they start no further slot 4. Then the idle loops get their pass; death plans run before the counters and after
// that pass (a loop may have written a unit's HP to 0).
void Battle::run_reactions() {
  run_death_plans();
  std::vector<int> list;
  list.swap(attacked_);
  if (list.empty() || is_pc_slot(list.front())) list.clear();
  for (const int unit : list) {
    if (outcome_ != Outcome::Ongoing) break;
    if (!units_[static_cast<size_t>(unit)].standing()) continue;
    std::vector<EnemyAction> plan;
    brain_.on_attacked(*this, unit, rng_, plan);
    if (plan.empty()) continue;
    begin_action();
    note_text(TextEvent::Kind::Counter, unit);
    run_plan(unit, plan, false);
    check_end();
  }
  if (outcome_ == Outcome::Ongoing) brain_.idle_pass(*this, rng_);
  run_death_plans();
}

// ------------------------------------------------------------------------------------------------ text events
void Battle::note_text(TextEvent::Kind kind, int unit, int set, int bit, int value) {
  if (!opt_.text_events) return;
  TextEvent text;
  text.kind = kind;
  text.unit = unit;
  text.set = set;
  text.bit = bit;
  text.value = value;
  pending_texts_.push_back(text);
}

void Battle::note_status_texts(TextEvent::Kind kind, int unit, int set, u32 bits) {
  if (!opt_.text_events) return;
  const Unit& target_unit = units_[static_cast<size_t>(unit)];
  for (int bit = 0; bit < 32; ++bit) {
    if (!(bits >> bit & 1u)) continue;
    const bool stat = set == 1 && bit >= 6 && bit <= 11;
    note_text(kind, unit, set, bit, stat ? target_unit.mod[static_cast<size_t>(bit - 6)] : 0);
  }
}

void Battle::note_stamina(int unit, int before) {
  const int now = units_[static_cast<size_t>(unit)].stamina;
  if (now != before) note_text(TextEvent::Kind::Stamina, unit, 0, -1, now - before);
}

void Battle::note_gauge(int unit, int before) {
  const int now = units_[static_cast<size_t>(unit)].gauge;
  if (now != before) note_text(TextEvent::Kind::Gauge, unit, 0, -1, now - before);
}

void Battle::attach_texts(bool after) {
  if (pending_texts_.empty()) return;
  std::vector<TextEvent>& into = !events_.empty() && events_.back().action == action_id_ ? events_.back().texts : stray_texts_;
  for (TextEvent& text : pending_texts_) {
    text.after = after;
    into.push_back(text);
  }
  pending_texts_.clear();
}

void Battle::set_status_bit(int target, int set, int bit) {
  Unit& target_unit = units_[static_cast<size_t>(target)];
  (set == 0 ? target_unit.lo : target_unit.hi) |= 1u << bit;
  const int idx = bit + 32 * set;
  if (!status_is_timed(set, bit)) return;
  target_unit.timers[idx] = status_timer(idx, target_unit.dur, target_unit.eq.dur_mod);
  // Frozen lands: the countdown word gains 3 and the freeze ends at the unit's next action.
  if (set == 0 && (1u << bit) == st::kDefeated) {
    target_unit.freeze_pending = true;
    target_unit.countdown = (target_unit.countdown + 3) & 0xFFFF;
  }
}

void Battle::thaw_on_action(int unit) {
  Unit& actor = units_[static_cast<size_t>(unit)];
  if (!actor.freeze_pending) return;
  actor.freeze_pending = false;
  note_status_texts(TextEvent::Kind::Ended, unit, 0, actor.lo & 0x60000000u & ~actor.perm_lo);
  actor.lo &= ~0x60000000u;
  actor.timers.erase(29);
  actor.timers.erase(30);
}

// Nothing lands on an immune target. Hi bits 29..31 only stay when one of the target's accessories is 0xF9..0xFB (then an old one of them
// in the permanent word goes, the element's colour joins as the shield bits, and bits 29..31 / 0..5 land without a roll), else bits 0..5 and
// 29..31 are stripped. A colour shield in the mask replaces the inflicted one. Per bit: skipped when the skip mask has it, chance doubled
// when the weakness mask has it, lands on rnd(1,99) <= chance unless already set. "Already set" reads the hi word as it was before the
// colour shield was cleared, so the colour the target already has is cleared and not set again (its old timer stays). No bit is special
// (lo bit 31 is the blue seal, not a kill).
bool Battle::apply_status_bits(int target, u32 lo, u32 hi, int chance, u8 colour_bit) {
  Unit& target_unit = units_[static_cast<size_t>(target)];
  if (target_unit.hi & st::kHiImmune) {
    if ((lo | hi) != 0 && target_unit.in_turn_order()) note_text(TextEvent::Kind::Immune, target);
    return false;
  }
  u32 hi_before = target_unit.hi;
  bool special = false;
  if (hi & 0xE0000000u) {
    special = std::any_of(target_unit.eq.acc.begin(), target_unit.eq.acc.end(), [](u16 id) { return id >= 0xF9 && id <= 0xFB; });
    if (special) {
      if (target_unit.perm_hi & hi & 0xE0000000u) {
        target_unit.hi &= ~(target_unit.perm_hi & ~0x1FFFFFC0u);
        target_unit.perm_hi &= 0x1FFFFFC0u;
      }
      hi_before &= 0x1FFFFFC0u;
      hi |= static_cast<u32>(colour_bit >> 2);
    } else {
      hi &= 0x1FFFFFC0u;
    }
  }
  if (hi & 0x3Fu) target_unit.hi = (target_unit.hi & ~0x3Fu) | (target_unit.perm_hi & 0x3Fu);
  bool any = false;
  for (int set = 0; set < 2; ++set) {
    const u32 mask = set == 0 ? lo : hi;
    for (int bit = 0; bit < 32; ++bit) {
      if (!(mask >> bit & 1u) || !target_unit.in_turn_order()) continue;
      if ((set == 0 ? target_unit.skip_lo : target_unit.skip_hi) >> bit & 1u) {
        note_text(TextEvent::Kind::Immune, target, set, bit);
        continue;
      }
      if (set == 0 && (1u << bit) == st::kKO && (invincible(target) || undying(target))) continue;
      const bool weak = ((set == 0 ? target_unit.weak_lo : target_unit.weak_hi) >> bit & 1u) != 0;
      const bool direct = special && set == 1 && (bit < 6 || bit > 28);
      const bool had = ((set == 0 ? target_unit.lo : hi_before) >> bit & 1u) != 0;
      // A rolled status on a target weak to it: its texts say so.
      auto mark_weak = [&] {
        if (opt_.text_events && weak && !direct) pending_texts_.back().weak = true;
      };
      if (!direct && !status_roll(rng_, chance, weak)) {
        if (!had) {
          note_text(TextEvent::Kind::Resisted, target, set, bit);
          mark_weak();
        }
        continue;
      }
      any = true;
      if (had) continue;
      set_status_bit(target, set, bit);
      // A stat status is noted by the mode that sets its percent.
      if (set == 0 || bit < 6 || bit > 11) {
        note_text(TextEvent::Kind::Applied, target, set, bit);
        mark_weak();
      }
      say(std::format("  {} gains status {}:{:#x}", target_unit.name, set, 1u << bit));
    }
  }
  return any;
}

bool Battle::apply_status(int target, const data::ElemRec& rec, int side) {
  return apply_status_bits(target, rec.status_lo(), rec.status_hi() & st::kHiApplyMask, rec.status_pct(),
                           element_colour(static_cast<int>(&rec - tables_.elements.data()), side));
}

bool Battle::force_status_bits(int target, u32 lo) {
  Unit& target_unit = units_[static_cast<size_t>(target)];
  bool any = false;
  for (int bit = 0; bit < 32; ++bit) {
    if (!(lo >> bit & 1u) || !target_unit.in_turn_order() || (target_unit.lo >> bit & 1u) || (target_unit.skip_lo >> bit & 1u)) continue;
    set_status_bit(target, 0, bit);
    note_text(TextEvent::Kind::Applied, target, 0, bit);
    any = true;
  }
  return any;
}

// ------------------------------------------------------------------------------------------------ weapon attack
void Battle::weapon_begin(int actor, int aim, int strength, u32 target_mask) {
  summon_colour_ = -1;
  thaw_on_action(actor);
  Unit& attacker = units_[static_cast<size_t>(actor)];
  attacker.result_code = 0xFF;
  // Script var 0x22 / 0x28 + 6 * pc = the hit strength (0 weak / 1 strong / 2 fierce), not the weapon class.
  brain_.on_attack(*this, actor, 0, strength, target_mask);
  if (attacker.pc && (chain_actor_ != actor || chain_target_ != aim)) {
    chain_actor_ = actor;
    chain_target_ = aim;
    chain_hits_ = 0;
  }
}

bool Battle::weapon_strike(int actor, int target, int strength, int aim, bool missed) {
  Unit& attacker = units_[static_cast<size_t>(actor)];
  Unit& target_unit = units_[static_cast<size_t>(target)];
  const int chance = hit_chance_for(actor, target, strength, aim >= 0);
  // Dev: every PC weapon attack misses; "all": every weapon attack, the enemies' too.
  static const char* const force_miss = std::getenv("OC_BATTLE_MISS");
  static const bool force_miss_all = force_miss && std::string_view(force_miss) == "all";
  const bool rolled = roll_hit(rng_, chance);
  const bool hit = (force_hit_ >= 0 ? force_hit_ == 1 : rolled) && !missed && !(force_miss && (attacker.pc || force_miss_all));
  static const char* kStrName[] = {"weak", "medium", "heavy"};
  ActionEvent ev;
  ev.kind = ActionEvent::Kind::Weapon;
  ev.actor = actor;
  ev.death_cast = in_death_cast_;
  ev.target = target;
  ev.strength = strength;
  ev.aim = aim;
  ev.hp_before = ev.hp_after = target_unit.hp;
  boost_cancelled_ = 0;
  if (!hit) {
    say(std::format("{} {} attack on {}: miss ({}%)", attacker.name, kStrName[strength], target_unit.name, chance));
    ev.text = log_.back();
    ev.code = 2;
    boost_cure();
    note_event(ev);
    return false;
  }
  const int ci = colour_of(attacker) < 0 ? kNoColour : colour_of(attacker);
  // The hit takes the colour of the attacker's colour status (hi bits 0..5, set by the Turn elements) when it has one, else its innate
  // colour; the innate colour keeps its own point either way.
  const int shield = data::colour_index_of_bit(static_cast<u8>((attacker.hi & 0x3Fu) << 2));
  const int attack_colour = shield >= 0 ? shield : ci;
  const int ct = colour_of(target_unit);
  WeaponIn input;
  input.atk = attacker.atk;
  input.wp = weapon_term(attacker);
  input.wp_var = attacker.eq.wp_var;
  input.def = target_unit.def;
  input.arm = ceil100(target_unit.eq.arm, target_unit.mod[2]);
  input.arm_var = target_unit.eq.arm_var;
  input.arm_soft = (target_unit.lo & 0x4008) != 0;
  input.mult = attacker.pc ? kPcStrMul[static_cast<size_t>(strength)] : kEnemyStrMul[static_cast<size_t>(strength)];
  input.colour_mille = colour_multiplier(ci, attack_colour, ring_, ct);
  input.strength = strength;
  input.weapon_class = attacker.eq.wp_class;
  input.hero_set = attacker.hero_set;
  input.slayer = (attacker.eq.slayer & target_unit.hi) != 0;
  input.resisted = (target_unit.eq.guard_hi & attacker.hi) != 0;
  input.gear_up = (attacker.eq.gear_flags & data::gearflag::kDmgUp) != 0;
  input.gear_down = (target_unit.eq.gear_flags & data::gearflag::kDmgDown) != 0;
  input.target_afraid = (target_unit.lo & st::kAfraid) != 0;
  input.opposite_colour = ct >= 0 && attack_colour < 6 && kOpp[static_cast<size_t>(ct)] == attack_colour;
  input.guarding = target_unit.pc && target_unit.guard;
  input.forced_crit = force_crit_;
  DamageOut damage = weapon_damage(rng_, input);
  if (target_unit.hi & st::kHiWeaponImmune) {
    damage.value = 0;
    damage.code = 2;
  } else if ((target_unit.hi & st::kHiWeaponAbsorb) && damage.value > 0) {
    damage.code = 3;
  }
  if (damage.code == 0) damage.value = scale_percent(damage.value, hit_percent(actor, target));
  god_filter(target, damage);
  ev.gated = damage.code != 2 && colour_gated(actor, target, -1);
  if (ev.gated) damage.value = 0;
  say(std::format("{} {} attack on {}: {}{} ({}%, x{})", attacker.name, kStrName[strength], target_unit.name, damage.value, damage.crit ? " CRIT" : "",
                  chance, input.colour_mille));
  ev.text = log_.back();
  // A landed hit wakes the target and ends its confusion, with their timers (inflicted bits only; permanent ones stay).
  const u32 woken = target_unit.lo & (st::kAsleep | st::kConfused) & ~target_unit.perm_lo;
  target_unit.lo &= ~woken;
  if (woken & st::kAsleep) target_unit.timers.erase(14);
  if (woken & st::kConfused) target_unit.timers.erase(20);
  note_status_texts(TextEvent::Kind::Cured, target, 0, woken);
  const bool alive0 = target_unit.in_turn_order();
  const bool record_ko0 = target_unit.record_ko;
  damage_unit(actor, target, damage.value, damage.code);
  if ((attacker.hi & st::kHiDrain) && damage.code != 2 && damage.value != 0) drain_ = {actor, damage.value};
  if (boost_cancelled_ >> target & 1u) {
    damage.value = 0;
    damage.code = 2;
  }
  boost_cure();
  ev.value = damage.value;
  ev.code = damage.code == 3 || damage.code == 2 ? damage.code : (damage.value == 0 && !ev.gated ? 1 : 0);
  ev.crit = damage.crit;
  ev.ko = (alive0 || record_ko0) && !target_unit.in_turn_order() && !target_unit.record_ko;
  ev.ko_owed = ev.ko && death_pending_[static_cast<size_t>(target)];
  ev.hp_after = target_unit.hp;
  note_event(ev);
  return true;
}

void Battle::weapon_landed(int actor, int strength) {
  Unit& attacker = units_[static_cast<size_t>(actor)];
  // The chain counter: a landed hit of a PC that is not confused adds its strength's step; a miss leaves it.
  if (attacker.pc && !(attacker.lo & st::kConfused)) chain_hits_ += kChainAdd[static_cast<size_t>(strength)];
  // A party member's gauge fills (battle boost: to the top). The game moves the gauge only in the party's end-of-action step, so a
  // monster's hits never charge it.
  if (player_unit(actor)) {
    const int gauge_before = attacker.gauge;
    attacker.gauge = cheats_.boost ? attacker.gauge_max : std::clamp(attacker.gauge + strength + 1, -1, attacker.gauge_max);
    note_gauge(actor, gauge_before);
    attach_texts(false);
  }
}

void Battle::do_weapon_attack(int actor, int target, int strength) {
  const SealRefreshOnExit refresh{*this, target};
  weapon_begin(actor, target, strength, 1u << target);
  const KoRoster knocked_out = knocked_out_roster();
  const bool landed = weapon_strike(actor, target, strength, -1, false);
  knock_out_rest(knocked_out);
  if (!landed) return;
  weapon_landed(actor, strength);
  pay_drain();
}

// The sweep is one hit: the stamina, the chain step and the gauge are paid once. Its targets are every enemy an all-targets element would
// reach when it starts (cast_element), in ascending unit order, each with its own hit roll (the chain counter applies to all of them) and
// damage. A miss is not cleared between the targets: every target after one that missed misses too, its roll still drawn. Only a sweep
// that missed nobody adds the chain step and fills the gauge. The scripts see the whole target set as the attack's target mask. A versus
// sweep strikes the other side.
void Battle::do_weapon_sweep(int actor, int aim, int strength) {
  u32 targets = 0;
  const int foes = versus_ ? 1 - side_of(actor) : 1;
  for (int i = side_first(foes); i < side_end(foes); ++i)
    if (units_[static_cast<size_t>(i)].present && units_[static_cast<size_t>(i)].standing() && (cast_mask_ >> i & 1u)) targets |= 1u << i;
  if (targets == 0) targets = 1u << aim;
  weapon_begin(actor, aim, strength, targets);
  const size_t first = events_.size();
  const KoRoster knocked_out = knocked_out_roster();
  bool missed = false;
  for (int i = 0; i < kUnits; ++i) {
    if (!(targets >> i & 1u)) continue;
    const SealRefreshOnExit refresh{*this, i};
    if (!weapon_strike(actor, i, strength, aim, missed)) missed = true;
  }
  knock_out_rest(knocked_out);
  for (size_t k = first + 1; k < events_.size(); ++k)
    if (events_[k].kind == ActionEvent::Kind::Weapon && events_[k].actor == actor && events_[k].aim == aim) events_[k].hit_index = events_[first].hit_index;
  if (!missed) weapon_landed(actor, strength);
  pay_drain();
}

void Battle::do_pc_weapon_hit(int actor, int target, int strength) {
  const Unit& attacker = units_[static_cast<size_t>(actor)];
  if (attacker.pc && strength == 2 && attacker.eq.wp_sweeps) do_weapon_sweep(actor, target, strength);
  else do_weapon_attack(actor, target, strength);
}

// ------------------------------------------------------------------------------------------------ element / tech
std::array<int, 6> Battle::tech_participants(int actor, const data::ElemRec& element) const {
  std::array<int, 6> list{-1, -1, -1, -1, -1, -1};
  if (player_unit(actor)) {
    if (element.b(0x14) == 0xFF) return list;
    const int base = side_first(side_of(actor));
    for (size_t k = 0; k < 3; ++k)
      for (int slot = base; slot < base + kPcSlots; ++slot)
        if (element.b(0x14 + k) != 0xFF && units_[static_cast<size_t>(slot)].present && units_[static_cast<size_t>(slot)].src_id == element.b(0x14 + k)) list[k] = slot;
    return list;
  }
  if (element.b(0x17) == 0xFF) return list;
  for (size_t k = 0; k < std::min<size_t>(element.b(0x17), list.size()); ++k)
    if (cur_group_[k] < kUnits) list[k] = cur_group_[k];
  return list;
}

void Battle::do_element(int actor, int element_id, int row, int target, bool push_ring) {
  const SealRefreshOnExit refresh{*this, target};
  Unit& caster = units_[static_cast<size_t>(actor)];
  if (element_id < 0 || element_id >= static_cast<int>(tables_.elements.size())) return;
  const data::ElemRec& element = tables_.elements[static_cast<size_t>(element_id)];
  // A one-pass action (push_ring) marks the caster's result code slot itself; a multi-target cast marks it before its first pass.
  if (push_ring) caster.result_code = 0xFF;
  summon_colour_ = (element.b(0) & 0x40) ? data::colour_index_of_bit(element.colour_bit()) : -1;
  Unit& target_unit = units_[static_cast<size_t>(target)];
  const int hp0 = target_unit.hp;
  const bool alive0 = target_unit.in_turn_order();
  const bool record_ko0 = target_unit.record_ko;
  const size_t log0 = log_.size();
  boost_cancelled_ = 0;
  brain_.on_attack(*this, actor, 1, element_id, 1u << target);
  const int caster_side = side_of(actor);
  const int ci = colour_of(caster) < 0 ? kNoColour : colour_of(caster);
  int ce = data::colour_index_of_bit(element_colour(element_id, caster_side));
  const int ce_pool = ce < 0 ? kNoColour : ce;
  const int ct = colour_of(target_unit);
  int cmul = colour_multiplier(ci, ce_pool, ring_, ct);
  // The element modes' colour step: the timed field state (mode 6) halves (1) or raises by half (2) the multiplier.
  if ((field_state_ & 3) == 1) cmul /= 2;
  else if ((field_state_ & 3) == 2) cmul = cmul * 300 / 200;
  const int slot = slot_mille(row, element.level());
  const std::string& nm = tables_.element_name(element_id);
  // A caster sealed in the element's colour casts the forced miss (mode 50) instead, and its effect is the seal pack of that colour.
  const int seal_swap = seal_swap_ >= 0 ? seal_swap_ : seal_swap_colour(actor, element_id);
  const int mode = seal_swap ? 50 : element.mode();
  // An enemy's element action quarters every result value of a summon (record byte 0 bit 0x40) and halves those of ids 150..301, the
  // caster's own entry included; the reduced value is shown and applied. Scene 0x1D9 keeps the full values; a versus character's casts
  // are party casts.
  const int value_shift = player_unit(actor) || scene_ == kFullValueScene ? 0
                          : (element.b(0) & 0x40)                        ? 2
                          : (element_id >= 150 && element_id <= 301)     ? 1
                                                                         : 0;
  auto reduce = [&](int value) { return value > 0 ? value >> value_shift : value; };
  // Shared hit block of the damage modes: source 0 = MAG vs MDEF, 32 = ATK vs DEF, 33 = a fixed value.
  auto elem_in = [&](int source) {
    ElementIn in;
    in.source = source;
    in.mag = caster.mag;
    in.mag_term = ceil100(1 + caster.eq.mag_gear, caster.mod[4]);
    if (caster.lo & st::kSprain) in.mag_term = in.mag_term * 300 / 400;
    in.power = element.power();
    in.var = element.variance();
    in.mdef = target_unit.mdef;
    in.mdef_term = ceil100(1 + target_unit.eq.mdef_gear, target_unit.mod[5]);
    in.mdef_var = target_unit.eq.arm_var;
    in.atk = caster.atk;
    in.wp_term = weapon_term(caster);
    in.def = target_unit.def;
    in.arm_term = ceil100(target_unit.eq.arm, target_unit.mod[2]);
    in.arm_var = target_unit.eq.arm_var;
    in.arm_soft = (target_unit.lo & 0x4008) != 0;
    in.gear_up = (caster.eq.gear_flags & data::gearflag::kDmgUp) != 0;
    in.gear_down = (target_unit.eq.gear_flags & data::gearflag::kDmgDown) != 0;
    in.mdef_soft = (target_unit.lo & 8) != 0;
    in.slot_mille = slot;
    in.atk_matt_pct = caster.mod[4];
    in.tgt_mdef_pct = target_unit.mod[5];
    in.colour_mille = cmul;
    in.elem_colour = ce_pool;
    for (int colour = 0; colour < 6; ++colour)
      if (target_unit.hi >> colour & 1u) in.shield_colour = colour;
    in.target_colour = ct;
    in.opposite_colour = ct >= 0 && ce >= 0 && kOpp[static_cast<size_t>(ct)] == ce;
    in.armour_boost_colour = armour_boost_colour(target_unit.eq.armour_colour);
    // Absorbed: the element absorb status, or bit 1 of the innate byte / the armour colour byte with the element's colour in its mask.
    u8 absorb_mask = (target_unit.innate & 2) ? static_cast<u8>(target_unit.innate & 0xFC) : 0;
    if (target_unit.eq.armour_colour & 2) absorb_mask |= static_cast<u8>(target_unit.eq.armour_colour & 0xFC);
    in.target_absorb = (target_unit.hi & st::kHiAbsorb) != 0 || (absorb_mask & element_colour(element_id, caster_side)) != 0;
    in.target_immune = (target_unit.hi & st::kHiImmune) != 0;
    // Exploit: the element hi status mask meets the target hi word.
    in.exploit = (element.status_hi() & target_unit.hi & 0xE007FFFFu) != 0;
    return in;
  };
  // ActionEvent code: the damage roll's, or the status / utility mode's (2 = nothing landed).
  int code_override = -1;
  // What this target's pass writes into the caster's result code slot (-1 = nothing): the hit (0), heal (3) and miss (2) results write
  // the target's code into the caster's slot too, "no damage" (1) only while the slot is still marked (0xFF). A status-only result, a
  // revive and the field and ring modes write only the target's slot or none.
  int caster_write = -1;
  bool caster_write_if_marked = false;
  auto write_caster = [&](int code, bool if_marked = false) {
    caster_write = code;
    caster_write_if_marked = if_marked;
  };
  // The damage rolled, which is what the number shows; an overkill is not cut to the target's HP. -1 = no damage roll.
  int rolled_damage = -1;
  // replace >= 0: the value a mode writes over the roll of a target that is not immune; the roll's result code stays, and only a non-zero
  // roll drains.
  auto deal = [&](const ElementIn& in, int replace = -1) {
    DamageOut damage = element_damage(rng_, in);
    const bool roll_landed = damage.code != 2 && damage.value != 0;
    if (replace >= 0 && !in.target_immune) damage.value = replace;
    if (damage.code == 0) damage.value = scale_percent(damage.value, hit_percent(actor, target));
    god_filter(target, damage);
    damage.value = reduce(damage.value);
    if (damage.code != 3) rolled_damage = damage.value;
    code_override = damage.code;
    write_caster(damage.code, damage.code == 1);
    if ((caster.hi & st::kHiDrain) && mode != 35 && roll_landed && damage.value != 0) {
      drain_ = {actor, damage.value};
      write_caster(3);
    }
    say(std::format("{} casts {} on {}: {}{} (mode {}, slot {}, x{})", caster.name, nm, target_unit.name, damage.value, damage.code == 3 ? " healed" : "", mode, slot, cmul));
    damage_unit(actor, target, damage.value, damage.code);
    return damage;
  };
  // A heal hurts a target with hi 0x2000000 (code 0) and heals anyone else (code 3).
  auto heal_code = [&]() { return (target_unit.hi & 0x2000000u) ? 0 : 3; };
  // The heal's write into the caster's slot: a zero heal is "no damage"; a heal that hurts writes hit (0) for the flat heal (mode 43) and
  // nothing for the formula heal.
  auto write_caster_heal = [&](int amount) {
    if (amount == 0) write_caster(1, true);
    else if (heal_code() == 3) write_caster(3);
    else if (mode == 43) write_caster(0);
  };
  // The cure of the record's +0x18 / +0x1C statuses: the inflicted bits leave the target with their timers, no roll; the permanent ones stay.
  auto cure = [&]() {
    const u32 lo = element.status_lo() & ~target_unit.perm_lo;
    const u32 hi = element.status_hi() & st::kHiApplyMask & ~target_unit.perm_hi;
    note_status_texts(TextEvent::Kind::Cured, target, 0, target_unit.lo & lo);
    note_status_texts(TextEvent::Kind::Cured, target, 1, target_unit.hi & hi);
    target_unit.lo &= ~lo;
    target_unit.hi &= ~hi;
    for (auto it = target_unit.timers.begin(); it != target_unit.timers.end();) {
      const bool cured = it->first < 32 ? (lo >> it->first & 1u) != 0 : (hi >> (it->first - 32) & 1u) != 0;
      it = cured ? target_unit.timers.erase(it) : std::next(it);
    }
  };
  // The hit wakes (lo 0x4000) and un-confuses (lo 0x100000) the target; permanent bits stay.
  auto wake = [&]() {
    const u32 woken = target_unit.lo & (st::kAsleep | st::kConfused) & ~target_unit.perm_lo;
    target_unit.lo &= ~woken;
    if (woken & st::kAsleep) target_unit.timers.erase(14);
    if (woken & st::kConfused) target_unit.timers.erase(20);
    note_status_texts(TextEvent::Kind::Cured, target, 0, woken);
  };
  // Mode 30: message row (record +4) and the stolen word (record +0).
  int steal_msg = -1, steal_word = 0;
  // Modes 47 / 48: the caster's result word.
  int caster_word = -1;
  // Set to 1 before the mode, cleared by a mode that did nothing: a failed roll (modes 1 / 7 / 13 / 36), a trap the side already holds
  // (5), a field state already running (6), a cast row below 2 (12), a forced miss (50).
  bool landed = true;
  const bool frozen0 = (target_unit.lo & 0x20000000u) != 0;
  // The mode repainted the field ring itself.
  bool ring_done = false;
  // Mode 0's hit pass: the status roll first; element record +0xE bit 15 = a landed status cancels the damage, bit 14 = a target with hi
  // 0x2000000 is knocked out outright; else MAG damage (replace: see deal). Returns the result code.
  auto hit_pass = [&](int replace = -1) {
    const bool status_landed = apply_status(target, element, caster_side);
    const u16 flags = element.rd16(0xE);
    if ((flags & 0x4000) && (target_unit.hi & 0x2000000u)) {
      if (target_unit.in_turn_order() && !(target_unit.skip_lo & st::kKO)) {
        say(std::format("{} casts {} on {}: knocked out", caster.name, nm, target_unit.name));
        kill(target);
      }
      code_override = 0;
      write_caster(0);
    } else if (!(flags & 0x8000) || !status_landed) {
      return deal(elem_in(0), replace).code;
    } else {
      code_override = 0;
    }
    return 0;
  };

  gated_target_ = colour_gated(actor, target, element_id) ? target : -1;
  switch (mode) {
    case 0:
      hit_pass();
      break;
    case 35: {  // MAG damage without the absorb branch; the caster gains damage / element record +0xE (0 = all of it)
      ElementIn in = elem_in(0);
      in.target_absorb = false;
      const DamageOut damage = deal(in);
      // A damaging hit writes heal (3) into the caster's slot and hit (0) into the target's.
      if (damage.code == 0) write_caster(3);
      if (damage.code == 0 && damage.value > 0) {
        const int div = static_cast<s16>(element.rd16(0xE));
        caster.hp = std::min(caster.max_hp, caster.hp + (div != 0 ? damage.value / div : damage.value));
      }
      break;
    }
    case 32: {  // ATK / DEF damage, then the status roll (does not cancel the damage), wakes the target
      deal(elem_in(32));
      apply_status(target, element, caster_side);
      wake();
      break;
    }
    case 33: {  // power % of the current HP of the target (element record +0xE == 0) or of the caster, no colour / MDef stage, then status
      const Unit& src = element.rd16(0xE) == 0 ? target_unit : caster;
      ElementIn in = elem_in(33);
      in.fixed = src.hp * element.power() / 100;
      deal(in);
      apply_status(target, element, caster_side);
      break;
    }
    case 37: {  // mode 0 damage (no status), then the ring is repainted with element record +0xA / +0xC / +0xE, colour masks in the ring's
               // own form (bit 0 green .. bit 5 blue)
      deal(elem_in(0));
      for (int k = 0; k < 3; ++k) {
        const int colour = data::colour_index_of_bit(static_cast<u8>(element.b(static_cast<size_t>(0xA + 2 * k)) << 2));
        ring_repaint_[static_cast<size_t>(k)] = colour >= 0 && colour < 6 ? colour : -1;
      }
      ring_done = true;
      break;
    }
    case 39: {  // Big Catch (element 192): the creature on the hook comes from the Dopplegang pool; its power replaces the slot term
      // Cast state (once per cast, shared by every target): 0 = roll rnd(0, 16), 0 = the line breaks (state 1: no creature, every target misses);
      // else rnd(0, 255) until the slot's pool bit is set (an empty pool counts as a broken line), the record +2 :=
      // the creature table's model, state 2. The hit is mode 0's MAG damage (no status roll) with a slot term of max(10, (10000 - model) / 200) * 100
      // in place of the grid slot's 1000 +/- 125 n (e.g. model 86 gives 4900). The creature's own colour / strength does not enter the code.
      if (creature_state_ == 0) {
        creature_state_ = 1;
        if (rng_.rnd(0, 16) != 0) {
          bool any = false;
          // The creature table has one row per creature; a pool bit past it is never set.
          const int pool_n = static_cast<int>(kDoppleTable.size());
          for (int i = 0; i < pool_n && !any; ++i) any = dopple_has(i, caster_side);
          for (int tries = 0; any && tries < 4096; ++tries) {
            const int pool_slot = rng_.rnd(0, 255);
            if (pool_slot >= pool_n || !dopple_has(pool_slot, caster_side)) continue;
            creature_slot_ = pool_slot;
            creature_model_ = kDoppleTable[static_cast<size_t>(pool_slot)].model;
            creature_state_ = 2;
            break;
          }
        }
      }
      if (creature_state_ == 2) {
        ElementIn in = elem_in(0);
        in.slot_mille = std::max(10, (10000 - creature_model_) / 200) * 100;
        // The hit writes hit (0) into both slots whatever the roll gave.
        deal(in);
        code_override = 0;
        write_caster(0);
        say(std::format("{} hooks pool slot {} (model {})", caster.name, creature_slot_, creature_model_));
      } else {
        say(std::format("{} casts {} on {}: the line breaks, no creature", caster.name, nm, target_unit.name));
        code_override = 2;
        write_caster(2);
      }
      break;
    }
    case 15: {  // the status roll first; when nothing lands, mode 0 damage
      if (apply_status(target, element, caster_side)) {
        say(std::format("{} casts {} on {}: status", caster.name, nm, target_unit.name));
        code_override = 0;
        write_caster(0);
      } else {
        deal(elem_in(0));
      }
      break;
    }
    case 2: {  // the element's statuses, else lo 0x20000 or 0x40000 (rnd(0,1)) at the same chance; nothing -> code 2
      bool ok = apply_status(target, element, caster_side);
      if (!ok) ok = apply_status_bits(target, 1u << (17 + rng_.rnd(0, 1)), 0, element.status_pct());
      say(std::format("{} casts {} on {}: {}", caster.name, nm, target_unit.name, ok ? "status" : "no effect"));
      code_override = ok ? 0 : 2;
      if (!ok) write_caster(2);
      break;
    }
    case 10: {  // gate rnd(1,99) <= element record +0xA, a random lo bit of 0x8E8EA939, then the normal roll for it
      bool ok = false;
      if (rng_.rnd(1, 99) <= element.status_pct()) {
        int bit = 0;
        // Retry until a bit of the mask is hit (bounded, since a scripted roll source may never hit).
        for (int tries = 0; tries < 1024; ++tries) {
          bit = rng_.rnd(0, 31);
          if (0x8E8EA939u >> bit & 1u) break;
        }
        if (0x8E8EA939u >> bit & 1u) ok = apply_status_bits(target, 1u << bit, 0, element.status_pct());
      }
      say(std::format("{} casts {} on {}: {}", caster.name, nm, target_unit.name, ok ? "random status" : "no effect"));
      code_override = ok ? 0 : 2;
      if (!ok) write_caster(2);
      break;
    }
    case 36: {  // rnd(0,99) < element record +0xA sets the lo bits of the target's innate colour, no further roll; a failed gate clears
                // `landed`. The mode writes no result code: the target keeps the one its last action left.
      // Per colour: green white black red yellow blue.
      static constexpr u32 kCurse[6] = {0x901u, 0xE000u, 0xE0000u, 0x900008u, 0xE000010u, 0xA0000020u};
      landed = rng_.rnd(0, 99) < element.status_pct();
      const bool ok = landed && ct >= 0 && ct < 6 && force_status_bits(target, kCurse[static_cast<size_t>(ct)]);
      say(std::format("{} casts {} on {}: {}", caster.name, nm, target_unit.name, ok ? "colour curse" : "no effect"));
      code_override = target_unit.result_code;
      break;
    }
    case 45:  // Pip's form change (elements 0x80..0x85, power = the new kind); no damage list entry of its own
      evolve(actor, element.power());
      code_override = 1;
      break;
    case 50:  // a forced miss; the chain counter restarts
      say(std::format("{} uses {} on {}: {}", caster.name, nm, target_unit.name, seal_swap ? "sealed, miss" : "miss"));
      chain_hits_ = 0;
      code_override = 2;
      write_caster(2);
      landed = false;
      break;
    case 6: {  // element record +0xE & 0xFC = a colour: the whole ring takes it; else the timed field state (1 weaker / 2 stronger elements)
      const int field_word = element.rd16(0xE);
      if (field_word & 0xFC) {
        const int colour = data::colour_index_of_bit(static_cast<u8>(field_word & 0xFC));
        ring_repaint_.fill(colour >= 0 && colour < 6 ? colour : -1);
        ring_done = true;
      } else if ((field_state_ & 3) == 0) {
        // The state's timer (20 PC actions) never clears it in retail.
        field_state_ = field_word & 0xFF;
      } else {
        landed = false;
      }
      say(std::format("{} uses {}: field {:#x}", caster.name, nm, field_word));
      code_override = 0;
      break;
    }
    case 42: {  // the caster's innate colour := the ring colour present 3 times, else twice, else a random colour on the ring; like
                // mode 36 it writes no result code
      int pick = -1;
      for (int need : {3, 2}) {
        for (int colour = 0; colour < 6; ++colour)
          if (std::count(ring_.begin(), ring_.end(), colour) == need) pick = colour;
        if (pick >= 0) break;
      }
      if (pick < 0 && std::any_of(ring_.begin(), ring_.end(), [](int colour) { return colour >= 0 && colour < 6; })) {
        // Retail draws rnd(0,5) until it hits a ring colour (with an empty ring it never ends; we leave the colour).
        int colour = 0;
        for (int tries = 0; tries < 1024; ++tries) {
          colour = rng_.rnd(0, 5);
          if (std::count(ring_.begin(), ring_.end(), colour) != 0) {
            pick = colour;
            break;
          }
        }
      }
      if (pick >= 0) caster.innate = static_cast<u8>((caster.innate & 3u) | (4u << pick));
      say(std::format("{} uses {}: colour {}", caster.name, nm, pick));
      code_override = target_unit.result_code;
      break;
    }
    case 5: {  // element trap; the caster's side waits for element record +0xE cast by the other side
      int& trap = trap_[(versus_ ? caster_side == 0 : caster.pc) ? 0 : 1];
      if (trap != element.rd16(0xE)) {
        trap = element.rd16(0xE);
        trap_state_ = 2;
      } else {
        landed = false;
      }
      say(std::format("{} sets an element trap for {}", caster.name, element.rd16(0xE)));
      code_override = 0;
      break;
    }
    case 12:  // grid row of the cast < 2: no effect (code 2); else the target's slots of rows 0..row-1
              // lose their used bit: its lower levels are recharged
      if (row < 2) {
        code_override = 2;
        write_caster(2);
        landed = false;
      } else {
        for (int cell = 0; cell < 10 * row && cell < static_cast<int>(data::kGridCells); ++cell) target_unit.used[static_cast<size_t>(cell)] = false;
        code_override = 0;
      }
      say(std::format("{} uses {}: {}", caster.name, nm, row < 2 ? "no effect" : "lower levels recharged"));
      break;
    case 13: {  // gate rnd(1,99) <= +0xA, then the caster's inflicted negative statuses take the status roll on the target at +0xA % and
                // leave the caster (with their timers) whether they landed or not
      if (rng_.rnd(1, 99) > element.status_pct()) {
        say(std::format("{} casts {} on {}: no effect", caster.name, nm, target_unit.name));
        landed = false;
        code_override = 2;
        write_caster(2);
        break;
      }
      const u32 moved = caster.lo & ~caster.perm_lo & kRevengeStatuses;
      apply_status_bits(target, moved, 0, element.status_pct());
      caster.lo &= ~moved;
      for (int bit = 0; bit < 32; ++bit)
        if (moved >> bit & 1u) caster.timers.erase(bit);
      say(std::format("{} casts {} on {}: statuses {:#x} passed on", caster.name, nm, target_unit.name, moved));
      code_override = 0;
      break;
    }
    case 46: {  // Piggy Boink: mode 32's ATK / DEF damage without the status roll, power + the piggy-bank savings; wakes the target.
                // The rnd(0,15) draw would double the savings when below a counter that the battle never raises.
      rng_.rnd(0, 15);
      ElementIn in = elem_in(32);
      in.power += opt_.piggy_bank;
      deal(in);
      wake();
      break;
    }
    case 47: {  // rnd(0,5) colours until one that some PC (units 0..2, a versus caster's own side; innate colour mask >> 2) lacks; the whole
                // field ring takes it; no damage
      int colour = 0;
      const int party_base = versus_ ? side_first(caster_side) : 0;
      for (int tries = 0; tries < 1024; ++tries) {
        colour = rng_.rnd(0, 5);
        bool lacking = false;
        for (int pc = party_base; pc < party_base + kPcSlots; ++pc)
          if (!((units_[static_cast<size_t>(pc)].innate >> 2) & (1u << colour))) lacking = true;
        if (lacking) break;
      }
      ring_repaint_.fill(colour);
      ring_done = true;
      caster_word = (1 << colour) << 2;
      say(std::format("{} uses {}: field colour {}", caster.name, nm, colour));
      code_override = 0;
      break;
    }
    case 48: {  // the target's HP digits h / 100, (h % 100) / 10, h % 10 swapped three times (positions rnd(0,2), rnd(0,2)); the actor
                // gets HP 2 v and takes v damage, so it ends at v (0 -> the actor keeps 1)
      std::array<int, 3> digits{target_unit.hp % 10, (target_unit.hp % 100) / 10, target_unit.hp / 100};
      for (int k = 0; k < 3; ++k) {
        const int i = rng_.rnd(0, 2), j = rng_.rnd(0, 2);
        std::swap(digits[static_cast<size_t>(i)], digits[static_cast<size_t>(j)]);
      }
      const int value = digits[0] + digits[2] * 100 + digits[1] * 10;
      caster.hp = std::min(2 * value, 0x7FFF);
      caster_word = value;
      damage_unit(actor, actor, reduce(value), 0);
      say(std::format("{} uses {}: HP digits of {} -> {}", caster.name, nm, target_unit.name, value));
      code_override = 0;
      break;
    }
    case 49: {  // the target's stamina := 70; in battle 0x1D8 a PC target's occupied slots lose their used bit
      const int stamina_before = target_unit.stamina;
      target_unit.stamina = 70;
      note_stamina(target, stamina_before);
      // The port compares the scene id.
      if (scene_ == 0x1D8 && target_unit.pc)
        for (size_t cell = 0; cell < data::kGridCells; ++cell)
          if (target_unit.cells[cell] != 0) target_unit.used[cell] = false;
      say(std::format("{} uses {} on {}: stamina restored", caster.name, nm, target_unit.name));
      code_override = 0;
      break;
    }
    case 31:  // no-op modes
    case 34:
    case 38:
      say(std::format("{} uses {} on {}: no effect (mode {})", caster.name, nm, target_unit.name, mode));
      code_override = 0;
      break;
    case 40: {  // Suicide Bomb (348), Toxic Burst (387): the mode 0 hit pass (status roll included); unless the target is immune, the
                // result value of the target AND of the caster := the target's HP before the hit / 2 (toward zero). The roll keeps its
                // result code, and the caster's entry takes the same code: a zero roll is code 1 ("no damage") and both still lose the
                // HP / 2; a non-zero roll on an absorber (code 3) heals both. A dying caster (knocked out) takes nothing; a living one is
                // left at 1 HP at least. An immune target is a miss for both.
      const bool immune = (target_unit.hi & st::kHiImmune) != 0;
      const int half_hp = target_unit.hp / 2;
      const auto drain_before = drain_;
      code_override = hit_pass(half_hp);
      if (!immune && drain_ == drain_before) damage_unit(actor, actor, reduce(half_hp), code_override == 3 ? 3 : 0);
      say(std::format("{} uses {} on {}: {} (half HP, code {})", caster.name, nm, target_unit.name, immune ? -1 : half_hp, code_override));
      break;
    }
    case 41:  // the caster's control word := script var 45 (nothing else); the Mode Change packs read it back with script op 0x9F. Like
              // mode 36 it writes no result code.
      caster.ctrl12 = brain_.script_var(0xDE) & 0xFFFF;
      say(std::format("{} uses {}: no effect (mode 41)", caster.name, nm));
      code_override = target_unit.result_code;
      break;
    case 30: {  // pilfer: one steal per enemy; a row of the drop table, slot +4 (common) / +6 (rare)
      // Already stolen -> result 3 (nothing); the chance is the caster's raw heavy-hit byte on a fresh target, the heavy HIT% box figure
      // while the caster's weapon chain on that target runs; an opposite-gender target (a male caster against a female target, any other
      // caster against a male one) doubles it (byte arithmetic); element record +0xE != 0 then raises the rare chance from 10 to 20;
      // row = the enemy's drop row & 0x3FFF, both words empty -> result 3; rnd(0,100) >= chance -> result 2 (a miss); rnd(0,99) < rare chance -> slot +6 else +4; the word's bit 15 = an
      // element (id & 0x7FFF), else an item id. The loot goes into the stock at battle end on a victory only.
      // Every non-success path (already stolen, empty row, failed roll) sets the same result code 2 in the damage list (the MISS pop) and
      // the message row 3 ('Nothing to steal!') or 2 ('Attempt at thievery failed!') in the record.
      code_override = 2;
      steal_msg = 3;
      if (target_unit.stolen) {
        say(std::format("{} uses {} on {}: nothing left to steal", caster.name, nm, target_unit.name));
        break;
      }
      // A versus character carries nothing to steal.
      if (versus_ && target_unit.pc) {
        say(std::format("{} uses {} on {}: nothing to steal", caster.name, nm, target_unit.name));
        break;
      }
      const bool chained = chain_actor_ == actor && chain_target_ == target && chain_hits_ > 0;
      u8 chance = static_cast<u8>(caster.hit_heavy);
      if (chained) chance = static_cast<u8>(hit_chance_shown_for(actor, target, 2));
      if (cheats_.always_hit && caster.pc) chance = 100;
      const bool opposite = (caster.gender & 0x4000) == 0 ? (target_unit.gender & 0x4000) != 0 : (target_unit.gender & 0x8000) != 0;
      int rare = 10;
      if (opposite) {
        chance = static_cast<u8>(chance * 2);
        // The second acting unit's heavy-hit byte is not added: a player's command never sets that unit, so the byte would come from
        // outside the unit table.
        if (element.rd16(0xE) != 0) rare = 20;
      }
      if (caster.pc) rare = scaled_rare_chance(rare, cheats_.rare_loot);
      const size_t drop_index = static_cast<size_t>(target_unit.drop_row & 0x3FFF);
      const std::vector<data::DropRow>& drops = drop_table();
      if (drop_index >= drops.size() || (drops[drop_index].slot[2] == 0 && drops[drop_index].slot[3] == 0)) {
        say(std::format("{} uses {} on {}: nothing to steal", caster.name, nm, target_unit.name));
        break;
      }
      const bool roll_failed = !(steal_never_misses() && caster.pc) && rng_.rnd(0, 100) >= chance;
      if (force_hit_ >= 0 ? force_hit_ == 0 : roll_failed) {
        say(std::format("{} uses {} on {}: the steal fails (chance {})", caster.name, nm, target_unit.name, chance));
        steal_msg = 2;
        break;
      }
      const bool rare_roll = rng_.rnd(0, 99) < rare;
      int pick = rare_roll ? 3 : 2;
      // Cheats: the rare-loot multiplier's top step takes the rare word when there is one.
      if (rare_loot_always() && caster.pc) pick = drops[drop_index].slot[3] != 0 ? 3 : 2;
      const u16 word = drops[drop_index].slot[static_cast<size_t>(pick)];
      target_unit.stolen = true;
      code_override = 0;
      steal_word = word;
      // Message drop_index: 0 item, 1 element.
      steal_msg = (word & 0x8000) ? 1 : 0;
      rewards_.stolen.push_back(word);
      rewards_.stolen_loot.push_back({target_unit.src_id, pick});
      say(std::format("{} steals {} from {}", caster.name, (word & 0x8000) ? tables_.element_name(word & 0x7FFF) : tables_.item_name(word), target_unit.name));
      break;
    }
    case 44:  // actor := unit 0, partner := unit 4 for a scripted steal (mode 30 reads it): no damage
      say(std::format("{} uses {} on {}", caster.name, nm, target_unit.name));
      code_override = 0;
      write_caster(0);
      break;
    case 14:  // by the target's slot: an enemy slot takes mode 0's hit pass, a party slot the mode 3 heal (Saints hurts the enemies and
              // heals the party, whoever casts it); in a versus battle by the caster's side: the other side is hurt, its own healed
      if (versus_ ? side_of(target) != caster_side : !is_pc_slot(target)) {
        hit_pass();
        break;
      }
      [[fallthrough]];
    case 3:
    case 43: {
      // Mode 3 heals by the formula, mode 43 (the consumables) by the flat +0x0A; both then x125/100 with the caster's damage-up gear and
      // x75/100 with the target's damage-down gear. Mode 43's zero is "no damage" (code 1).
      int amount = mode == 43 ? element.status_pct() : heal_amount(rng_, caster.mag, element.status_pct(), slot);
      if (caster.eq.gear_flags & data::gearflag::kDmgUp) amount = amount * 125 / 100;
      if (target_unit.eq.gear_flags & data::gearflag::kDmgDown) amount = amount * 75 / 100;
      code_override = mode == 43 && amount == 0 ? 1 : heal_code();
      write_caster_heal(amount);
      amount = reduce(amount);
      if (target_unit.lo & st::kKO) say(std::format("{} casts {} on {}: {} is down, no effect", caster.name, nm, target_unit.name, target_unit.name));
      else say(std::format("{} casts {} on {}: heals {}", caster.name, nm, target_unit.name, amount));
      damage_unit(actor, target, amount, heal_code());
      // The formula heal also cures the record's statuses, gives the target power x 10 stamina and recharges each of its used cells
      // with chance +0x0C % (one rnd(0, 99) per cell, used or not).
      if (mode == 3 || mode == 14) {
        cure();
        const int stamina_before = target_unit.stamina;
        target_unit.stamina = cap_stamina(target_unit.stamina + element.power() * 10);
        note_stamina(target, stamina_before);
        for (size_t cell = 0; cell < data::kGridCells; ++cell)
          if (rng_.rnd(0, 99) < element.variance() && target_unit.used[cell]) target_unit.used[cell] = false;
      }
      break;
    }
    case 1:  // +0xE bit 0 clear: the status roll decides `landed`; set: the statuses are cured instead (the consumables, Purify) and
             // `landed` stays true. Code 0, or 2 (a miss) when nothing landed.
      say(std::format("{} casts {} on {} (status only)", caster.name, nm, target_unit.name));
      if (element.rd16(0xE) & 1) cure();
      else landed = apply_status(target, element, caster_side);
      code_override = landed ? 0 : 2;
      break;
    case 4: {
      if (!(target_unit.lo & st::kKO) && target_unit.hp != 0) {
        say(std::format("{} casts {}: {} is not down", caster.name, nm, target_unit.name));
        break;
      }
      int pct = 15;
      if (element.hits() != 0) pct = 100;
      else if (!caster.pc) pct = 15;
      else {
        static const int kTab[16] = {30, 20, 20, 20, 10, 10, 10, 5, 30, 40, 50, 60, 70, 80, 90, 100};
        const int native = element.level() - 1;
        const int distance = std::abs(row - native);
        pct = kTab[std::clamp(distance + 8 * (row > native ? 1 : 0), 0, 15)];
      }
      // The revived unit restarts with a full stamina bar and a fresh countdown (AP + rnd(0, AP / 4)). A revive that rounds to 0 HP
      // leaves the unit up at 0 HP: the next damage knocks it out again.
      target_unit.lo &= ~st::kKO;
      target_unit.record_ko = false;
      target_unit.hp = target_unit.max_hp * pct / 100;
      target_unit.countdown = target_unit.ap + rng_.rnd(0, target_unit.ap >> 2);
      target_unit.stamina = 70;
      brain_.on_revived(target);
      say(std::format("{} casts {}: {} revives with {} HP", caster.name, nm, target_unit.name, target_unit.hp));
      break;
    }
    case 7: {  // the +0x18 / +0x1C statuses at the +0xA chance, skip / immune masks; none landed -> code 2;
               // landed -> each stat of (+0x1C & 0xFC0) >> 6 takes power %. With +0xE != 0 that part needs a target wearing the hero set.
               // Then +0xC != 0 heals by the mode-3 formula with +0xC as its power, landed or not.
      if (element.rd16(0xE) == 0 || target_unit.hero_set) {
        landed = apply_status(target, element, caster_side);
        if (!landed) {
          say(std::format("{} casts {} on {}: no effect", caster.name, nm, target_unit.name));
          code_override = 2;
          write_caster(2);
        } else {
          say(std::format("{} casts {} on {}: stat modifier {}%", caster.name, nm, target_unit.name, element.power()));
          const u32 bits = (element.status_hi() & 0xFC0u) >> 6;
          for (int k = 0; k < 6; ++k)
            if (bits >> k & 1u) target_unit.mod[static_cast<size_t>(k)] = element.power();
          note_status_texts(TextEvent::Kind::Applied, target, 1, target_unit.hi & (bits << 6));
        }
      }
      if (element.variance() != 0) {
        int amount = heal_amount(rng_, caster.mag, element.variance(), slot);
        if (caster.eq.gear_flags & data::gearflag::kDmgUp) amount = amount * 125 / 100;
        if (target_unit.eq.gear_flags & data::gearflag::kDmgDown) amount = amount * 75 / 100;
        write_caster_heal(amount);
        amount = reduce(amount);
        say(std::format("{} casts {} on {}: heals {}", caster.name, nm, target_unit.name, amount));
        damage_unit(actor, target, amount, heal_code());
        code_override = heal_code();
      }
      break;
    }
    case 51:  // mode 29 when the caster wears the hero set, else a miss
      if (!caster.hero_set) {
        say(std::format("{} uses {} on {}: no effect without the hero set", caster.name, nm, target_unit.name));
        landed = false;
        code_override = 2;
        write_caster(2);
        break;
      }
      [[fallthrough]];
    case 29: {  // weapon tech: weapon formula per hit, no hit roll, no crit roll
      // Hit k is dealt by participant k of a double / triple or group tech, else every hit by the caster.
      const std::array<int, 6> participants = tech_participants(actor, element);
      const int hits = std::max<int>(1, element.hits());
      // The target's terms are taken once, before the first hit wakes it.
      const bool arm_soft = (target_unit.lo & 0x4008) != 0;
      const bool immune = (target_unit.hi & st::kHiWeaponImmune) != 0;
      const bool absorb = (target_unit.hi & st::kHiWeaponAbsorb) != 0;
      int total = 0;
      bool any = false;
      int last_hitter = actor;
      for (int hit = 0; hit < hits; ++hit) {
        const int hitter = participants[0] >= 0 && hit < static_cast<int>(participants.size()) ? participants[static_cast<size_t>(hit)] : -1;
        const Unit& attacker = hitter >= 0 ? units_[static_cast<size_t>(hitter)] : caster;
        last_hitter = hitter >= 0 ? hitter : actor;
        WeaponIn input;
        input.atk = attacker.atk;
        input.wp = weapon_term(attacker);
        input.wp_var = attacker.eq.wp_var;
        input.def = target_unit.def;
        input.arm = ceil100(target_unit.eq.arm, target_unit.mod[2]);
        input.arm_var = target_unit.eq.arm_var;
        input.arm_soft = arm_soft;
        input.mult = element.power();
        // Element record +0xC is NOT a damage floor: the raw damage is applied as computed (e.g. Headbutt's raw 5 stays 5).
        // Like every element command the hit takes the record's colour (not the caster's), without the field state step.
        const int attacker_colour = colour_of(attacker) < 0 ? kNoColour : colour_of(attacker);
        input.colour_mille = colour_multiplier(attacker_colour, ce_pool, ring_, ct);
        input.strength = 1;
        input.crit_roll = false;
        input.weapon_class = attacker.eq.wp_class;
        input.slayer = (attacker.eq.slayer & target_unit.hi) != 0;
        input.resisted = (target_unit.eq.guard_hi & attacker.hi) != 0;
        input.gear_up = (attacker.eq.gear_flags & data::gearflag::kDmgUp) != 0;
        input.gear_down = (target_unit.eq.gear_flags & data::gearflag::kDmgDown) != 0;
        input.target_afraid = (target_unit.lo & st::kAfraid) != 0;
        input.opposite_colour = ct >= 0 && ce >= 0 && kOpp[static_cast<size_t>(ct)] == ce;
        input.guarding = target_unit.pc && target_unit.guard;
        input.forced_crit = force_crit_;
        const DamageOut damage = weapon_damage(rng_, input);
        // A weapon-immune target's hit is the miss value -1, and the misses add up like damage.
        total += immune ? -1 : damage.value;
        any = true;
        // Every hit wakes the target and ends its confusion, unless the record's lo status mask names the status.
        const u32 woken = target_unit.lo & (st::kAsleep | st::kConfused) & ~element.status_lo() & ~target_unit.perm_lo;
        target_unit.lo &= ~woken;
        if (woken & st::kAsleep) target_unit.timers.erase(14);
        if (woken & st::kConfused) target_unit.timers.erase(20);
        note_status_texts(TextEvent::Kind::Cured, target, 0, woken);
      }
      // The target takes the plain sum. A weapon-immune target's result is a miss; its sum of -1 per hit is taken off its HP as damage
      // is, so from two hits on it gains a point per hit, past its max HP (a single -1 is the "no result" value and changes nothing).
      if (immune) {
        say(std::format("{} uses {} on {}: immune ({} hits)", caster.name, nm, target_unit.name, hits));
        if (total < -1 && target_unit.in_turn_order()) target_unit.hp -= total;
        code_override = 2;
        write_caster(2);
        break;
      }
      // Otherwise the sum takes the gear steps once more (the last hitter's flag 0x04, the target's 0x08); that value decides "no damage"
      // (which takes the sum as damage even from an absorber) and is the drain; a weapon absorber is healed by the sum.
      if (!absorb) total = scale_percent(total, hit_percent(actor, target));
      const Unit& last = units_[static_cast<size_t>(last_hitter)];
      int geared = std::max(0, total);
      if (last.eq.gear_flags & data::gearflag::kDmgUp) geared = geared * 125 / 100;
      if (target_unit.eq.gear_flags & data::gearflag::kDmgDown) geared = geared * 75 / 100;
      const int code = geared == 0 ? 1 : absorb ? 3 : 0;
      rolled_damage = reduce(total);
      say(std::format("{} uses {} on {}: {}{} ({} hits)", caster.name, nm, target_unit.name, any ? rolled_damage : 0, code == 3 ? " absorbed" : "", hits));
      damage_unit(actor, target, rolled_damage, code);
      if (code != 0) code_override = code;
      write_caster(code);
      if (code == 3) rolled_damage = -1;
      if ((last.hi & st::kHiDrain) && geared != 0) {
        drain_ = {last_hitter, reduce(geared)};
        write_caster(3);
      }
      break;
    }
    default:
      say(std::format("{} uses {} on {}: mode {} not implemented (no effect)", caster.name, nm, target_unit.name, mode));
      note_stub(std::format("element mode {}", mode));
      break;
  }
  if (!alive0 && (target_unit.lo & st::kKO)) knock_out_again(target);
  const bool gated = gated_target_ >= 0;
  gated_target_ = -1;
  boost_cure();
  ActionEvent ev;
  ev.kind = ActionEvent::Kind::Element;
  ev.actor = actor;
  ev.death_cast = in_death_cast_;
  ev.target = target;
  ev.element = element_id;
  ev.row = row;
  ev.hp_before = hp0;
  ev.hp_after = target_unit.hp;
  ev.ko = (alive0 || record_ko0) && !target_unit.in_turn_order() && !target_unit.record_ko;
  ev.ko_owed = ev.ko && death_pending_[static_cast<size_t>(target)];
  ev.revived = !alive0 && target_unit.in_turn_order();
  ev.value = gated ? 0 : rolled_damage >= 0 ? rolled_damage : std::abs(target_unit.hp - hp0);
  ev.gated = gated;
  ev.caster_word = caster_word;
  const bool friendly_mode = mode == 3 || mode == 43 || mode == 4 || mode == 7;
  ev.code = target_unit.hp > hp0 || friendly_mode ? 3 : 0;
  if (code_override >= 0) ev.code = code_override;
  if (boost_cancelled_ >> target & 1u) {
    ev.value = 0;
    ev.code = 2;
  }
  ev.all_targets = cast_all_;
  ev.silent = mode == 50 || mode == 45;
  if (seal_swap) ev.fx_eid = 190 + seal_swap;
  if (mode == 45) ev.evolve_form = element.power();
  if (mode == 39) ev.creature = creature_model_;
  ev.steal_msg = steal_msg;
  ev.steal_word = steal_word;
  if (ev.code == 0 && ev.value > 0 && rolled_damage >= 0 && ct >= 0 && ct < 6 && ce >= 0) ev.affinity = kOpp[static_cast<size_t>(ct)] == ce ? 1 : ct == ce ? -1 : 0;
  ev.ring_repaint = ring_done;
  ev.seq_colour = seq_colour(element_id, caster_side);
  ev.colour_seq = brain_.colour_sequence();
  // After the target loop: Frozen (lo 0x20000000, `kDefeated` here: Ice Blast's status) newly set and the
  // target's HP != 0 -> row 6 'Frozen -- can't move!'; else element record +0x13 != 0 and
  // the mode landed on any target -> that row (opened at the action end for 120 ticks)
  ev.froze = !frozen0 && (target_unit.lo & 0x20000000u);
  if (ev.froze && target_unit.hp != 0) ev.sys_msg = 6;
  else if (element.b(0x13) != 0 && landed) ev.sys_msg = element.b(0x13);
  if (log_.size() > log0) ev.text = log_[log0];
  note_event(ev);
  // The caster's slot is written after the target's (a caster that is its own target keeps the later write). Saints (mode 14) writes
  // heal into it on every target; a steal writes its code into the three party slots instead of the caster's.
  if (mode == 14) write_caster(3);
  if (caster_write >= 0 && (!caster_write_if_marked || caster.result_code == 0xFF)) caster.result_code = caster_write;
  if (mode == 30)
    for (int pc = 0; pc < kPcSlots; ++pc) units_[static_cast<size_t>(pc)].result_code = ev.code;
  for (int unit = 0; unit < kUnits; ++unit) events_.back().result_slots[static_cast<size_t>(unit)] = static_cast<u8>(units_[static_cast<size_t>(unit)].result_code);
  events_.back().result_slots_written = true;
  if (ring_done) ring_repainted_ = true;
  if (push_ring) {
    pay_drain();
    finish_ring(element, ring_colour_of(element_colour(element_id, caster_side)));
  }
}

bool Battle::catch_in_trap(int actor, int element_id, int row, int target) {
  Unit& caster = units_[static_cast<size_t>(actor)];
  // The caster's side: a versus side by its units, else the party by the PC flag.
  const bool party_side = versus_ ? side_of(actor) == 0 : caster.pc;
  int& trap = trap_[party_side ? 1 : 0];
  // A forced fizzle (op 67 type 6) springs the trap whatever it holds: the cast still meets the other side's trap first, then the enemy
  // side's trap is emptied and the trap block hidden.
  const bool forced = std::exchange(trap_fizzle_, false);
  if (element_id >= static_cast<int>(tables_.elements.size())) return false;
  // Only an element with a colour (record byte 5 bits 0xFC) is tested against the trap; a colourless one casts normally and leaves the trap set.
  if ((tables_.elements[static_cast<size_t>(element_id)].colour_bit() & 0xFC) == 0) return false;
  const bool matched = trap != 0 && trap == element_id;
  if (!matched && !forced) return false;
  fizzled_ = true;
  trap_state_ = forced ? 0 : party_side ? 4 : 3;
  if (forced) trap_[1] = 0;
  if (!matched) say(std::format("{} casts {}: the element trap fires, the element is lost", caster.name, tables_.element_name(element_id)));
  else if (party_side || versus_) say(std::format("{} casts {}: caught in the element trap, the element is lost", caster.name, tables_.element_name(element_id)));
  else {
    // The PC side's trap takes the element into the stock.
    rewards_.trapped.push_back(static_cast<u16>(element_id));
    say(std::format("{} casts {}: caught in the element trap, the element is taken", caster.name, tables_.element_name(element_id)));
  }
  ActionEvent ev;
  ev.kind = ActionEvent::Kind::Element;
  ev.actor = actor;
  ev.death_cast = in_death_cast_;
  ev.target = target;
  ev.element = element_id;
  ev.row = row;
  ev.code = 2;
  ev.caught = true;
  // The trap pack lands no hit: no number, no miss text.
  ev.silent = true;
  ev.hp_before = ev.hp_after = units_[static_cast<size_t>(target)].hp;
  ev.text = log_.back();
  note_event(ev);
  if (matched) trap = 0;
  // The caught cast still enters the field ring with its colour.
  ring_repainted_ = false;
  finish_ring(tables_.elements[static_cast<size_t>(element_id)], ring_colour_of(element_colour(element_id, side_of(actor))));
  return true;
}

void Battle::cast_element(int actor, int element_id, int row, int target, u32 targets) {
  const KoRoster knocked_out = knocked_out_roster();
  cast_element_targets(actor, element_id, row, target, targets);
  knock_out_rest(knocked_out);
}

void Battle::cast_element_targets(int actor, int element_id, int row, int target, u32 targets) {
  if (element_id < 0 || element_id >= static_cast<int>(tables_.elements.size())) return;
  const data::ElemRec& element = tables_.elements[static_cast<size_t>(element_id)];
  // The seal swap is judged once, as the cast starts: a caster that one of its targets' passes seals goes on casting the element.
  struct SealSwapScope {
    int& swap;
    ~SealSwapScope() { swap = -1; }
  } const seal_scope{seal_swap_};
  seal_swap_ = seal_swap_colour(actor, element_id);
  thaw_on_action(actor);
  // The caster's result code slot is marked once, before the first target's pass; the passes then write it (do_element).
  if (actor >= 0 && actor < kUnits) units_[static_cast<size_t>(actor)].result_code = 0xFF;
  drain_ = {-1, 0};
  ring_repainted_ = false;
  fizzled_ = false;
  if (element_id == kVaryInnateElement) vary_innate_colour_ = static_cast<u8>(units_[static_cast<size_t>(actor)].innate & 0xFC);
  count_colour_point(actor, element);
  // The creature state is cleared for each cast.
  creature_state_ = 0, creature_model_ = 0, creature_slot_ = 0;
  if (catch_in_trap(actor, element_id, row, target)) return;
  // Element record byte 4 bit 0x10: every unit of the target's side.
  if (!(element.b(4) & 0x10)) {
    // A scripted cast at several units: each of them that is still standing (KO'd for a KO-only element) takes the cast, then the ring
    // takes the colour once.
    if (std::popcount(targets) > 1) {
      int hits = 0;
      for (int i = 0; i < kUnits; ++i) {
        const Unit& unit = units_[static_cast<size_t>(i)];
        if (!(targets >> i & 1u) || !unit.present) continue;
        if (target_spec(element).ko_only || element.mode() == 4 ? !(unit.lo & st::kKO) : !unit.standing()) continue;
        do_element(actor, element_id, row, i, false);
        ++hits;
        if (outcome_ != Outcome::Ongoing) break;
      }
      if (hits > 0) {
        pay_drain();
        finish_ring(element, ring_colour_of(element_colour(element_id, side_of(actor))));
        return;
      }
    }
    do_element(actor, element_id, row, target, true);
    return;
  }
  // 0x10 with both side bits (Seal-All, the colour fields, Saints, Chrono Cross) covers all nine units (mask 0x1FF); otherwise the target's side
  const bool both_sides = target_spec(element).party && target_spec(element).enemies;
  const bool party_side = is_pc_slot(target);
  // The targets are fixed when the cast starts: a kill script revealing a unit during it does not add that unit.
  const u32 reach = cast_mask_;
  int hits = 0;
  cast_all_ = true;
  for (int i = both_sides ? 0 : party_side ? 0 : kPcSlots; i < (both_sides ? kUnits : party_side ? kPcSlots : kUnits); ++i) {
    const Unit& unit = units_[static_cast<size_t>(i)];
    if (!unit.present || (target_spec(element).ko_only || element.mode() == 4 ? !(unit.lo & st::kKO) : !unit.standing())) continue;
    // Enemy-side masks are ANDed with the cast mask (off-stage units).
    if (!is_pc_slot(i) && !(reach >> i & 1u)) continue;
    do_element(actor, element_id, row, i, false);
    ++hits;
    if (outcome_ != Outcome::Ongoing) break;
  }
  cast_all_ = false;
  if (hits == 0) {
    do_element(actor, element_id, row, target, true);
    return;
  }
  pay_drain();
  finish_ring(element, ring_colour_of(element_colour(element_id, side_of(actor))));
}

int Battle::seal_swap_colour(int actor, int element_id) const {
  if (element_id <= 0 || element_id > 0x12D || static_cast<size_t>(element_id) >= tables_.elements.size()) return 0;
  if (!(tables_.elements[static_cast<size_t>(element_id)].b(1) & 1) || !colour_sealed(actor, element_id)) return 0;
  return data::colour_index_of_bit(element_colour(element_id, side_of(actor)) & 0xFC) + 1;
}

void Battle::pay_drain() {
  const auto [unit, value] = drain_;
  drain_ = {-1, 0};
  if (unit < 0) return;
  damage_unit(unit, unit, value, 3);
  say(std::format("  {} drains {} HP", units_[static_cast<size_t>(unit)].name, value));
}

// ------------------------------------------------------------------------------------------------ per-action upkeep
// In a versus battle the other side's characters recover too: an action of one side counts for them as a teammate's. The side whose turn it
// is gets nothing from its own actions.
void Battle::step_after_pc_action(int actor, int steps, bool weapon, u32 excluded) {
  const int recovery_steps = weapon ? steps : 1;
  const bool own_turn = versus_ && side_of(actor) == turn_side_;
  for (int i = 0; i < (versus_ ? kPlayerUnits : kPcSlots); ++i) {
    Unit& unit = units_[static_cast<size_t>(i)];
    if (i == actor || (excluded >> i & 1u) || !unit.in_turn_order() || (own_turn && side_of(i) == side_of(actor))) continue;
    unit.stamina = cap_stamina(unit.stamina + recovery_step(unit.rate, 0, recovery_steps, (unit.lo & st::kFlu) != 0));
  }
  for (int i = kPcSlots; i < kUnits; ++i) {
    Unit& unit = units_[static_cast<size_t>(i)];
    if (unit.in_turn_order() && unit.countdown != 0xFFFF) unit.countdown = std::max(0, unit.countdown - steps);
  }
  lower_pc_countdowns(steps);
}

void Battle::lower_pc_countdowns(int steps) {
  for (int i = 0; i < kPcSlots; ++i) {
    Unit& unit = units_[static_cast<size_t>(i)];
    if (unit.in_turn_order() && unit.countdown != 0xFFFF) unit.countdown = std::max(0, unit.countdown - steps);
  }
}

u32 Battle::post_action(int actor, int poison_step, int timer_steps) {
  ++actions_;
  attach_texts(false);
  if (!player_unit(actor)) return 0;
  u32 poisoned_out = 0;
  // Every unit in the turn order steps, a frozen one included (its Frozen timer thaws it).
  for (int i = 0; i < kUnits; ++i) {
    Unit& unit = units_[static_cast<size_t>(i)];
    if (!unit.in_turn_order()) continue;
    const int hp_before = unit.hp;
    if (unit.lo & st::kPoison) {
      unit.hp -= poison_step;
      // An enemy that lands on exactly 0 is left at 1; below 0 it stays negative and the next hit that lands kills it.
      if (unit.pc && unit.hp <= 0) {
        poison_kill(i);
        if (unit.lo & st::kKO) poisoned_out |= 1u << i;
      } else if (!unit.pc && unit.hp == 0) {
        unit.hp = 1;
      }
    }
    if (unit.in_turn_order() && (unit.hi & st::kHiRegen)) unit.hp = std::min(unit.max_hp, unit.hp + poison_step);
    if (unit.hp != hp_before) note_text(TextEvent::Kind::Tick, i, 0, -1, unit.hp - hp_before);
    for (auto it = unit.timers.begin(); it != unit.timers.end();) {
      it->second -= timer_steps;
      if (it->second <= 0) {
        const int set = it->first / 32, bit = it->first % 32;
        if (set < 2) note_status_texts(TextEvent::Kind::Ended, i, set, (set == 0 ? unit.lo : unit.hi) & (1u << bit));
        (set == 0 ? unit.lo : unit.hi) &= ~(1u << bit);
        if (set == 1 && bit >= 6 && bit <= 11) unit.mod[static_cast<size_t>(bit - 6)] = 100;
        it = unit.timers.erase(it);
      } else {
        ++it;
      }
    }
  }
  if (poisoned_out && !events_.empty() && events_.back().action == action_id_) events_.back().poison_ko |= poisoned_out;
  attach_texts(true);
  return poisoned_out;
}

void Battle::time_advance() {
  apply_cheat_state();
  int step = 255;
  for (int i = kPcSlots; i < kUnits; ++i) {
    const Unit& unit = units_[static_cast<size_t>(i)];
    // Hidden (off-stage) units do not count.
    if (unit.in_turn_order() && unit.countdown > 0 && unit.countdown != 0xFFFF && !brain_.hidden(i)) step = std::min(step, unit.countdown);
  }
  for (int i = 0; i < kUnits; ++i) {
    Unit& unit = units_[static_cast<size_t>(i)];
    if (!unit.in_turn_order()) continue;
    if (unit.countdown != 0xFFFF) unit.countdown = std::max(0, unit.countdown - step);
    if (unit.pc) unit.stamina = cap_stamina(unit.stamina + step * (unit.rate));
  }
}

// ------------------------------------------------------------------------------------------------ scheduler
void Battle::claim_ready_turns() {
  for (int i = kPcSlots; i < kUnits; ++i) {
    Unit& unit = units_[static_cast<size_t>(i)];
    if (!unit.in_turn_order() || unit.countdown != 0) continue;
    unit.countdown = 0xFFFF;
    turn_claimed_[static_cast<size_t>(i)] = true;
  }
}

// One scheduler pass: the nine units in turn from the one after the last that acted. A unit in the turn order (frozen ones included) at
// countdown 0 or with a claimed turn takes its turn, except a PC that is neither confused, frozen nor owed a form change: its countdown
// becomes its AP and the scan goes on.
int Battle::next_ready_unit() {
  for (int k = 0; k < kUnits; ++k) {
    const int slot = (cursor_ + k) % kUnits;
    Unit& unit = units_[static_cast<size_t>(slot)];
    bool& claimed = turn_claimed_[static_cast<size_t>(slot)];
    if (!unit.in_turn_order()) claimed = false;
    if (!unit.in_turn_order() || (unit.countdown != 0 && !claimed)) continue;
    claimed = false;
    if (player_unit(slot) && !(unit.lo & (st::kConfused | st::kDefeated)) && !evo_pending_) {
      unit.countdown = unit.ap;
      continue;
    }
    cursor_ = (slot + 1) % kUnits;
    return slot;
  }
  return -1;
}

std::pair<int, int> Battle::exec_action(int ui, const EnemyAction& act) {
  Unit& unit = units_[static_cast<size_t>(ui)];
  int tgt = act.target;
  if (tgt < 0 || tgt >= kUnits || !units_[static_cast<size_t>(tgt)].present) tgt = 0;
  int poison_step = 1, timer_steps = 1;
  switch (act.kind) {
    case EnemyAction::Kind::Weapon:
      if (!units_[static_cast<size_t>(tgt)].standing()) {
        for (int i = 0; i < kPcSlots; ++i)
          if (units_[static_cast<size_t>(i)].standing()) {
            tgt = i;
            break;
          }
      }
      do_weapon_attack(ui, tgt, std::clamp(act.strength, 0, 2));
      // A PC's scripted weapon entry steps the upkeep as one weak hit whatever its strength; an enemy's steps nothing (post_action).
      poison_step = timer_steps = player_unit(ui) ? 1 : std::clamp(act.strength, 0, 2) + 1;
      break;
    // A PC's scripted element entry steps the upkeep as the menu's element command (7 / 1).
    case EnemyAction::Kind::Element:
      if (player_unit(ui)) poison_step = 7;
      trap_fizzle_ = act.trap_fizzle;
      if (act.element > 0 && act.element < static_cast<int>(tables_.elements.size()))
        cast_element(ui, act.element, std::max(0, tables_.elements[static_cast<size_t>(act.element)].level() - 1), tgt, act.targets);
      trap_fizzle_ = false;
      break;
    case EnemyAction::Kind::None: say(std::format("{} waits", unit.name)); break;
  }
  return {poison_step, timer_steps};
}

void Battle::run_enemy_action(int ui, const EnemyAction& act) {
  Unit& unit = units_[static_cast<size_t>(ui)];
  if (act.kind != EnemyAction::Kind::None) thaw_on_action(ui);
  const auto [poison_step, timer_steps] = exec_action(ui, act);
  end_scripted_action(ui, act);
  // The same countdown reset a script's op 67 type 4 does.
  unit.countdown = unit.ap + rng_.rnd(0, unit.ap >> 2);
  post_action(ui, poison_step, timer_steps);
}

// The end of one executor action of a scripted actor: an enemy's lowers the party countdowns by 3; a PC's (confused, Pip's form element)
// costs it stamina as a weak hit (whatever the entry's strength; floored at 0) or an element command would, and runs step_after_pc_action
// with 1 step.
void Battle::end_scripted_action(int ui, const EnemyAction& action) {
  if (action.kind == EnemyAction::Kind::None) return;
  if (!player_unit(ui)) {
    lower_pc_countdowns(3);
    return;
  }
  Unit& unit = units_[static_cast<size_t>(ui)];
  const bool weapon = action.kind == EnemyAction::Kind::Weapon;
  if (weapon) unit.stamina = std::max(0, unit.stamina - stamina_cost(unit, chain_cost(0, unit)));
  else unit.stamina = cap_stamina(unit.stamina - stamina_cost(unit, kElementCost));
  step_after_pc_action(ui, 1, weapon);
}

// Executes a scripted plan (several queued attacks = one turn). Stops early when the battle ends or the actor dies. Every element entry is its
// own executor action (its own cast presentation, and the field ring takes its colour before the next entry starts); consecutive weapon
// entries stay one action.
bool Battle::run_plan(int ui, const std::vector<EnemyAction>& plan, bool set_countdown) {
  Unit& unit = units_[static_cast<size_t>(ui)];
  int poison_step = 1, timer_steps = 1;
  if (plan.empty()) say(std::format("{} waits", unit.name));
  for (size_t i = 0; i < plan.size(); ++i) {
    const EnemyAction& action = plan[i];
    if (outcome_ == Outcome::Ongoing && action.kind != EnemyAction::Kind::None) thaw_on_action(ui);
    if (outcome_ != Outcome::Ongoing || !unit.alive()) break;
    if (i > 0 && (action.kind == EnemyAction::Kind::Element || plan[i - 1].kind == EnemyAction::Kind::Element)) begin_action();
    cur_script_seq_ = action.seq;
    cur_group_ = action.group;
    std::tie(poison_step, timer_steps) = exec_action(ui, action);
    if (i + 1 == plan.size() || action.kind == EnemyAction::Kind::Element || plan[i + 1].kind == EnemyAction::Kind::Element) end_scripted_action(ui, action);
    cur_script_seq_ = -1;
    cur_group_.fill(0xFF);
    check_end();
  }
  if (set_countdown) unit.countdown = unit.ap + rng_.rnd(0, unit.ap >> 2);
  // A PC turn that queues nothing (a frozen PC, a permanently confused one, a PC passing while a form change is pending) is no action:
  // poison, regen and the status timers do not step.
  if (plan.empty() && player_unit(ui)) ++actions_;
  else post_action(ui, poison_step, timer_steps);
  return true;
}

void Battle::enemy_turn(int ui) {
  begin_action();
  units_[static_cast<size_t>(ui)].countdown = 0xFFFF;
  std::vector<EnemyAction> plan;
  if (brain_.plan_turn(*this, ui, rng_, plan)) {
    run_plan(ui, plan, true);
    return;
  }
  EnemyAction act = brain_.choose(*this, ui, rng_);
  run_enemy_action(ui, act);
}

void Battle::confused_turn(int ui) {
  begin_action();
  Unit& unit = units_[static_cast<size_t>(ui)];
  unit.countdown = unit.ap;
  {
    // The script's slot 2 decides: it attacks only while confusion is in the inflicted word, and an empty plan is a turn without an
    // action that still ends with the countdown reset (A4).
    std::vector<EnemyAction> plan;
    if (brain_.plan_turn(*this, ui, rng_, plan)) {
      say(std::format("{} is confused", unit.name));
      if (plan.empty()) unit.countdown = unit.ap + rng_.rnd(0, unit.ap >> 2);
      else run_plan(ui, plan, true);
      return;
    }
  }
  std::vector<int> cands;
  for (int i = 0; i < kUnits; ++i)
    if (i != ui && units_[static_cast<size_t>(i)].standing()) cands.push_back(i);
  if (cands.empty()) return;
  const int tgt = cands[static_cast<size_t>(rng_.rnd(0, static_cast<int>(cands.size()) - 1))];
  say(std::format("{} is confused", unit.name));
  EnemyAction weak;
  weak.kind = EnemyAction::Kind::Weapon;
  do_weapon_attack(ui, tgt, 0);
  end_scripted_action(ui, weak);
  post_action(ui, 1, 1);
}

// Cheats tab: Max stamina keeps the PCs' stamina full; God mode revives, refills HP and clears the negative statuses of every PC; Battle
// boost keeps every PC's element gauge full (RDE refills the gauge each HUD frame; it touches neither HP nor stamina).
void Battle::apply_cheat_state() {
  if (!cheats_.max_stamina && !cheats_.boost && !cheats_.god_mode) return;
  for (int i = 0; i < kPcSlots; ++i) {
    Unit& unit = units_[static_cast<size_t>(i)];
    if (!unit.present || !unit.pc) continue;
    if (cheats_.boost) unit.gauge = unit.gauge_max;
    // God mode: a KO'd PC is revived, HP full, negative statuses cleared (st::kNegative holds frozen, so a frozen PC is freed too); hits
    // do no damage (god_filter).
    if (cheats_.god_mode) {
      unit.lo &= ~st::kKO;
      unit.record_ko = false;
      unit.hp = unit.max_hp;
      unit.lo &= ~st::kNegative;
      for (auto it = unit.timers.begin(); it != unit.timers.end();)
        it = (it->first < 32 && (st::kNegative >> it->first & 1)) ? unit.timers.erase(it) : std::next(it);
    }
    if (unit.alive() && cheats_.max_stamina) unit.stamina = 70;
  }
}

// Battle boost, after each resolved weapon or element target (hit or miss): every PC that is present and not KO'd loses the negative
// statuses of its inflicted word (the God mode mask; Frozen included, so a freeze never lands); the permanent ones (innate, gear) stay.
void Battle::boost_cure() {
  if (!cheats_.boost) return;
  for (int i = 0; i < kPcSlots; ++i) {
    Unit& unit = units_[static_cast<size_t>(i)];
    if (!unit.present || (unit.lo & st::kKO)) continue;
    const u32 cured = unit.lo & st::kNegative & ~unit.perm_lo;
    unit.lo &= ~cured;
    for (auto it = unit.timers.begin(); it != unit.timers.end();)
      it = (it->first < 32 && (cured >> it->first & 1)) ? unit.timers.erase(it) : std::next(it);
  }
}

// Nothing while script op 81 has switched the test off; a code forced by op 83 (negative = pending) ends the battle first, but not while a
// death plan is running or still queued: the kill script forces its code after its end-turn op, i.e. once the executor has run every cast it
// queued (the Time Devourer's 341 then 526, or 511), whether the killing blow was an element or a weapon hit; then the party test (every PC in
// the alive mask KO'd / defeated -> 1) comes before the enemy test (-> 0), so a mutual KO is a defeat.
void Battle::check_end() {
  apply_cheat_state();
  if (outcome_ != Outcome::Ongoing) return;
  // A versus side is out when none of its characters stands (knocked out or frozen, as the party test reads it).
  if (versus_) {
    const auto out = [&](int side) {
      for (int i = side_first(side); i < side_first(side) + kPcSlots; ++i)
        if (units_[static_cast<size_t>(i)].alive()) return false;
      return true;
    };
    const bool a_out = out(0), b_out = out(1);
    if (a_out && b_out) finish_versus(Outcome::Draw, VersusEnd::Draw);
    else if (a_out || b_out) finish_versus(a_out ? Outcome::Wiped : Outcome::Victory, VersusEnd::Knockout);
    return;
  }
  if (!brain_.end_check_enabled()) return;
  if (const int forced = brain_.forced_result(); forced >= 0 && !in_death_cast_ && death_plans_.empty()) {
    finish(forced == 0 ? Outcome::Victory : forced == 1 ? Outcome::Wiped : forced == 2 ? Outcome::Fled : Outcome::Scripted, forced);
    return;
  }
  if (alive_count(true) == 0) {
    finish(Outcome::Wiped);
    return;
  }
  // An enemy in the alive mask blocks victory when its death is still owed (op 5C: its kill script still owes the death; the mask bit
  // goes with the script's A6) or it is not off-stage (ops 34 / 35 / 5B). The port's mask = the units in the turn order (a frozen enemy
  // stays in it, so an all-frozen enemy side is no victory), plus the KO'd units whose death is still owed (retail keeps them in the mask
  // until A6). The party test reads the status words: a party that is all KO'd or frozen is wiped.
  for (int i = kPcSlots; i < kUnits; ++i) {
    const Unit& unit = units_[static_cast<size_t>(i)];
    if (!unit.present) continue;
    // A KO'd unit is in the mask only until its death script's A6 clears the bit.
    const bool owed = death_pending_[static_cast<size_t>(i)];
    if ((unit.in_turn_order() || owed) && (owed || !brain_.hidden(i))) return;
  }
  finish(Outcome::Victory);
}

void Battle::finish_external_action() {
  knock_out_rest(external_ko_);
  external_ko_ = {};
  run_reactions();
  chain_actor_ = chain_target_ = -1;
  chain_hits_ = 0;
  check_end();
}

void Battle::run_scheduled_turn(int actor) {
  const size_t first_event = events_.size();
  if (!player_unit(actor)) {
    enemy_turn(actor);
  } else if (units_[static_cast<size_t>(actor)].lo & st::kConfused) {
    confused_turn(actor);
  } else {
    // With a pending form element the PC's turn is its script slot 2: Pip (kind 0x2B..0x2D) casts the pending form
    // element on himself (`66 87 67 01 v[A0] self`), any other PC ends its turn (A4).
    begin_action();
    std::vector<EnemyAction> plan;
    brain_.plan_turn(*this, actor, rng_, plan);
    run_plan(actor, plan, true);
  }
  run_reactions();
  end_chain_after(first_event);
}

void Battle::settle() {
  if (versus_) {
    settle_versus();
    return;
  }
  // No menu opens while a form change is pending either, so time runs on until the PCs' countdowns give them their scripted turns.
  const auto nobody_can_act = [&]() {
    for (int i = 0; i < kPcSlots; ++i)
      if (can_act(i)) return false;
    return true;
  };
  // The menu finds no PC to pass to: time runs once, and once more in the first pass below.
  if (outcome_ == Outcome::Ongoing && nobody_can_act()) time_advance();
  for (int guard = 0; guard < kSchedulerPasses && outcome_ == Outcome::Ongoing; ++guard) {
    check_end();
    if (outcome_ != Outcome::Ongoing) return;
    const bool stuck = nobody_can_act();
    // While no PC can act, time runs in every pass, also when a unit is already waiting at 0.
    if (stuck) time_advance();
    const int actor = next_ready_unit();
    if (actor < 0) {
      if (!stuck) return;
      continue;
    }
    run_scheduled_turn(actor);
  }
  if (outcome_ == Outcome::Ongoing) finish(Outcome::Stalled);
}

// Another unit's action ends the chain, except while a PC's weapon turn is open (the action interrupted it): then the chain only ends
// when the action aims at that PC or the PC's stamina is 0.
void Battle::end_chain_after(size_t first_event) {
  const auto others = [&](const ActionEvent& event) { return event.actor != chain_owner_; };
  if (std::none_of(events_.begin() + static_cast<std::ptrdiff_t>(first_event), events_.end(), others)) return;
  if (chain_owner_ >= 0 && units_[static_cast<size_t>(chain_owner_)].stamina != 0 &&
      std::none_of(events_.begin() + static_cast<std::ptrdiff_t>(first_event), events_.end(),
                   [&](const ActionEvent& event) { return event.target == chain_owner_; }))
    return;
  reset_chain();
  chain_owner_ = -1;
}

// ------------------------------------------------------------------------------------------------ command application
void Battle::open_menu(int pc) {
  if (!player_unit(pc)) return;
  Unit& unit = units_[static_cast<size_t>(pc)];
  unit.guard = unit.guard_pose = false;
  active_pc_ = pc;
}

// An Element command opens its element menu before it is judged; a versus battle puts the units back when the command is refused, so a
// refused command leaves no trace for the other game to miss.
bool Battle::apply(const Command& cmd, std::string* why) {
  std::optional<std::array<Unit, kUnits>> menu_before;
  if (cmd.kind == Command::Kind::Element && (!versus_ || can_act(cmd.actor))) {
    if (versus_) menu_before = units_;
    open_element_menu(cmd.actor);
  }
  if (!validate(cmd, why)) {
    if (menu_before) units_ = *menu_before;
    return false;
  }
  if (cmd.kind >= Command::Kind::EndTurn) {
    apply_state_command(cmd);
    return true;
  }
  if (versus_) turn_fresh_ = false, form_owed_ = -1;
  attacked_.clear();
  begin_action();
  Unit& unit = units_[static_cast<size_t>(cmd.actor)];
  // A command comes from the actor's own menu, whose opening ended its guard and made it the active PC.
  unit.guard = unit.guard_pose = false;
  if (player_unit(cmd.actor)) active_pc_ = cmd.actor;
  // The automatic target: the weakest unit the cursor ring could reach (hidden units are never on it). A versus side's enemies are the
  // other side's characters, its party its own.
  const int own_side = versus_ ? side_of(cmd.actor) : 0, foes = 1 - own_side;
  auto pick_enemy = [&]() {
    if (cmd.target >= 0 && side_of(cmd.target) == foes && units_[static_cast<size_t>(cmd.target)].standing() && !brain_.untargetable(cmd.target)) return cmd.target;
    int best = -1;
    for (int i = side_first(foes); i < side_end(foes); ++i)
      if (units_[static_cast<size_t>(i)].standing() && !brain_.untargetable(i) && (best < 0 || units_[static_cast<size_t>(i)].hp < units_[static_cast<size_t>(best)].hp)) best = i;
    return best;
  };

  switch (cmd.kind) {
    case Command::Kind::Attack: {
      int tgt = pick_enemy();
      for (int strength : cmd.chain) {
        if (tgt < 0 || !units_[static_cast<size_t>(tgt)].standing()) tgt = pick_enemy();
        if (tgt < 0) break;
        confirm_actor_ = cmd.actor;
        confirm_target_[static_cast<size_t>(cmd.actor)] = tgt;
        unit.stamina -= stamina_cost(unit, chain_cost(strength, unit));
        do_pc_weapon_hit(cmd.actor, tgt, strength);
        step_after_pc_action(cmd.actor, strength + 1, true);
        post_action(cmd.actor, strength + 1, strength + 1);
        check_end();
        if (outcome_ != Outcome::Ongoing || !unit.alive()) break;
      }
      break;
    }
    case Command::Kind::Element: {
      const ComboTech combo = combo_at(cmd.actor, cmd.cell);
      const int id = combo.element ? combo.element : unit.cells[static_cast<size_t>(cmd.cell)] & 0x3FFF;
      const int row = cmd.cell / data::kGridCols;
      const data::ElemRec& element = tables_.elements[static_cast<size_t>(id)];
      int tgt = cmd.target;
      const TargetSpec ts = target_spec(element);
      if (tgt < 0 || !units_[static_cast<size_t>(tgt)].present) {
        if (ts.self_only) {
          tgt = cmd.actor;
        } else if (ts.party && !ts.enemies) {
          tgt = cmd.actor;
          for (int i = side_first(own_side); i < side_first(own_side) + kPcSlots; ++i)
            if (units_[static_cast<size_t>(i)].standing() &&
                static_cast<s64>(units_[static_cast<size_t>(i)].hp) * units_[static_cast<size_t>(tgt)].max_hp <
                    static_cast<s64>(units_[static_cast<size_t>(tgt)].hp) * units_[static_cast<size_t>(i)].max_hp)
              tgt = i;
        } else {
          tgt = pick_enemy();
        }
      }
      if (tgt < 0) break;
      confirm_actor_ = cmd.actor;
      confirm_target_[static_cast<size_t>(cmd.actor)] = tgt;
      // Cheats: free elements stay usable, and so does a summon with the repeat cheat.
      unit.used[static_cast<size_t>(cmd.cell)] = !cheats_.free_elements && !(cheats_.summon_repeat && (element.b(0) & 0x40));
      // A summon spends one of the stars left.
      if ((element.b(0) & 0x40) && !cheats_.free_elements) stars_left(own_side) = std::max(0, stars_left(own_side) - 1);
      // Consumable: the stack counts down and the cell is marked used only when the last copy goes.
      if ((element.flags0() & 0x10) && !cheats_.free_elements) {
        u8& quantity = unit.qty[static_cast<size_t>(cmd.cell)];
        if (quantity > 1) {
          --quantity;
          unit.used[static_cast<size_t>(cmd.cell)] = false;
        } else {
          quantity = 0;
        }
        if (PartyMember* record = record_of(cmd.actor); record && unit.form < 0) record->qty[static_cast<size_t>(cmd.cell)] = quantity;
      }
      // A double / triple tech: every casting PC gives up its cell, and the casters are the action's caster group (the effect's 'tech' /
      // 'tec1' / 'tec2' clips go to entries 0 / 1 / 2).
      u32 casters = 1u << cmd.actor;
      if (combo.element) {
        std::array<u8, 6> group{0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF};
        for (size_t k = 0; k < combo.units.size(); ++k) {
          if (combo.units[k] < 0) continue;
          casters |= 1u << combo.units[k];
          group[k] = static_cast<u8>(combo.units[k]);
          units_[static_cast<size_t>(combo.units[k])].used[static_cast<size_t>(combo.cells[k])] = !cheats_.free_elements;
        }
        cur_group_ = group;
      }
      cast_element(cmd.actor, id, row, tgt);
      cur_group_.fill(0xFF);
      // The enemy's trap destroys the cell (battle copy and the save record: cell &= 0xC000; nothing reaches the save after a versus battle).
      if (fizzled_) {
        unit.cells[static_cast<size_t>(cmd.cell)] &= 0xC000;
        unit.usable[static_cast<size_t>(cmd.cell)] = false;
        // A creature form's grid is not a save cell.
        if (PartyMember* record = record_of(cmd.actor); record && unit.form < 0) {
          record->cells[static_cast<size_t>(cmd.cell)] &= 0xC000;
          if (!versus_) rewards_.lost_cells.emplace_back(record->char_id, cmd.cell);
        }
      }
      // The Dopplegang cast opens the creature pick (Command::Kind::Form).
      if (versus_ && id == kDopplegangElement && !fizzled_) form_owed_ = cmd.actor;
      if (!combo.element) {
        unit.stamina = cap_stamina(unit.stamina - stamina_cost(unit, kElementCost));
        const int gauge_before = unit.gauge;
        if (!cheats_.free_elements) unit.gauge = std::max(-1, unit.gauge - (row + 1));
        note_gauge(cmd.actor, gauge_before);
      } else {
        // Every casting PC pays the element's stamina. Caster entry k's gauge becomes PARTY SLOT k's gauge minus the caster's own cell
        // level, clamped to -1 .. slot k's top (entries in order, each reading the gauges as the earlier ones left them), so a caster that
        // is not in slot k takes another PC's gauge.
        for (size_t k = 0; k < combo.units.size(); ++k) {
          if (combo.units[k] < 0) continue;
          Unit& caster = units_[static_cast<size_t>(combo.units[k])];
          caster.stamina = cap_stamina(caster.stamina - stamina_cost(caster, kElementCost));
          if (cheats_.free_elements) continue;
          const Unit& slot_unit = units_[static_cast<size_t>(side_first(own_side)) + k];
          const int gauge_before = caster.gauge;
          caster.gauge = std::max(-1, std::min(slot_unit.gauge - (combo.cells[k] / data::kGridCols + 1), slot_unit.gauge_max));
          note_gauge(combo.units[k], gauge_before);
        }
      }
      step_after_pc_action(cmd.actor, 1, false, casters | (player_unit(tgt) ? 1u << tgt : 0u));
      post_action(cmd.actor, 7, 1);
      break;
    }
    case Command::Kind::Defend: {
      const int stamina_before = unit.stamina;
      unit.stamina = std::min(70, unit.stamina + 10);
      note_stamina(cmd.actor, stamina_before);
      unit.guard = true;
      // A versus Defend ends the character's actions for this turn.
      if (versus_) done_[static_cast<size_t>(cmd.actor)] = true;
      say(std::format("{} defends", unit.name));
      {
        ActionEvent ev;
        ev.kind = ActionEvent::Kind::Defend;
        ev.actor = cmd.actor;
        ev.text = log_.back();
        note_event(ev);
      }
      step_after_pc_action(cmd.actor, 1, false);
      // The block pose goes with the guard unless the poison step knocked out a party member (the defender keeps the guard and its halved
      // damage, and stands in its idle stance).
      unit.guard_pose = post_action(cmd.actor, 1, 1) == 0 && unit.guard;
      // When no PC could take the menu now, a guarding one counted as unable, time runs one step before the menu passes on. A versus turn
      // is passed by its side, not by the menu, so no time runs there.
      {
        const auto free_menu = [](const Unit& pc_unit) { return pc_unit.can_open_menu() && !pc_unit.guard; };
        if (!versus_ && outcome_ == Outcome::Ongoing && std::none_of(units_.begin(), units_.begin() + kPcSlots, free_menu)) time_advance();
      }
      break;
    }
    case Command::Kind::Run:
      say(std::format("{} flees", unit.name));
      {
        ActionEvent ev;
        ev.kind = ActionEvent::Kind::Run;
        ev.actor = cmd.actor;
        ev.text = log_.back();
        // Running away with pilfered loot drops it: the loot is gone and the system window shows row 5 ('Dropped the stolen goods!').
        if (!rewards_.stolen.empty()) {
          rewards_.stolen.clear();
          rewards_.stolen_loot.clear();
          ev.sys_msg = 5;
        }
        note_event(ev);
      }
      // A versus Run is the commanding side's surrender.
      if (versus_) finish_versus(own_side == 0 ? Outcome::Wiped : Outcome::Victory, VersusEnd::Surrender);
      else finish(Outcome::Fled);
      break;
    case Command::Kind::Swap: {
      // The leaving character's record takes its HP, persistent statuses and consumables (qty is kept in step with every use) and its battle
      // state waits on the bench; the newcomer comes back with the state it left with, or fresh from its record, at 0 stamina.
      const size_t slot = static_cast<size_t>(cmd.actor);
      const auto in = std::find_if(bench_.begin(), bench_.end(), [&](const PartyMember& member) { return member.char_id == cmd.swap_in; });
      PartyMember& leaving = party_[slot];
      leaving.hp = std::min(unit.hp, leaving.stat[0]);
      leaving.lo_persist = unit.lo & st::kPersist;
      benched_units_[leaving.char_id] = unit;
      swapped_out_.push_back(leaving.char_id);
      const Unit before = unit;
      std::swap(leaving, *in);
      std::erase(swapped_out_, party_[slot].char_id);
      if (const auto kept = benched_units_.find(party_[slot].char_id); kept != benched_units_.end()) {
        unit = kept->second;
        benched_units_.erase(kept);
      } else {
        if (scene_ == data::kUnnamedKidScene && party_[slot].char_id == data::kKid && !opt_.unnamed_kid_label.empty()) party_[slot].name = opt_.unnamed_kid_label;
        init_pc(cmd.actor, party_[slot]);
      }
      unit.stamina = 0;
      unit.guard = unit.guard_pose = false;
      unit.countdown = before.countdown;
      unit.home_facing = before.home_facing;
      refresh_seal_flags(cmd.actor);
      confirm_target_[slot] = -1;
      if (confirm_actor_ == cmd.actor) confirm_actor_ = -1;
      colour_row_ = holds_chrono_cross(party_);
      ++swaps_;
      say(std::format("{} swaps out for {}", before.name, unit.name));
      ActionEvent ev;
      ev.kind = ActionEvent::Kind::Swap;
      ev.actor = cmd.actor;
      ev.swap_out = before.src_id;
      ev.swap_in = unit.src_id;
      ev.text = log_.back();
      note_event(ev);
      step_after_pc_action(cmd.actor, 1, false);
      post_action(cmd.actor, 1, 1);
      break;
    }
    default: break;
  }
  // The chain bonus survives between single-strength commands of the same PC / target (the menu applies each attack at
  // once); anything else the PC does ends the chain. While the attacking PC can go on, its turn stays open, so the counter-attacks
  // and enemy turns in between end the chain only on the terms of end_chain_after.
  if (cmd.kind != Command::Kind::Attack) reset_chain();
  chain_owner_ = cmd.kind == Command::Kind::Attack ? cmd.actor : -1;
  const size_t first_event = events_.size();
  run_reactions();
  end_chain_after(first_event);
  if (!can_act(cmd.actor)) chain_owner_ = -1;
  if (outcome_ == Outcome::Ongoing) settle();
  return true;
}

// ------------------------------------------------------------------------------------------------ end of battle
void Battle::finish(Outcome outcome, int code) {
  if (outcome_ != Outcome::Ongoing) return;
  outcome_ = outcome;
  result_code_ = code >= 0 ? code : static_cast<int>(outcome);
  // A monster-party fight pays nothing and leaves the party records as they were; so does a versus battle.
  if (outcome == Outcome::Victory && !monster_party_ && !versus_) compute_rewards();
  for (size_t i = 0; i < party_.size() && !monster_party_ && !versus_; ++i) {
    const Unit unit = exit_unit(static_cast<int>(i));
    PartyMember& member = party_[i];
    member.hp = std::min(unit.hp, member.stat[0]);
    if (member.hp <= 0) member.hp = 1;
    member.lo_persist = unit.lo & st::kPersist;
  }
  say(std::format("battle over: {} (code {})",
                  outcome == Outcome::Victory ? "victory" : outcome == Outcome::Wiped ? "party wiped" : outcome == Outcome::Fled ? "fled" : outcome == Outcome::Scripted ? "scripted" : outcome == Outcome::Draw ? "draw" : "stalled",
                  result_code_));
}

void Battle::compute_rewards() {
  int gold = 0;
  for (int i = kPcSlots; i < kUnits; ++i) {
    const Unit& unit = units_[static_cast<size_t>(i)];
    if (!unit.present) continue;
    // The battle end pays gold and rolls the drop for the slots in the defeated mask only - the units that died (the kill script's A6)
    // and the ones a script marked with op 8C. A forced victory (op 83 result 0) with a boxer still standing pays for the holder alone;
    // the standing one gives nothing.
    if (unit.alive() && !brain_.defeated(i)) continue;
    gold += unit.gold;
    // Script op 7C: no drop rolls.
    if (brain_.no_drops()) continue;
    // An enemy a summon killed skips the roll and gives that colour's shiny material; boss fights keep the roll.
    const auto summon_kill = std::find_if(summon_kills_.begin(), summon_kills_.end(), [&](u16 mask) { return (mask >> i) & 1; });
    if (!boss_ && summon_kill != summon_kills_.end()) {
      rewards_.drops.push_back(kShinyMaterial[static_cast<size_t>(summon_kill - summon_kills_.begin())]);
      continue;
    }
    int slot = drop_roll(rng_, unit.drop_base, cheats_.rare_loot);
    const size_t drop_index = static_cast<size_t>(unit.drop_row & 0x3FFF);
    // Cheats: the rare-loot multiplier's top step - the rare drop (row slot 1), else the common one (slot 0).
    const std::vector<data::DropRow>& drops = drop_table();
    if (rare_loot_always() && drop_index < drops.size()) slot = drops[drop_index].slot[1] ? 1 : 0;
    if (slot >= 0 && drop_index < drops.size()) {
      const u16 drop = drops[drop_index].slot[static_cast<size_t>(slot)];
      if (drop) {
        rewards_.drops.push_back(drop);
        rewards_.drop_loot.push_back({unit.src_id, slot});
      }
    }
  }
  bool gold_gear = opt_.gold_bonus;
  for (const Unit& pu : units_)
    if (pu.present && pu.pc && (pu.eq.gear_flags & data::gearflag::kGold)) gold_gear = true;
  rewards_.gold = gold_reward(gold, gold_gear, cheats_.gold_percent);

  // Growth: a normal fight grows the party members that are not knocked out (a frozen one grows), a boss fight is the star-up of the party and the bench.
  if (growth_.star >= 99 || growth_.star >= static_cast<int>(tables_.star_rows.size())) return;
  const auto& row = tables_.star_rows[static_cast<size_t>(growth_.star)];
  const StarRow sr{row[0], row[1], row[2] | (row[3] << 8)};
  const int cap = progress_cap(sr);
  // Cheats: max growth also raises each grown member to what a typical record holds after the star-ups of the star it ends on (the
  // mean of many star-up histories, from the character's own generator so the battle's rolls are untouched), which makes up star-ups
  // the record missed; the raise counts as part of the fight's gain.
  constexpr int kGrowthHistories = 256;
  // In a normal fight the star's start is the snapshot, which moves with the raise so the star's minor growth still comes on top; after a
  // star-up the new star starts at the stats.
  auto top_up = [&](PartyMember& member, std::array<int, 7>& gains, bool from_snapshot) {
    if (!cheats_.instant_growth) return;
    GameRng history_rng(0x5EED1000u + static_cast<u32>(member.char_id) * 977u);
    const std::array<int, 7> best = typical_star_growth(member.base, member.lv99, growth_.star, history_rng, kGrowthHistories);
    for (size_t k = 0; k < 7; ++k) {
      const int start = from_snapshot ? member.snap[k] : member.stat[k];
      if (best[k] <= start) continue;
      const int top = k == 0 ? stat_hp_cap(member.lv99[k]) : member.lv99[k];
      const int raised = std::max(member.stat[k], std::min(top, member.stat[k] + best[k] - start));
      gains[k] += raised - member.stat[k];
      member.stat[k] = raised;
      if (from_snapshot) member.snap[k] = best[k];
    }
  };
  if (!boss_) {
    // Cheats: instant growth fills the progress and takes every stat all the way to its minor-growth target.
    growth_.progress = cheats_.instant_growth ? cap : std::min(growth_.progress + sr.step, cap);
    auto grow = [&](PartyMember& member, std::array<int, 7>& gains) {
      gains = {};
      top_up(member, gains, true);
      for (size_t k = 0; k < 7; ++k) {
        int gain = cheats_.instant_growth && cap > 0 ? full_minor_growth(member.snap[k], member.pending[k], member.stat[k], sr.pending_tenths)
                                                     : minor_growth(member.snap[k], member.pending[k], member.stat[k], sr.pending_tenths, growth_.progress, cap);
        gain = limit_gain(gain, member.stat[k], member.lv99[k]);
        member.stat[k] += gain;
        gains[k] += gain;
      }
      member.stat[0] = stat_hp_cap(member.stat[0]);
    };
    // Cheats: shared growth also grows the knocked-out members and every character outside the party.
    for (size_t i = 0; i < party_.size(); ++i)
      if (units_[i].conscious() || cheats_.shared_growth) grow(party_[i], rewards_.gains[i]);
    if (cheats_.shared_growth) {
      rewards_.bench_gains.assign(bench_.size(), {});
      for (size_t i = 0; i < bench_.size(); ++i) grow(bench_[i], rewards_.bench_gains[i]);
    }
  } else {
    rewards_.star_up = true;
    for (size_t i = 0; i < party_.size(); ++i) {
      if (!units_[i].conscious() && !cheats_.shared_growth) continue;
      PartyMember& member = party_[i];
      for (size_t k = 0; k < 7; ++k) {
        const int gain = limit_gain(member.pending[k], member.stat[k], member.lv99[k]);
        member.stat[k] += gain;
        rewards_.gains[i][k] = gain;
      }
      member.stat[0] = stat_hp_cap(member.stat[0]);
    }
    growth_.progress = 0;
    ++growth_.star;
    ++growth_.counter;
    for (size_t i = 0; i < party_.size(); ++i)
      if (units_[i].conscious() || cheats_.shared_growth) top_up(party_[i], rewards_.gains[i], false);
    rewards_.bench_gains.assign(bench_.size(), {});
    // The star-up that reaches 99 ends there: no bench fold, no new snapshot or pending roll, no unlocks.
    if (growth_.star >= 99) return;
    // Characters outside the party get their old pending deltas first.
    for (size_t i = 0; i < bench_.size(); ++i) {
      PartyMember& member = bench_[i];
      for (size_t k = 0; k < 7; ++k) {
        const int gain = std::min(member.pending[k], std::max(0, member.lv99[k] - member.stat[k]));
        member.stat[k] += gain;
        rewards_.bench_gains[i][k] = gain;
      }
      member.stat[0] = stat_hp_cap(member.stat[0]);
    }
    // Next pending deltas for all characters, in char id order (party members that were KO'd also get them).
    std::vector<PartyMember*> all;
    for (auto& member : party_) all.push_back(&member);
    for (auto& member : bench_) all.push_back(&member);
    std::stable_sort(all.begin(), all.end(), [](const PartyMember* lhs, const PartyMember* rhs) { return lhs->char_id < rhs->char_id; });
    for (PartyMember* member_ptr : all) {
      PartyMember& member = *member_ptr;
      member.snap = member.stat;
      member.pending[0] = next_pending_hp(rng_, member.stat[0], member.lv99[0], growth_.star);
      for (size_t k = 1; k < 7; ++k) member.pending[k] = next_pending_stat(rng_, member.stat[k], member.lv99[k], growth_.star);
      member.unlocked.fill(false);
      for (int cell = 0; cell < data::kGridCells; ++cell)
        if (cell / data::kGridCols <= 1 && (member.cells[static_cast<size_t>(cell)] & 0x3FFF) != 0) member.unlocked[static_cast<size_t>(cell)] = true;
      unlock_grid(member, tables_, growth_.star);
    }
  }
}

// ------------------------------------------------------------------------------------------------ AI
EnemyAction RandomBrain::choose(const Battle& battle, int ui, Rng& rng) {
  const Unit& unit = battle.unit(ui);
  EnemyAction action;
  std::vector<int> targets;
  for (int i = 0; i < kPcSlots; ++i)
    if (battle.unit(i).standing()) targets.push_back(i);
  if (targets.empty()) {
    action.kind = EnemyAction::Kind::None;
    return action;
  }
  action.target = targets[static_cast<size_t>(rng.rnd(0, static_cast<int>(targets.size()) - 1))];

  // Damage elements the enemy owns.
  std::vector<int> elems;
  for (size_t cell = 0; cell < data::kGridCells; ++cell) {
    if (!unit.usable[cell] || (unit.cells[cell] & 0x8000)) continue;
    const int id = unit.cells[cell] & 0x3FFF;
    if (battle.tables().elements[static_cast<size_t>(id)].mode() == 0) elems.push_back(id);
  }
  if (!elems.empty() && rng.rnd(0, 99) < 40) {
    action.kind = EnemyAction::Kind::Element;
    action.element = elems[static_cast<size_t>(rng.rnd(0, static_cast<int>(elems.size()) - 1))];
    return action;
  }
  const int roll = rng.rnd(0, 99);
  action.kind = EnemyAction::Kind::Weapon;
  action.strength = roll < 60 ? 0 : roll < 90 ? 1 : 2;
  return action;
}

Command auto_command(const Battle& battle, int pc) {
  const Unit& unit = battle.unit(pc);
  Command command;
  command.actor = pc;
  const auto& elements = battle.tables().elements;

  // heal the most hurt ally below 40%
  int hurt = -1;
  for (int i = 0; i < kPcSlots; ++i) {
    const Unit& ally = battle.unit(i);
    if (ally.alive() && ally.hp * 100 < ally.max_hp * 40 && (hurt < 0 || ally.hp * battle.unit(hurt).max_hp < battle.unit(hurt).hp * ally.max_hp)) hurt = i;
  }
  int best_heal = -1, best_dmg = -1, best_pow = -1;
  for (int cell = 0; cell < data::kGridCells; ++cell) {
    if (!battle.element_usable(pc, cell) || (unit.cells[static_cast<size_t>(cell)] & 0x8000)) continue;
    const auto& element = elements[unit.cells[static_cast<size_t>(cell)] & 0x3FFF];
    if ((element.mode() == 3 || element.mode() == 43) && best_heal < 0) best_heal = cell;
    if (element.mode() == 0 && element.power() > best_pow) best_pow = element.power(), best_dmg = cell;
  }
  if (hurt >= 0 && best_heal >= 0) {
    command.kind = Command::Kind::Element;
    command.cell = best_heal;
    command.target = hurt;
    return command;
  }
  if (best_dmg >= 0) {
    command.kind = Command::Kind::Element;
    command.cell = best_dmg;
    return command;
  }
  int budget = unit.stamina;
  command.kind = Command::Kind::Attack;
  for (int i = 0; i < kMaxChain; ++i) {
    int strength = std::min(i, 2);
    while (strength >= 0 && battle.chain_cost(strength, unit) > budget) --strength;
    if (strength < 0) break;
    budget -= battle.chain_cost(strength, unit);
    command.chain.push_back(strength);
  }
  if (command.chain.empty()) command.kind = Command::Kind::Defend;
  return command;
}

}  // namespace oc::battle
