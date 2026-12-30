#pragma once
// Bridges between the in-memory ui::GameState (the single source of truth: save::SaveSlot + helpers) and the battle core:
// builds battle::PartyMember from it and writes a finished battle back (the after-battle state).
//
// Layout notes: the party's saved record gives max HP / stats (SaveChar), current HP (cur_hp), gear, the
// element grid (GameState::cell_element) and the unlocked-level masks. The growth snapshot / pending deltas live in the record
// fields rec+BC/BE (HP) and rec+C0..CB (ATK, HIT, DEF, EVD, MAG, MDEF: snapshot, pending). Stars: head 0x5A4 (star) / 0x5A5
// (counter). The growth progress counter is head 0x598 (SaveSlot::growth_progress): battle_setup takes it,
// apply_battle_result returns the new value, and the host stores it back; a new game starts at 0.
#include <array>
#include <span>
#include <string>
#include <string_view>
#include <vector>

#include "battle/battle.h"
#include "data/char_name.h"
#include "net/presence.h"
#include "ui/menu/game_state.h"

namespace oc::game {

// Star (0..99) the save is at.
int session_star(const ui::GameState& gs);

// PartyMember for character `char_id` from the saved state. `names` (optional) gives the typed names and the language of the member's
// names; without it the member has the English default names.
// A record whose growth snapshot was never written (new game) gets snapshot = stats and a deterministic first pending roll.
battle::PartyMember party_member_from_state(const data::GameTables& tables, const ui::GameState& gs, int char_id,
                                            const data::CharNames* names = nullptr);

// The party card a multiplayer challenge carries, for the party `party_ids` (leader first, at most 3): per member the name the menus show
// and the Status screen's max HP, ATK, DEF, MAG and MDEF (record plus gear, GameState::stats, at most 999), and how many open grid cells
// hold an element (ids 1..0x7F; techs do not count). Members are left out when the state has no menu rules.
net::PartyCard party_card(const ui::GameState& gs, const std::vector<int>& party_ids, const data::CharNames& names);

// One side of a versus battle from the saved state: the party `party_ids` (leader first, at most 3) as party_member_from_state builds them,
// the summon stars left as a battle would start them, and the Dopplegang pool `dopple`.
battle::VersusSide versus_side(const data::GameTables& tables, const ui::GameState& gs, const std::vector<int>& party_ids,
                               const std::array<u16, 16>& dopple, const data::CharNames* names = nullptr);

// The Lynx duel's names (battle::BattleOptions::duel_names).
std::vector<std::string> duel_names(const ui::GameState& gs, const data::CharNames& names);

struct BattleSummary {
  int gold = 0;
  int items = 0, elements = 0;
  bool star_up = false;
};

// What the battle core needs besides the party: NG+ flag (head 0x42 bit 1), the growth state (star, progress, counter) and the bench
// (every filled character record outside the party, recruited or not, for the star-up).
struct BattleSetup {
  bool ng_plus = false;
  battle::GrowthState growth;
  std::vector<battle::PartyMember> bench;
};
BattleSetup battle_setup(const data::GameTables& tables, const ui::GameState& gs, const std::vector<int>& party_ids, int progress,
                         const data::CharNames* names = nullptr);

// Writes a finished Battle back into the state: HP (min(HP, max), at least 1), persistent status bits (poison, burn, sprain,
// flu), stats / snapshots / pending deltas from the growth, gold (cap 9,999,999), dropped items and elements, the star
// counters and (after a boss) the new grid unlocks. Stamina is not carried (every battle starts at 7.0).
// Rewards only on Outcome::Victory; HP / status / growth state are written for every outcome, also for the characters that fought and
// were swapped out (party swap). The saved party itself is not changed (keep_swapped_lineup).
// `progress` (optional) receives the growth progress counter after the battle.
BattleSummary apply_battle_result(ui::GameState& gs, const data::GameTables& tables, const battle::Battle& finished_battle, int* progress = nullptr);

// Healing consumable: menu_pg usable and healing, a consumable stack, heal tier below 3.
bool healing_consumable(const ui::GameState& gs, int id);
// Before the results heal menu: each party member's equipped healing consumables move into the element stock. The stack stays on the grid at 0 copies.
// A bench member keeps theirs. Copies the stock cannot take stay equipped.
void move_party_healing_consumables_to_stock(ui::GameState& gs, battle::Battle& fight);
// Healing consumables in stock, in stock-slot order. Each entry is element id and copies.
std::vector<std::pair<int, int>> results_healing_stock(const ui::GameState& gs);

// The last step of a fight, after the results screen has written its HP: when Pip's record form differs from `form_before` (his form
// when the fight began) and both are forms 0x2B..0x30, a 99-star game gives him the new form's Lv 99 stats and its full grid
// (newgame::pip_form_stats / pip_form_unlocks).
void settle_pip_form(ui::GameState& gs, const data::GameTables& tables, int form_before);

// Party swap's "keep lineup" setting: the saved party becomes the lineup the battle ended with, then every locked character (party lock
// bitmap, FE 5D) that ended on the bench goes back to the slot it held in the saved party, and `stand_in` (the Relief Charm's member that
// took Serge's slots, -1 = none) is written as Serge unless Serge himself came in (Serge takes back his saved slot when the stand-in swapped out). With `reserve_size` slots (the Reserve setting), each
// member who left the party takes the reserve slot of one who came in (slot order, then empty slots). True when the saved party changed.
bool keep_swapped_lineup(ui::GameState& gs, const battle::Battle& finished_battle, int stand_in, int reserve_size = 0);

// A lost battle ends the game: the party was wiped (Outcome::Wiped, which a script's forced code 1 gives too) in a battle whose flags
// lack 2 (losable). Every other ending, a losable wipe included, hands its result code back to the field script.
bool wipe_ends_game(battle::Outcome outcome, int battle_flags);

// What a retried battle (Quality of life's Retry lost battles) starts from again: the whole saved state as the battle began (party and bench
// records, inventory, element stock, element grids, gold, star and battle counters of the head) and the field VM's global variables
// (the Dopplegang pool, the saved battle variables 0x3D0..0x3DE and every other variable a battle's return writes).
struct BattleSnapshot {
  save::SaveSlot slot;
  std::vector<u16> vars;
};
BattleSnapshot take_battle_snapshot(const ui::GameState& gs, std::span<const u16> vars);
// Puts the snapshot back; `vars` gets as many variables as both hold.
void restore_battle_snapshot(const BattleSnapshot& snapshot, ui::GameState& gs, std::span<u16> vars);

std::string utf8_from_u32(std::u32string_view text);

}  // namespace oc::game
