// FieldWorld: the party, roster, items, money, character stats and models, and the save-state capture / restore.
#include "game/field_world.h"

#include <algorithm>
#include <cmath>
#include <cstdlib>
#include <cstring>
#include <format>
#include <functional>

#include "core/features.h"
#include "core/log.h"
#include "data/char_name.h"
#include "data/table_rows.h"
#include "game/field_world_internal.h"
#include "game/new_game_plus.h"

namespace oc::game {

using namespace field_internal;

int FieldWorld::party_entity(int slot) { return slot >= 0 && slot < 3 ? party_ent_[static_cast<size_t>(slot)] : -1; }

int FieldWorld::character_entity(int char_id) {
  for (int slot = 0; slot < 3; ++slot)
    if (slot < static_cast<int>(party_chars_.size()) && party_chars_[static_cast<size_t>(slot)] == char_id) return party_ent_[static_cast<size_t>(slot)];
  return -1;
}

int FieldWorld::party_slot_of_entity(int ent) {
  for (int slot = 0; slot < 3; ++slot)
    if (party_ent_[static_cast<size_t>(slot)] == ent && ent >= 0) return slot;
  return -1;
}

void FieldWorld::bind_party_entity(int slot) {
  const int ent = party_ent_[static_cast<size_t>(slot)];
  if (ent < 0) return;
  Ent& ent_state = ents_[static_cast<size_t>(ent)];
  script::Entity& ve = vm_.entity(ent);
  // An empty party slot: the entity stays out of play.
  if (slot >= static_cast<int>(party_chars_.size())) {
    ent_state.char_id = -1;
    ent_state.actor.set_model(nullptr);
    ve.flags38 |= script::flag38::kInactive;
    ent_state.slot_inactive = true;
    return;
  }
  // The slot was emptied by an earlier bind (7D) and has an occupant again (7B / 7C, or the others moved up).
  if (ent_state.slot_inactive) {
    ve.flags38 &= ~script::flag38::kInactive;
    ent_state.slot_inactive = false;
  }
  ent_state.char_id = party_chars_[static_cast<size_t>(slot)];
  ent_state.char_model = model_byte(ent_state.char_id);
  if (auto model = named_character_model(ent_state.char_id)) ent_state.actor.set_model(model);
  else if (auto byte_model = character_model(ent_state.char_model)) ent_state.actor.set_model(byte_model);
  // In another body: the character's own model is made ready for the switch back (a game character's own model byte is its id).
  if (ent_state.char_id < save::kNumChars && ent_state.char_model != ent_state.char_id) prefetch_character_model(ent_state.char_id);
  // A 3D object, not solid; bit 22 marks the player class that attr 4 / 5 walls block.
  ve.flags38 = (ve.flags38 & ~script::flag38::kNo3dObject) | 0x400000;
}

void FieldWorld::rebind_party() {
  for (int slot = 0; slot < 3; ++slot) bind_party_entity(slot);
}

void FieldWorld::setup_pc(int ent, int char_id, int) {
  if (ent < 0 || ent >= static_cast<int>(ents_.size())) return;
  // SETUP_PC: slot = first party slot holding the referenced character (resolved by the VM), so `0E FD` binds the leader and `0E FF` the third member
  // (opn_a01i / dem_01: entity 1 = FD runs the leader's SET_CONTROLLED_ENTITY THIS).
  int slot = -1;
  if (char_id >= 0)
    for (size_t party_slot = 0; party_slot < party_chars_.size() && slot < 0; ++party_slot)
      if (party_chars_[party_slot] == char_id) slot = static_cast<int>(party_slot);
  Ent& ent_state = ents_[static_cast<size_t>(ent)];
  ent_state.pc_slot = slot;
  if (slot < 0) {
    // That character is not in the party: inactive and hidden.
    vm_.entity(ent).flags38 |= script::flag38::kInactive | 0x20u;
    return;
  }
  party_ent_[static_cast<size_t>(slot)] = ent;
  bind_party_entity(slot);
  if (slot < static_cast<int>(party_chars_.size()) && !ent_state.placed) place_party_spawn(slot);
}

void FieldWorld::place_on_controlled(int ent) {
  const int lead = player_entity();
  if (ent < 0 || ent >= static_cast<int>(ents_.size()) || lead < 0 || lead == ent || !ents_[static_cast<size_t>(lead)].placed) return;
  const Actor& lead_actor = ents_[static_cast<size_t>(lead)].actor;
  Ent& ent_state = ents_[static_cast<size_t>(ent)];
  ent_state.actor.place(view_.walk(), lead_actor.triangle(), lead_actor.current().x, lead_actor.current().z, lead_actor.facing());
  ent_state.actor.set_height(lead_actor.current().y, true);
  ent_state.placed = true;
}

// The V spot of each follower (party_v_spot with the controlled entity's heading), at the controlled entity's height, without a
// walk-mesh test: the member keeps the walk triangle it had, with that tile's flags (terrain push, light zone), until it next
// moves; then both follower trails restart where the party now stands, as FE 66 does.
void FieldWorld::place_followers() {
  const int lead = player_entity();
  if (lead < 0 || !ents_[static_cast<size_t>(lead)].placed) return;
  const Actor& lead_actor = ents_[static_cast<size_t>(lead)].actor;
  const ActorPose lp = lead_actor.current();
  const int facing = lead_actor.facing();
  for (int slot = 1; slot < 3; ++slot) {
    const int ent = party_ent_[static_cast<size_t>(slot)];
    if (ent < 0 || ent == lead || slot >= static_cast<int>(party_chars_.size())) continue;
    float x = 0, z = 0;
    party_v_spot(slot, lp.x, lp.z, (facing - 0x800) & 0xFFF, x, z);
    Ent& ent_state = ents_[static_cast<size_t>(ent)];
    const int own_tri = ent_state.actor.triangle();
    ent_state.actor.place(view_.walk(), own_tri >= 0 ? own_tri : view_.walk().find_triangle(x, z, lp.y), x, z, facing);
    ent_state.actor.set_height(lp.y, true);
    ent_state.placed = true;
  }
  trail_fill(0, trail_entry_of(lead_actor));
  if (party_ent_[1] >= 0) trail_fill(1, trail_entry_of(ents_[static_cast<size_t>(party_ent_[1])].actor));
}

void FieldWorld::setup_npc(int ent, int model) {
  if (ent < 0 || ent >= static_cast<int>(ents_.size())) return;
  Ent& ent_state = ents_[static_cast<size_t>(ent)];
  ent_state.model = model;
  if (auto handle = room_model(model)) {
    ent_state.actor.set_model(handle);
    if (!ent_state.actor.has_anim_seq()) ent_state.actor.stand_on_clip_zero();
  }
  // SETUP_NPC and D1: solid; bit 21 marks the NPC class that attr 3 / 5 walls block.
  vm_.entity(ent).flags38 = (vm_.entity(ent).flags38 & ~0x4000u) | 0x200100;
}

// D1: the model is room model `model` (the room's own model list, the one 0F uses too); D1 also re-places the entity on floor
// level 0 and gives it the next ordinal of the room's D1 counter (zeroed at room init), its bit in the defeated-monster mask
// (the VM sets the flags).
int FieldWorld::load_model(int ent, int model) {
  setup_npc(ent, model);
  if (ent >= 0 && ent < static_cast<int>(ents_.size())) {
    Ent& ent_state = ents_[static_cast<size_t>(ent)];
    const ActorPose& pose = ent_state.actor.current();
    if (const WalkMesh& walk = view_.walk(); !walk.empty()) {
      const int tri = walk.find_triangle_level(pose.x, pose.z, 0);
      if (tri >= 0) ent_state.actor.set_height(walk.height(tri, pose.x, pose.z), !ent_state.placed);
    }
  }
  return d1_counter_++;
}

// FE D0: room model `model` comes from elsewhere until the room changes; a source that names no model gives it back to the room. A
// character's model byte decides the body when an entity puts the model on (a D9 disguise shows). The files are read ahead now.
void FieldWorld::set_model_source(int model, int kind, int id, int sub) {
  if (model < 0 || model > 0xFF) return;
  // A room's model: the script's room id is in its room owner's namespace (a mod room becomes its internal id).
  if (kind == ModelSource::kRoomModel) id = script_room(id);
  const ModelSource source{kind, id, sub};
  bool known = false;
  switch (kind) {
    case ModelSource::kCharacter: known = gs_->slot.is_character(id); break;
    case ModelSource::kFieldModel: known = id >= 0 && id <= 0xFF && !model_stem(id).empty(); break;
    case ModelSource::kRoomModel:
    case ModelSource::kBattleModel:
    case ModelSource::kCharacterBattle: known = !source_key(source).empty(); break;
    default: break;
  }
  if (!known) {
    model_sources_.erase(model);
    return;
  }
  model_sources_[model] = source;
  if (kind == ModelSource::kCharacter) prefetch_character_model(model_byte(id));
  else if (kind == ModelSource::kFieldModel) prefetch_character_model(id);
  else if (kind != ModelSource::kRoomModel || room_stem_for_id(id) != view_.room_name()) prefetch_sourced_model(source_key(source));
}


void FieldWorld::formation(u16 key, std::span<const s32> args) {
  // 84: one (x, z) per slot (+ facings); DF: the leader's (x, z) and engine heading, slots 1 and 2 in the party V around it. The members
  // walk there (straight steps at their own speed) and op 85 / 86 wait for all three.
  float tx[3] = {0, 0, 0}, tz[3] = {0, 0, 0};
  if (key == 0xDF && args.size() >= 3) {
    tx[0] = static_cast<float>(args[0]);
    tz[0] = static_cast<float>(args[1]);
    for (int slot = 1; slot < 3; ++slot) party_v_spot(slot, tx[0], tz[0], args[2] & 0xFFF, tx[slot], tz[slot]);
  } else if (args.size() >= 6) {
    for (int slot = 0; slot < 3; ++slot) {
      tx[slot] = static_cast<float>(args[static_cast<size_t>(2 * slot)]);
      tz[slot] = static_cast<float>(args[static_cast<size_t>(2 * slot + 1)]);
    }
  } else {
    return;
  }
  // The facing of each slot record (op 84 U@14 / U@16 / U@18, DF the heading operand for all three) is applied when the
  // member arrives, unless the caller slot's flag is set or the member's turn rate is 0.
  int caller_slot = 0;
  if (const int caller = vm_.current_entity(); caller >= 0) caller_slot = vm_.entity(caller).cur & 7;
  for (int slot = 0; slot < 3; ++slot) {
    int fin = -1;
    if (key == 0xDF && args.size() >= 3) fin = static_cast<int>(args[2]) & 0xFFF;
    else if (key == 0x84 && args.size() >= 9) fin = static_cast<int>(args[static_cast<size_t>(6 + slot)]) & 0xFFF;
    walk_party_member(slot, tx[slot], tz[slot], fin, caller_slot);
  }
}

void FieldWorld::walk_party_member(int slot, float x, float z, int final_facing, int gate_slot, bool to_floor) {
  const int ent = party_ent_[static_cast<size_t>(slot)];
  if (ent < 0 || slot >= static_cast<int>(party_chars_.size())) return;
  script::MotionRequest request;
  request.kind = script::MotionKind::WalkXZ;
  request.x = static_cast<s32>(std::lround(x));
  request.z = static_cast<s32>(std::lround(z));
  start_motion(ent, request);
  // The formation walk steps the position itself, to the floor at the target on the leader's level; the 86 regroup heads for
  // the leader's own height and takes no floor at all.
  Motion& motion = ents_[static_cast<size_t>(ent)].motion;
  motion.direct = true;
  motion.seat = to_floor;
  motion.final_facing = final_facing;
  motion.gate_slot = gate_slot;
  const float leader_y = ents_[static_cast<size_t>(party_ent_[0] >= 0 ? party_ent_[0] : ent)].actor.current().y;
  const int tri = to_floor ? view_.walk().find_triangle(x, z, leader_y) : -1;
  motion.ty = tri >= 0 ? view_.walk().height(tri, x, z) : leader_y;
  motion.target_y = true;
}

// Op BE: sets the follow-hold flag while it waits (follow rule 1, the back-off, is skipped then) and a tick counter (0xF0 at
// the first call) counts down. It ends when all three slots are empty or not in the walk / run clip, or at 0; the flag is
// cleared then.
bool FieldWorld::follow_wait() {
  if (!follow_hold_) {
    follow_hold_ = true;
    follow_hold_ticks_ = 0xF0;
  }
  int calm = 0;
  for (int slot = 0; slot < 3; ++slot) {
    const int ent = party_ent_[static_cast<size_t>(slot)];
    if (ent < 0 || !(ents_[static_cast<size_t>(ent)].motion.walking || ents_[static_cast<size_t>(ent)].motion.running)) ++calm;
  }
  if (calm < 3 && follow_hold_ticks_ > 0) return false;
  follow_hold_ = false;
  return true;
}

bool FieldWorld::formation_done() {
  for (int slot = 0; slot < 3; ++slot) {
    const int ent = party_ent_[static_cast<size_t>(slot)];
    if (ent >= 0 && ents_[static_cast<size_t>(ent)].motion.active) return false;
  }
  return true;
}

// ------------------------------------------------------------------------------------------------ host: dialogue
// 62: x, y, cols, lines, flags, kept in the running entity's context until a script changes them.
// x / y = centre of the window in PS1 pixels (0 = placed by the engine), cols * 12 = width, lines = line count, flags: bit 1 label
// (centred at y 0x41 / 0xB7), bit 2-3 placement (0 auto, 1 below the speaker, 2 above, 3 screen centre), 0x10 frameless label,
// 0x40 no portrait, 0x800 / 0x1000 force the portrait to the right / left.

int FieldWorld::party_member(int slot) {
  return slot >= 0 && slot < static_cast<int>(party_chars_.size()) ? party_chars_[static_cast<size_t>(slot)] : -1;
}
bool FieldWorld::in_party(int char_id) { return std::find(party_chars_.begin(), party_chars_.end(), char_id) != party_chars_.end(); }

void FieldWorld::sync_party() {
  party_chars_ = gs_->party();
  if (party_chars_.empty()) party_chars_.push_back(0);
}
void FieldWorld::write_party() {
  std::array<int, 3> ids{-1, -1, -1};
  for (size_t i = 0; i < party_chars_.size() && i < 3; ++i) ids[i] = party_chars_[i];
  gs_->slot.set_party(ids);
}

bool FieldWorld::party_add(int char_id) {
  // An id that is not a character is refused. A character is recruited first: one already in the party or a full party only refuses
  // the slot.
  if (!gs_->slot.is_character(char_id)) return false;
  gs_->slot.set_recruited(char_id, true);
  if (in_party(char_id) || party_chars_.size() >= 3) return false;
  party_chars_.push_back(char_id);
  write_party();
  return true;
}

void FieldWorld::party_remove(int char_id) {
  // 7D: the slot of the referenced character (first match) is emptied and the slots behind it move up;
  // the party may become empty (the attract demo dem_01 removes FF, FE, FD, then adds Serge, Kid and Glenn). A title-screen save
  // slot reads as party {0, 0, 0}: every removal finds Serge in slot 0, so three removals still empty it.
  auto it = std::find(party_chars_.begin(), party_chars_.end(), char_id);
  const bool slot2_moves_up = char_id >= 0 && it != party_chars_.end() && it - party_chars_.begin() < 2 && party_chars_.size() == 3;
  if (char_id >= 0 && it != party_chars_.end()) party_chars_.erase(it);
  write_party();
  // The party entities belong to the slots and the model blocks move up with the character ids:
  // the entity of the emptied last slot loses its model and is hidden, the others show their new occupant.
  refresh_party_models();
  // The member who leaves slot 2 appears where he stood: his pose moves to the slot-1 entity. The new slot-0 occupant takes the leader's
  // entity as it is.
  const int to = party_ent_[1], from = party_ent_[2];
  if (slot2_moves_up && to >= 0 && from >= 0 && to != from && ents_[static_cast<size_t>(from)].placed)
    ents_[static_cast<size_t>(to)].actor.copy_pose(ents_[static_cast<size_t>(from)].actor);
}

// B2: enter saves the party entity table and the character table, then sorts both together in three bubble passes: slots j / j+1
// swap when t[j+1] == key, or when t[j] != key and t[j+1] < t[j] (signed, 0xFF last): the key character leads, the rest in
// ascending id order. Leave restores them. Both then clear the selected flag on every party entity and make the entity of the
// new slot-0 character the controlled one.
void FieldWorld::party_override(bool enter, int key) {
  if (enter) {
    saved_party_chars_ = party_chars_;
    saved_party_ent_ = party_ent_;
    saved_party_room_ = room_loads_;
    party_override_on_ = true;
    std::array<int, 3> chars{0xFF, 0xFF, 0xFF};
    for (size_t i = 0; i < party_chars_.size() && i < 3; ++i) chars[i] = party_chars_[i];
    std::array<int, 3> en = party_ent_;
    for (int pass = 0; pass < 3; ++pass)
      for (size_t j = 0; j < 2; ++j)
        if (chars[j + 1] == key || (chars[j] != key && chars[j + 1] < chars[j])) {
          std::swap(chars[j], chars[j + 1]);
          std::swap(en[j], en[j + 1]);
        }
    party_chars_.clear();
    for (int char_id : chars)
      if (char_id != 0xFF) party_chars_.push_back(char_id);
    party_ent_ = en;
  } else {
    if (!party_override_on_) return;
    party_override_on_ = false;
    party_chars_ = saved_party_chars_;
    if (saved_party_room_ == room_loads_) party_ent_ = saved_party_ent_;
  }
  write_party();
  for (int slot = 0; slot < 3; ++slot) {
    const int ent = party_ent_[static_cast<size_t>(slot)];
    if (ent < 0 || ent >= static_cast<int>(ents_.size())) continue;
    ents_[static_cast<size_t>(ent)].pc_slot = slot < static_cast<int>(party_chars_.size()) ? slot : -1;
    vm_.entity(ent).flags38 &= ~script::flag38::kSelected;
    if (slot == 0) vm_.entity(ent).flags38 |= script::flag38::kSelected;
  }
  log::debug("field: tick {} party override {} key {}: leader ent {}", tick_count_, enter ? "on" : "off", key, party_ent_[0]);
}

// FE 52: U = a character id; only when it is in party slot k = 1 or 2: the two slots trade their model buffers, textures,
// CLUT rows and character ids. The entity table is not swapped: the
// entities keep their places (slot 0's entity, the controlled one, now shows character U).
void FieldWorld::swap_leader(int char_id) {
  int target_slot = -1;
  for (int slot = 1; slot < 3 && slot < static_cast<int>(party_chars_.size()); ++slot)
    if (party_chars_[static_cast<size_t>(slot)] == char_id) target_slot = slot;
  if (target_slot < 0) return;
  std::swap(party_chars_[0], party_chars_[static_cast<size_t>(target_slot)]);
  write_party();
  bind_party_entity(0);
  bind_party_entity(target_slot);
  log::debug("field: tick {} swap leader with slot {} (char {})", tick_count_, target_slot, char_id);
}

// Select: slot 0 <- slot 1, slot 1 <- slot 2, slot 2 <- the old leader (two members: they trade places). Like FE 52 the characters
// move, not the entities: every party entity keeps its place, its followers' trail and the control, and shows its slot's new
// character. The per-slot words of variables 0x170 / 0x172 / 0x174 (the disguise model bytes the main menu shows) move with their
// characters. Refused while the controls are not free, with fewer than two members, while B2 has the party sorted (global bit
// 0x40), while global bit 0x800 (FE 17) is set and while variable 0x36 is not 0.
void FieldWorld::rotate_party() {
  if (party_chars_.size() < 2 || !controls_free() || menu_active() || battle_active()) return;
  if ((vm_.global_flags() & 0x840u) != 0 || vm_.var(0x36) != 0) return;
  const size_t count = std::min<size_t>(party_chars_.size(), 3);
  std::rotate(party_chars_.begin(), party_chars_.begin() + 1, party_chars_.begin() + static_cast<std::ptrdiff_t>(count));
  for (size_t slot = 0; slot + 1 < count; ++slot) {
    const u16 here = static_cast<u16>(0x170 + 2 * slot), next = static_cast<u16>(here + 2);
    const s32 word = vm_.var(here);
    vm_.set_var(here, vm_.var(next));
    vm_.set_var(next, word);
  }
  write_party();
  rebind_party();
  log::info("field: tick {} party rotated (Select): leader char {}, leader ent {}", tick_count_, party_chars_[0], party_ent_[0]);
}
void FieldWorld::roster_add(int char_id) {
  gs_->slot.set_recruited(char_id, true);
}
void FieldWorld::roster_remove(int char_id) {
  gs_->slot.set_recruited(char_id, false);
}

// The reserve lives in the save's tail record (SaveSlot::reserve); GameState::reserve applies the rules.
int FieldWorld::reserve_member(int slot) {
  if (slot < 0 || slot >= static_cast<int>(gs_->slot.character_ids().size())) return -1;
  const std::vector<int> reserve = gs_->reserve(std::max(slot + 1, static_cast<int>(gs_->slot.reserve().size())));
  return reserve[static_cast<size_t>(slot)];
}
void FieldWorld::set_reserve_member(int slot, int char_id) {
  const int reserve_size = static_cast<int>(gs_->slot.character_ids().size()) - 3;
  if (slot < 0 || slot >= reserve_size) return;
  std::vector<int> reserve = gs_->slot.reserve();
  // A save that never set a reserve starts from the one FE CD reports (the first available characters outside the party).
  if (reserve.empty()) {
    reserve = gs_->reserve(reserve_size);
    while (!reserve.empty() && reserve.back() < 0) reserve.pop_back();
  }
  if (static_cast<int>(reserve.size()) <= slot) reserve.resize(static_cast<size_t>(slot) + 1, -1);
  if (!gs_->slot.is_character(char_id)) char_id = -1;
  for (int& other : reserve)
    if (char_id >= 0 && other == char_id) other = -1;
  reserve[static_cast<size_t>(slot)] = char_id;
  gs_->slot.set_reserve(reserve);
}

// Script item ids (BB / B4 / D5): < 0x200 gear and materials, < 0x400 elements (id - 0x200), 0x401..0x43F key items (id - 0x400 =
// key item number, 1-based as in GameState::has_key_item; the game's scripts reach only the first 63 of the 64 bits, 0x440 is
// refused), 0x441..0x7FF a mod's own key item ids past 64 (script_key_item), from data::kScriptItemBase to kScriptElementBase gear and
// materials by the mod's own item ids (id - kScriptItemBase, script_item), from data::kScriptElementBase any element record, a mod's
// past 511 included (id - kScriptElementBase, one copy; a mod's script names the records mods add by its own ids, script_element).
namespace {
constexpr int kScriptKeyItems = 63;
}
std::optional<int> FieldWorld::script_key_item(int item_id) const {
  const int number = item_id - data::kScriptKeyItemBase;
  if (number >= 1 && number <= kScriptKeyItems) return number;
  if (number <= static_cast<int>(data::kGameKeyItems) || item_id >= data::kScriptItemBase) return std::nullopt;
  const std::string owner = room_owners_ ? room_owners_->owner(room_name()) : std::string();
  const std::optional<size_t> key_item = data::table_rows().key_item_for(owner, number);
  const size_t known = data::table_rows().total("keyitem", data::kGameKeyItems + 1);
  if (!key_item || *key_item <= data::kGameKeyItems || *key_item >= known) return std::nullopt;
  return static_cast<int>(*key_item);
}
// A script's character id from the mods' own range (features::kModCharacterFirst..kModCharacterLast) names a character mods add by the
// running room's owner's [Characters]; the game's records keep their ids, and any other value goes on as it is.
int FieldWorld::character_of_script(int id) const {
  if (id < features::kModCharacterFirst || id >= 0x80) return id;
  if (id > features::kModCharacterLast) return -1;
  const std::string owner = room_owners_ ? room_owners_->owner(room_name()) : std::string();
  const std::optional<size_t> character = data::table_rows().record_of(owner, "char", id);
  return character && gs_ && gs_->slot.is_character(static_cast<int>(*character)) ? static_cast<int>(*character) : -1;
}
int FieldWorld::script_id_of_character(int id) const {
  if (id < save::kFirstAddedChar) return id;
  const std::string owner = room_owners_ ? room_owners_->owner(room_name()) : std::string();
  return data::table_rows().own_record_id(owner, "char", static_cast<size_t>(id)).value_or(-1);
}
int FieldWorld::text_character(int id) const {
  const bool mod_room = room_owners_ && !room_owners_->owner(room_name()).empty();
  return mod_room ? character_of_script(id) : id;
}
int FieldWorld::script_character(int id) { return character_of_script(id); }
int FieldWorld::script_character_id(int id) { return script_id_of_character(id); }
int FieldWorld::script_key_item_id(int key_item) const {
  if (key_item <= static_cast<int>(data::kGameKeyItems)) return data::kScriptKeyItemBase + key_item;
  const std::string owner = room_owners_ ? room_owners_->owner(room_name()) : std::string();
  const std::optional<int> own = data::table_rows().own_record_id(owner, "keyitem", static_cast<size_t>(key_item));
  return own ? data::kScriptKeyItemBase + *own : 0;
}
std::optional<int> FieldWorld::script_element(int item_id) const {
  const std::string owner = room_owners_ ? room_owners_->owner(room_name()) : std::string();
  const std::optional<size_t> element = data::table_rows().element_for(owner, item_id - data::kScriptElementBase);
  if (!element) return std::nullopt;
  return static_cast<int>(*element);
}
std::optional<int> FieldWorld::script_item(int item_id) const {
  const int own_id = item_id - data::kScriptItemBase;
  if (own_id < static_cast<int>(data::kGameItems)) return std::nullopt;
  const std::string owner = room_owners_ ? room_owners_->owner(room_name()) : std::string();
  const std::optional<size_t> item = data::table_rows().item_for(owner, own_id);
  if (!item || *item < data::kGameItems || *item >= data::table_rows().total("waa", data::kGameItems)) return std::nullopt;
  return static_cast<int>(*item);
}
std::optional<int> FieldWorld::script_gear(int item_id) const {
  if (item_id < 0x200) return item_id;
  if (item_id >= data::kScriptItemBase && item_id < data::kScriptElementBase) return script_item(item_id);
  return std::nullopt;
}
std::optional<int> FieldWorld::script_shop(script::MenuKind kind, int row) const {
  const std::string owner = room_owners_ ? room_owners_->owner(room_name()) : std::string();
  const char* table = kind == script::MenuKind::ElementShop ? "el_shop" : kind == script::MenuKind::TradingPost ? "trade" : "waa_shop";
  const std::optional<size_t> mapped = data::table_rows().record_for(owner, table, row);
  if (!mapped) return std::nullopt;
  return static_cast<int>(*mapped);
}
int FieldWorld::item_count(int id) {
  if (id < 0) return 0;
  if (const std::optional<int> gear = script_gear(id)) return gs_->item_count(*gear);
  if (id >= data::kScriptItemBase && id < data::kScriptElementBase) return 0;
  if (id < 0x400) return gs_->element_count(id - 0x200);
  if (id >= data::kScriptElementBase) {
    const std::optional<int> element = script_element(id);
    return element ? gs_->element_count(*element) : 0;
  }
  const std::optional<int> key_item = script_key_item(id);
  return key_item && gs_->has_key_item(*key_item) ? 1 : 0;
}
void FieldWorld::give_item(int id) {
  if (id <= 0) return;
  if (on_item_given_) on_item_given_(id);
  if (const std::optional<int> gear = script_gear(id)) {
    gs_->add_item(*gear);
  } else if (id >= data::kScriptItemBase && id < data::kScriptElementBase) {
    return;
  } else if (id < 0x400) {
    const int copies = id >= 0x261 && id <= 0x26B ? 5 : 1;
    for (int i = 0; i < copies; ++i) gs_->add_element(id - 0x200);
  } else if (id >= data::kScriptElementBase) {
    if (const std::optional<int> element = script_element(id)) gs_->add_element(*element);
  } else if (const std::optional<int> key_item = script_key_item(id)) {
    const bool had = gs_->has_key_item(*key_item);
    gs_->slot.set_key_item(*key_item, true);
    if (!had && on_key_item_) on_key_item_(*key_item);
  }
}
void FieldWorld::take_item(int id) {
  if (id <= 0) return;
  if (const std::optional<int> gear = script_gear(id)) {
    gs_->take_item(*gear);
  } else if (id >= data::kScriptItemBase && id < data::kScriptElementBase) {
    return;
  } else if (id < 0x400) {
    gs_->take_element(id - 0x200);
  } else if (id >= data::kScriptElementBase) {
    if (const std::optional<int> element = script_element(id)) gs_->take_element(*element);
  } else if (const std::optional<int> key_item = script_key_item(id)) {
    gs_->slot.set_key_item(*key_item, false);
  }
}
// Field key-item list. Only Tele-Porter (1), Relief Charm (61) and Smith Spirit (63) are usable, and only when the script allows it
// (the Tele-Porter anywhere with party swap's TelePorterAnywhere).
bool FieldWorld::key_item_usable(int item) const {
  if (item != 1 && item != 61 && item != 63) return true;
  if (item == 1 && tele_porter_anywhere_) return true;
  return vm_.var(0x46) == 1 && vm_.var(0x3C) == 1;
}
// USED_KEY_ITEM (variable 0x2A) holds the key item's script id: 0x400 + n, past 64 the running room's owner's own id (0 when it lists
// none, so no script of the room matches it).
void FieldWorld::use_key_item(int item) {
  if (item < 1) return;
  vm_.set_var(0x2A, script_key_item_id(item));
  if (item != 1 && item != 61 && item != 63) {
    key_item_shown_ = true;
    return;
  }
  if (!key_item_usable(item) || menu_state_ != MenuState::None) return;
  // Tele-Porter: the FE 5B party screen. Smith Spirit: the FE 68 smith (shop id = var 0x4A). Relief Charm: party screen to
  // pick the relief member (arg 1).
  if (item == 1) {
    menu_req_ = {script::MenuKind::PartyScreen, 0, !(vm_.var(0x46) == 1 && vm_.var(0x3C) == 1)};
  } else if (item == 63) {
    menu_req_ = {script::MenuKind::WeaponShop, script_shop(script::MenuKind::WeaponShop, vm_.var(0x4A)).value_or(-1)};
  } else {
    menu_req_ = {script::MenuKind::PartyScreen, 1};
  }
  menu_state_ = MenuState::Requested;
  log::info("field: key item {} used -> menu kind {} arg {}", item,static_cast<int>(menu_req_.kind), menu_req_.arg);
}
void FieldWorld::refuse_key_item(int item) {
  if (item >= 1) vm_.set_var(0x2A, script_key_item_id(item));
}
s32 FieldWorld::money() { return static_cast<s32>(gs_->gold()); }
void FieldWorld::set_money(s32 amount) { gs_->set_gold(static_cast<u32>(std::clamp(amount, 0, 9999999))); }

// FE 37 / 38 / 39 / 3A: HP of a character record; 38 clamps to [1, max], 39 adds with a cap and no floor,
// 3A damages and never kills (floor 1).
// FE 37-3B take a character reference: FD / FE / FF = the member in slot 0 / 1 / 2.
int FieldWorld::char_life(int char_id) {
  if (!gs_->slot.is_character(char_id)) return 0;
  return gs_->slot.chars[static_cast<size_t>(char_id)].cur_hp;
}
void FieldWorld::change_char_life(script::LifeOp op, int char_id, s32 value) {
  if (!gs_->slot.is_character(char_id)) return;
  save::SaveChar& character = gs_->slot.chars[static_cast<size_t>(char_id)];
  const int max = character.max_hp;
  int hp = character.cur_hp;
  switch (op) {
    case script::LifeOp::SetClamped: hp = std::clamp<int>(value, 1, std::max(1, max)); break;
    case script::LifeOp::AddCapped: hp = std::min<int>(max, hp + value); break;
    case script::LifeOp::Damage: hp = std::max(1, hp - value * ((character.status & 8) ? 2 : 1)); break;
  }
  character.cur_hp = static_cast<u16>(std::max(0, hp));
}
int FieldWorld::char_status(int char_id) {
  if (!gs_->slot.is_character(char_id)) return -1;
  return gs_->slot.chars[static_cast<size_t>(char_id)].status;
}
// The resolved character operand of FE 36 / 3D / 3E (FieldVM::character_ref): every recruited character, the party (empty slots
// skipped) or one character; -1 does nothing.
void FieldWorld::for_char_targets(int ref, const std::function<void(save::SaveChar&)>& fn) {
  auto one = [&](int id) {
    if (gs_->slot.is_character(id)) fn(gs_->slot.chars[static_cast<size_t>(id)]);
  };
  if (ref == script::kRefRecruited) {
    for (const int id : gs_->roster()) one(id);
  } else if (ref == script::kRefParty) {
    for (int id : party_chars_) one(id);
  } else {
    one(ref);
  }
}
// FE 36 HEAL: current HP = max HP of the targets. Status is not touched (scripts cure it with FE 3E).
void FieldWorld::heal_group(int ref) {
  for_char_targets(ref, [](save::SaveChar& character) { character.cur_hp = character.max_hp; });
}
// Save Points Heal: the save point heals every recruited character; when anyone was hurt the heal sound rings and each healed party
// member gets a counter (placed over its model by place_heal_labels, drawn by the host).
void FieldWorld::save_point_touched() {
  int total = 0;
  heal_pops_.clear();
  for (const int id : gs_->roster()) {
    if (!gs_->slot.is_character(id)) continue;
    save::SaveChar& character = gs_->slot.chars[static_cast<size_t>(id)];
    const int missing = std::max(0, static_cast<int>(character.max_hp) - static_cast<int>(character.cur_hp));
    character.cur_hp = character.max_hp;
    if (missing <= 0) continue;
    total += missing;
    for (size_t slot = 0; slot < party_chars_.size(); ++slot)
      if (party_chars_[slot] == id) heal_pops_.push_back({static_cast<int>(slot), missing, 0});
  }
  log::info("field: save point touched: roster healed ({} HP)", total);
  if (total > 0) play_heal_sound();
}

void FieldWorld::advance_heal_pops(int ticks) {
  for (HealPop& pop : heal_pops_) pop.age += ticks;
  heal_pops_.erase(std::remove_if(heal_pops_.begin(), heal_pops_.end(), [](const HealPop& pop) { return pop.age > kHealPopTicks; }), heal_pops_.end());
  if (heal_pops_.empty()) heal_labels_.clear();
}

void FieldWorld::place_heal_labels(float alpha) {
  heal_labels_.clear();
  if (heal_pops_.empty()) return;
  float scroll_x = 0, scroll_y = 0;
  view_.scroll_at(alpha, scroll_x, scroll_y);
  for (const HealPop& pop : heal_pops_) {
    if (pop.slot < 0 || pop.slot >= static_cast<int>(party_ent_.size())) continue;
    const int ent = party_ent_[static_cast<size_t>(pop.slot)];
    if (!valid_ent(ent) || !ents_[static_cast<size_t>(ent)].placed) continue;
    float x = 0, y = 0;
    if (label_point(ents_[static_cast<size_t>(ent)].actor, alpha, scroll_x, scroll_y, x, y)) heal_labels_.push_back({x, y, pop.amount, pop.age});
  }
}
// FE 3D: status word |= mask (inflict: 1 poison, 8 burn, 0x10 sprain, 0x20 flu); FE 3E:
// status &= ~(mask & 0xFF) (cure). The save keeps the low byte; higher bits of an inflicted mask are not stored.
void FieldWorld::change_status(int ref, int mask, bool set) {
  for_char_targets(ref, [&](save::SaveChar& character) {
    if (set) character.status = static_cast<u8>(character.status | (mask & 0xFF));
    else character.status = static_cast<u8>(character.status & ~(mask & 0xFF));
  });
  log::debug("field: tick {} {} status {:#x} on {}", tick_count_, set ? "SET" : "CURE", mask, ref);
}
// FE 79 / FE 74 / FE 73 (level 0 / 1 / 2): the tech `value - 0x200` goes into the cell that closes star level 3 / 5 / 7.
void FieldWorld::learn_limit(int level, int char_id, int value) {
  if (!gs_ || char_id < 0) return;
  const int cell = gs_->learn_tech(char_id, 3 + 2 * level, value - 0x200);
  log::debug("field: tick {} char {} learns tech {:#x} in cell {}", tick_count_, char_id, value - 0x200, cell);
}
// FE 7B: Serge's innate colour byte keeps bits 0..2 and gets the single colour bit 0x08 << mode (0 white, 1 black, 2 red, 3 yellow,
// 4 blue; a larger mode leaves no colour bit).
void FieldWorld::set_limit_mode(int mode) {
  if (!gs_) return;
  u8& colour = gs_->slot.chars[0].colour_bit;
  colour = static_cast<u8>((colour & 7) | static_cast<u8>(1u << ((mode + 3) & 31)));
}
// D9 / DA / DB: the saved character record model byte selects the field model: obj file 2b + 2, tim
// 2b + 3, normally the character id, 0x31 = Serge's Lynx body, 0x3B / 0x3C.. other bodies.
int FieldWorld::model_byte(int char_id) const { return model_byte_in(gs_->slot, char_id); }

int FieldWorld::model_byte_in(const save::SaveSlot& slot, int char_id) {
  if (!slot.is_character(char_id)) return char_id;
  const int model_id = slot.chars[static_cast<size_t>(char_id)].model_id;
  // A record OpenCross' new-game builder did not fill (byte 0 on a character other than Serge) shows the character's own model.
  return model_id == 0 && char_id != 0 && slot.chars[static_cast<size_t>(char_id)].max_hp == 0 ? char_id : model_id;
}

void FieldWorld::prefetch_party_models(const save::SaveSlot& slot) {
  for (const int char_id : slot.party())
    if (char_id >= 0) prefetch_character_model(model_byte_in(slot, char_id));
}

std::string FieldWorld::model_stem(int model_byte) const {
  // Files 2b + 2 of the character ids are <folder>/<folder>.obj.
  if (model_byte >= 0 && model_byte < 44) return std::string(kCharFolders[model_byte]) + "/" + kCharFolders[model_byte];
  return discs_.loaded() ? discs_.field_model_stem(disc_, model_byte) : std::string();
}

std::string FieldWorld::model_pack(int model_byte) const {
  if (discs_.loaded()) return discs_.field_pack_name(disc_, model_byte);
  const std::string stem = model_stem(model_byte);
  return stem.substr(stem.find_last_of('/') + 1);
}

// D9: char = U@1 (FD / FE / FF = slot 0 / 1 / 2, else a character id; resolved by the VM). Nothing to do (none, or the
// byte already b) -> pc += 6. Else the byte is written; a character outside the party -> pc += 6; a party member's model is replaced:
// files read, pc += 5 onto the DA, which installs the model on that slot's entity once loaded.
int FieldWorld::set_character_model(int char_id, int value) {
  if (!gs_->slot.is_character(char_id)) return 0;
  save::SaveChar& rec = gs_->slot.chars[static_cast<size_t>(char_id)];
  if (rec.model_id == (value & 0x1FF)) return 0;
  int slot = -1;
  for (size_t party_slot = 0; party_slot < party_chars_.size() && party_slot < 3; ++party_slot)
    if (party_chars_[party_slot] == char_id) slot = static_cast<int>(party_slot);
  // A replacement is already pending.
  if (slot >= 0 && model_swap_slot_ >= 0) return -1;
  rec.model_id = static_cast<u16>(value & 0x1FF);
  log::debug("field: tick {} D9 char {} model byte {} (slot {})", tick_count_, char_id, value, slot);
  if (slot < 0) return 0;
  model_swap_slot_ = slot;
  return 1;
}
// The files are read synchronously, so a swap is never busy; it is pending from D9 until the DA behind it installs it.
bool FieldWorld::model_swap_busy() { return false; }
bool FieldWorld::model_swap_pending() { return model_swap_slot_ >= 0; }
void FieldWorld::model_swap_commit() {
  if (model_swap_slot_ >= 0) bind_party_entity(model_swap_slot_);
  model_swap_slot_ = -1;
}
// DB: the model byte of the referenced character, 0 when there is none.
int FieldWorld::character_model_byte(int char_id) {
  if (!gs_->slot.is_character(char_id)) return 0;
  return gs_->slot.chars[static_cast<size_t>(char_id)].model_id;
}

void FieldWorld::refresh_party_models() {
  // 7C / DA: the party table changed; rebind the party entities (the original re-runs the entities' scripts).
  rebind_party();
  bool follower_joined = false;
  for (int slot = 0; slot < 3; ++slot)
    if (party_ent_[static_cast<size_t>(slot)] >= 0 && slot < static_cast<int>(party_chars_.size()) &&
        !ents_[static_cast<size_t>(party_ent_[static_cast<size_t>(slot)])].placed) {
      place_party_spawn(slot);
      follower_joined |= slot > 0;
    }
  // A follower that had no place yet joins in the party V, as after a room load.
  if (follower_joined) place_followers();
}


void FieldWorld::set_seed(u32 seed) {
  seed_ = seed;
  rng_ = seed ? (seed * 2654435761u) | 1u : 0x2545F491u;
  vm_.seed_rand(seed ? seed : 0x2545F491u);
}

void FieldWorld::set_game_state(ui::GameState* gs) {
  gs_ = gs ? gs : &own_state_;
  sync_party();
}

void FieldWorld::set_custom_names(const std::map<int, std::u32string>* names) {
  custom_names_ = names;
  install_name_hooks();
}

// {PARTYn%} (control 0x12) names the character in party slot n: slot -> character id (GameState) -> the field's naming rule. The text
// layer's own fallback would read the slot number as a character id. A character's name token ({SERGE%}) bypasses the rule.
void FieldWorld::install_name_hooks() {
  auto names = [this] { return data::CharNames{custom_names_, &dialogue_.tables(), lang_}; };
  auto char_name = [this, names](int id) -> std::u32string {
    const int body = data::character_body(model_byte(id), [this](int var) { return vm_.var(static_cast<u16>(var)); });
    return data::character_name(id, body, data::NameContext::Field, (vm_.global_flags() & script::gflag::kKeepCustomName) != 0, names(), false);
  };
  auto wire = [&](ui::DialogueDemo& dialogue) {
    // A script's variable and a text's name code name characters by the room owner's ids in a mod's room (text_character).
    dialogue.char_name = [this, char_name](int id) -> std::u32string {
      const int char_id = text_character(id);
      return char_id < 0 ? std::u32string() : char_name(char_id);
    };
    dialogue.party_name = [this, char_name](int slot) -> std::u32string {
      if (slot < 0 || slot >= static_cast<int>(party_chars_.size())) return {};
      return char_name(party_chars_[static_cast<size_t>(slot)]);
    };
    dialogue.party_char = [this](int slot) {
      return slot >= 0 && slot < static_cast<int>(party_chars_.size()) ? party_chars_[static_cast<size_t>(slot)] : -1;
    };
    dialogue.speaker_name = [this, names](int speaker) -> std::u32string {
      const int char_id = text_character(speaker);
      return char_id < 0 ? std::u32string() : data::own_name(char_id, names(), false);
    };
    dialogue.script_var = [this](int var) -> int { return vm_.var(static_cast<u16>(var)); };
    // script_set serves {fset(n)} (variable 0x22).
    dialogue.script_set = [this](int var, int value) { vm_.set_var(static_cast<u16>(var), value); };
    dialogue.script_record = [this](int item_id) {
      return item_id >= data::kScriptElementBase ? script_element(item_id)
             : item_id >= data::kScriptItemBase  ? script_item(item_id)
                                                 : script_key_item(item_id);
    };
  };
  wire(dialogue_);
  for (auto& window : extra_win_)
    if (window.box) wire(*window.box);
  for (auto& window : mod_ui_win_)
    if (window.box) wire(*window.box);
}

// The global variables 0x000..0x3FF are the save head block at 0x188 + id (MAP_ID 6 = location 0x18E, the party
// ids 0x0C..0x10 = the hidden copy at 0x194; 0x3D0..0x3FF end exactly at the play time word 0x588).
namespace {
// Preview name of the save header (block 0x28, 12 bytes, NUL padded when shorter): standard Shift-JIS; kana to their double-byte
// codes, ASCII as is.
std::array<u8, save::head::kLeaderNameSize> sjis_preview_name(std::u32string_view text) {
  std::array<u8, save::head::kLeaderNameSize> out{};
  size_t count = 0;
  for (char32_t ch : text) {
    if (ch >= 0x20 && ch < 0x7F) {
      if (count + 1 > out.size()) break;
      out[count++] = static_cast<u8>(ch);
      continue;
    }
    u16 code = 0;
    if (ch >= 0x3041 && ch <= 0x3093) code = static_cast<u16>(0x829F + (ch - 0x3041));
    else if (ch >= 0x30A1 && ch <= 0x30F6) code = static_cast<u16>(0x8340 + (ch - 0x30A1) + (ch - 0x30A1 >= 0x3F ? 1 : 0));
    else if (ch == 0x30FC) code = 0x815B;
    else if (ch == 0x3000) code = 0x8140;
    if (!code) continue;
    if (count + 2 > out.size()) break;
    out[count++] = static_cast<u8>(code >> 8);
    out[count++] = static_cast<u8>(code & 0xFF);
  }
  return out;
}
}  // namespace

void FieldWorld::capture_state() {
  save::SaveSlot& sl = gs_->slot;
  // The location word (head 0x18E) is the room id Continue loads: a mod room's as its owner's script knows it (the OpenCross save also
  // keeps its stem, mod_room(), which Continue prefers: ids are each mod's own).
  const int location = map_id_ < 0 ? -1 : script_room_id(map_id_);
  if (location >= 0) {
    sl.head[save::head::kLocation] = static_cast<u8>(location & 0xFF);
    sl.head[save::head::kLocation + 1] = static_cast<u8>((location >> 8) & 0xFF);
  }
  sl.head[save::head::kPreviewStars] = sl.head[save::head::kStarsTotal];
  // Head 0x40 mirrors SCENARIO_FLAG.
  sl.set_progression(static_cast<u16>(vm_.var(0)));
  // The preview name is the leader's name record converted to Shift-JIS, not the name shown in the game's language: RDE's slot list
  // shows no leader name for a field holding the Latin display name.
  // A character mods add always writes it (zero-filled when its name converts to nothing), so the field never keeps the last game
  // leader's name.
  if (record_decoder_ && !party_chars_.empty() && sl.is_character(party_chars_[0])) {
    const std::u32string leader = record_decoder_(sl.chars[static_cast<size_t>(party_chars_[0])].name);
    if (!leader.empty() || party_chars_[0] >= save::kNumChars) {
      const auto nm = sjis_preview_name(leader);
      std::copy(nm.begin(), nm.end(), sl.head.begin() + save::head::kLeaderName);
    }
  }
  if (const int player = player_entity(); player >= 0 && ents_[static_cast<size_t>(player)].placed) {
    const ActorPose& pose = ents_[static_cast<size_t>(player)].actor.current();
    vm_.set_var(0x12, static_cast<s32>(std::lround(pose.x)));
    vm_.set_var(0x14, static_cast<s32>(std::lround(pose.z)));
    vm_.set_var(0x16, static_cast<s32>(std::lround(pose.y)));
    vm_.set_var(0x0A, to_script(ents_[static_cast<size_t>(player)].actor.facing()));
  }
  publish_slot_entities(vm_);
  for (int id = 0; id < 0x400; id += 2) {
    const u16 value = static_cast<u16>(vm_.var(static_cast<u16>(id)));
    sl.head[0x188 + static_cast<size_t>(id)] = static_cast<u8>(value & 0xFF);
    sl.head[0x188 + static_cast<size_t>(id) + 1] = static_cast<u8>(value >> 8);
  }
  // The mods' variables by name (0 = not kept); the values of names no enabled mod has stay in the state.
  if (mod_vars_)
    for (size_t i = 0; i < mod_vars_->names().size(); ++i) {
      const u16 value = vm_.mod_variables()[i];
      if (value) sl.mod_vars[mod_vars_->names()[i]] = value;
      else sl.mod_vars.erase(mod_vars_->names()[i]);
    }
  // The location word is variable 6 (head 0x18E): the room id, written into the state only - the VM's MAP_ID is the room load's
  // (FE 2F leaves it 0 in New Game+ until the MAP_JUMP).
  if (location >= 0) {
    sl.head[save::head::kLocation] = static_cast<u8>(location & 0xFF);
    sl.head[save::head::kLocation + 1] = static_cast<u8>((location >> 8) & 0xFF);
  }
  // Summary flag bits (head 0x42 bits 0-1) = variable 0x7E & 3: 2 New Game+, 3 cleared.
  sl.head[save::head::kFlags42] = static_cast<u8>((sl.head[save::head::kFlags42] & ~3u) | (vm_.var(ngplus::kFlagVar) & 3));
  write_party();
  // A state that never came from a card gets the PS1 save header ("SC", icon flag, 1 block).
  if (sl.head[0] == 0) {
    sl.head[0] = 'S';
    sl.head[1] = 'C';
    sl.head[2] = 0x11;
    sl.head[3] = 0x01;
  }
}

std::array<u16, 16> FieldWorld::dopple_mask() const {
  std::array<u16, 16> mask{};
  for (size_t i = 0; i < 16; ++i) mask[i] = static_cast<u16>(vm_.var(static_cast<u16>(0x3E0 + 2 * i)));
  return mask;
}

void FieldWorld::set_dopple_mask(const std::array<u16, 16>& mask) {
  for (size_t i = 0; i < 16; ++i) {
    const u16 id = static_cast<u16>(0x3E0 + 2 * i);
    vm_.set_var(id, mask[i]);
    gs_->slot.head[0x188 + id] = static_cast<u8>(mask[i] & 0xFF);
    gs_->slot.head[0x188 + id + 1] = static_cast<u8>(mask[i] >> 8);
  }
}

std::array<u16, 8> FieldWorld::battle_saved_vars() const {
  std::array<u16, 8> vars{};
  for (size_t i = 0; i < vars.size(); ++i) vars[i] = static_cast<u16>(vm_.var(static_cast<u16>(0x3D0 + 2 * i)));
  return vars;
}

void FieldWorld::set_battle_saved_vars(const std::array<u16, 8>& vars) {
  for (size_t i = 0; i < vars.size(); ++i) {
    const u16 id = static_cast<u16>(0x3D0 + 2 * i);
    vm_.set_var(id, vars[i]);
    gs_->slot.head[0x188 + id] = static_cast<u8>(vars[i] & 0xFF);
    gs_->slot.head[0x188 + id + 1] = static_cast<u8>(vars[i] >> 8);
  }
}

void FieldWorld::restore_vars() {
  const save::SaveSlot& sl = gs_->slot;
  for (int id = 0; id < 0x400; id += 2) {
    const u16 value = static_cast<u16>(sl.head[0x188 + static_cast<size_t>(id)] | (sl.head[0x188 + static_cast<size_t>(id) + 1] << 8));
    vm_.set_var(static_cast<u16>(id), value);
  }
  if (mod_vars_)
    for (size_t i = 0; i < mod_vars_->names().size(); ++i) {
      const auto it = sl.mod_vars.find(mod_vars_->names()[i]);
      vm_.mod_variables()[i] = it == sl.mod_vars.end() ? u16{0} : it->second;
    }
  // A save made on disc 2 continues on disc 2.
  if (const int need = vm_.var(0x42) + 1; need == 1 || need == 2) set_disc(need);
  sync_party();
  // The defeated-monster cache is not in the save: it starts empty after every load.
  defeated_ = {};
}

void FieldWorld::reset_for_new_game() {
  // Variables 0..0x3CF = 0; 0x3D0..0x3FE come from the new game's state (var
  // 0x3D2 = 0x3F; game/new_game.h) - zeros only for a state that never had them.
  for (u16 id = 0; id < 0x3D0; id += 2) vm_.set_var(id, 0);
  for (u16 id = 0x3D0; id < 0x400; id += 2) vm_.set_var(id, gs_ ? gs_->slot.var(id) : 0);
  // The mods' variables start at 0 too.
  std::fill(vm_.mod_variables().begin(), vm_.mod_variables().end(), u16{0});
  if (gs_) gs_->slot.mod_vars.clear();
  last_song_ = -1;
  menu_state_ = MenuState::None;
  movie_state_ = MovieState::None;
  set_disc(1);
  sync_party();
  // A new game zeroes the status counters and the defeated-monster cache.
  fstat_.poison_ticks = fstat_.flu_ticks = fstat_.floor_acc = 0;
  defeated_ = {};
}

}  // namespace oc::game
