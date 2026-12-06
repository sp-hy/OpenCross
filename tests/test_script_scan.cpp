// Static room-script scan tests: hand-assembled rooms (a chest, a guarded battle, a pruned branch, a flag set by another entity's
// script, party members addressed by character id) run through script::scan_script, plus the helpers that classify gives and read
// story ranges and flags.
#include <algorithm>
#include <cstdio>
#include <initializer_list>
#include <map>
#include <vector>

#include "script/field_script.h"
#include "script/script_scan.h"

using namespace oc;
using namespace oc::script;

namespace {
int failures = 0;
#define CHECK(condition)                                              \
  do {                                                                \
    if (!(condition)) {                                               \
      std::printf("FAIL %s:%d %s\n", __FILE__, __LINE__, #condition); \
      ++failures;                                                     \
    }                                                                 \
  } while (0)
#define CHECK_EQ(lhs, rhs)                                                                                 \
  do {                                                                                                     \
    const long long lhs_value_ = static_cast<long long>(lhs), rhs_value_ = static_cast<long long>(rhs);    \
    if (lhs_value_ != rhs_value_) {                                                                        \
      std::printf("FAIL %s:%d %s == %s (%lld vs %lld)\n", __FILE__, __LINE__, #lhs, #rhs, lhs_value_, rhs_value_); \
      ++failures;                                                                                          \
    }                                                                                                      \
  } while (0)

// Room-local variable k and a U immediate.
constexpr u16 V(int k) { return static_cast<u16>(0x400 + 2 * k); }
constexpr u16 I(int value) { return static_cast<u16>(0x8000 | value); }

// Byte assembler; offset 0 holds the pre-script table byte, so no script starts at 0.
struct Asm {
  Bytes code{0xFF};
  u16 here() const { return static_cast<u16>(code.size()); }
  Asm& raw(std::initializer_list<int> values) {
    for (int value : values) code.push_back(static_cast<u8>(value));
    return *this;
  }
  Asm& word(int value) { return raw({value & 0xFF, (value >> 8) & 0xFF}); }
  // Patches the jump word at `at` (an offset returned by a jump emitter) to `target`.
  void patch(u16 at, u16 target) {
    code[at] = static_cast<u8>(target & 0xFF);
    code[at + 1] = static_cast<u8>(target >> 8);
  }
  Asm& stop() { return raw({0x00}); }
  Asm& ret() { return raw({0x0D}); }
  Asm& set(u16 var, int lit) { raw({0x10}); word(var); word(lit & 0xFFFF); return raw({0x40}); }
  Asm& set_bit(u16 var, int bit) { raw({0x15}); word(var); word(bit); return raw({0x40}); }
  Asm& set_var_bit(int bit_ref) { raw({0x71}); word(bit_ref); return raw({0x80}); }
  Asm& give(u16 operand) { raw({0xBB, 0x00}); return word(operand); }
  Asm& item_count(u16 dest, u16 item) { raw({0xD5}); word(dest); return word(item); }
  Asm& battle(int id) { raw({0xA3}); word(I(id)); word(I(0)); return word(I(0)); }
  Asm& battle_scene(int scene) { raw({0xC9}); word(I(scene)); word(I(0)); return word(I(0)); }
  Asm& hide_self() { return raw({0x36, 0x00, 0xFB}); }
  Asm& run_blocking(int entity, int slot) { return raw({0x09, entity, slot}); }
  // Conditional jumps: each returns the offset of its jump word for patch().
  u16 if_jump(u16 var, int cond, int lit) {
    raw({0x02});
    word(var);
    word(lit & 0xFFFF);
    raw({0x40 | cond});
    const u16 at = here();
    word(0);
    return at;
  }
  u16 if_literals(int left, int cond, int right) {
    raw({0x02});
    word(left & 0xFFFF);
    word(right & 0xFFFF);
    raw({0xC0 | cond});
    const u16 at = here();
    word(0);
    return at;
  }
  u16 jump_if_bit_clear(int bit_ref) {
    raw({0x73});
    word(bit_ref);
    raw({0x80});
    const u16 at = here();
    word(0);
    return at;
  }
  u16 jump_if_story_ge(int value) {
    raw({0x69});
    word(I(value));
    const u16 at = here();
    word(0);
    return at;
  }
  u16 jump_if_not_key(int mask) {
    raw({0x50});
    word(mask);
    const u16 at = here();
    word(0);
    return at;
  }
  u16 call() {
    raw({0x05});
    const u16 at = here();
    word(0);
    return at;
  }
};

FieldScriptModule make_module(const Asm& script, const std::vector<std::map<int, u16>>& entities) {
  FieldScriptModule module;
  module.entities.resize(entities.size());
  for (size_t entity = 0; entity < entities.size(); ++entity) {
    module.entities[entity].fill(0);
    for (const auto& [slot, ptr] : entities[entity]) module.entities[entity][static_cast<size_t>(slot)] = ptr;
  }
  module.code = script.code;
  return module;
}

const ScanEvent* find_event(const RoomScanResult& result, EventKind kind, int entity) {
  for (const ScanEvent& event : result.events)
    if (event.kind == kind && event.entity == entity) return &event;
  return nullptr;
}

bool has_cond(const ScanEvent& event, const Cond& cond) {
  for (const Cond& own : event.conds)
    if (own == cond) return true;
  return false;
}

// The chest routine: INIT stores the item in a room variable and hides the chest when its flag is set; ON_ACTION tests the stock
// against 99, gives the item through the variable and sets the flag.
void test_chest() {
  Asm a;
  const u16 init = a.here();
  a.set(V(3), 0x221);
  const u16 to_end = a.jump_if_bit_clear(0x1980);
  a.hide_self();
  a.patch(to_end, a.here());
  a.stop();
  const u16 action = a.here();
  a.item_count(V(4), V(3));
  const u16 to_give = a.if_jump(V(4), 0, 99);
  a.stop();
  a.patch(to_give, a.here());
  a.give(V(3)).set_var_bit(0x1980).stop();
  const RoomScanResult result = scan_script(make_module(a, {{{0, init}, {2, action}}}));
  const ScanEvent* give = find_event(result, EventKind::Give, 0);
  CHECK(give != nullptr);
  if (!give) return;
  CHECK_EQ(give->slot, 2);
  CHECK_EQ(give->values.size(), 1);
  if (!give->values.empty()) CHECK_EQ(give->values[0], 0x221);
  CHECK_EQ(give->operand_var, V(3));
  CHECK_EQ(give->flag.var, 0x198);
  CHECK_EQ(give->flag.bit, 0);
  CHECK(give->flag_at_load);
  CHECK(!give->flag_guarded);
  CHECK(give->capacity_check);
  CHECK(has_cond(*give, Cond{Subject::Var, V(4), Cmp::Ne, 99}));
  CHECK(give_class(give->values.front()) == GiveClass::Element);
  const ScanEvent* set = find_event(result, EventKind::SetFlag, 0);
  CHECK(set != nullptr);
  if (set) CHECK(set->flag == give->flag);
}

// A battle behind a story test and a CALL, a scene battle, and a branch decided by two literals that hides a give.
void test_battles_and_pruning() {
  Asm a;
  const u16 update = a.here();
  const u16 to_skip = a.jump_if_story_ge(40);
  const u16 to_sub = a.call();
  a.battle_scene(3).stop();
  a.patch(to_skip, a.here());
  a.stop();
  a.patch(to_sub, a.here());
  a.battle(5).ret();
  const u16 action = a.here();
  const u16 dead = a.if_literals(1, 0, 0);
  a.give(I(10)).stop();
  a.patch(dead, a.here());
  a.stop();
  const RoomScanResult result = scan_script(make_module(a, {{{1, update}, {2, action}}}));
  int battles = 0;
  for (const ScanEvent& event : result.events) {
    if (event.kind != EventKind::Battle) continue;
    ++battles;
    CHECK(has_cond(event, Cond{Subject::Var, 0, Cmp::Lt, 40}));
    CHECK_EQ(story_range(event.conds).hi, 39);
    CHECK_EQ(event.values.size(), 1);
    if (!event.values.empty()) CHECK(event.values[0] == 5 || event.values[0] == 0x203);
  }
  CHECK_EQ(battles, 2);
  CHECK(find_event(result, EventKind::Give, 0) == nullptr);
}

// A give whose flag is set by a script of another entity, started by RUN_SCRIPT_BLOCKING; a test on a variable the path then
// overwrites is dropped from the event's tests.
void test_flag_in_other_script() {
  Asm a;
  const u16 action = a.here();
  const u16 to_end = a.if_jump(0x90, 0, 1);
  a.set(0x90, 2);
  a.give(I(0x401)).run_blocking(1, 4).stop();
  a.patch(to_end, a.here());
  a.stop();
  const u16 setter = a.here();
  a.set_bit(0x88, 5).stop();
  const RoomScanResult result = scan_script(make_module(a, {{{2, action}}, {{4, setter}}}));
  const ScanEvent* give = find_event(result, EventKind::Give, 0);
  CHECK(give != nullptr);
  if (!give) return;
  CHECK_EQ(give->flag.var, 0x88);
  CHECK_EQ(give->flag.bit, 5);
  CHECK(!give->flag_at_load);
  CHECK(give->conds.empty());
  CHECK(give_class(give->values.front()) == GiveClass::KeyItem);
}

// Code behind a held L1 / R1 (the developers' menus) is not walked; other buttons are ordinary tests.
void test_held_buttons() {
  Asm a;
  const u16 update = a.here();
  const u16 to_circle = a.jump_if_not_key(0x0008);
  a.give(I(10)).stop();
  a.patch(to_circle, a.here());
  const u16 to_end = a.jump_if_not_key(0x0020);
  a.give(I(11)).stop();
  a.patch(to_end, a.here());
  a.stop();
  const RoomScanResult result = scan_script(make_module(a, {{{1, update}}}));
  CHECK_EQ(result.events.size(), 1);
  if (result.events.empty()) return;
  CHECK_EQ(result.events[0].values.front(), 11);
  CHECK(has_cond(result.events[0], Cond{Subject::Key, 0, Cmp::AnyBit, 0x0020}));
  CHECK(has_cond(result.events[0], Cond{Subject::Key, 0, Cmp::NoBit, 0x0008}));
}

// Which party members the room's scripts address by character id without testing them in the party first: an unchecked line (10),
// one behind IF_IN_PARTY (11), one behind a party slot read compared with the id (12), a slot only RUN_SCRIPT starts behind its
// starter's test (13) next to an unchecked one there (14), and one behind a test of a global variable the room never writes (15).
void test_unchecked_characters() {
  Asm a;
  const auto dialog = [&](int character) { a.raw({0xE3, 0x80 + character, 0x01, 0x00, 0x00}); };
  const u16 talk = a.here();
  dialog(10);
  const u16 to_out = a.raw({0x94}).word(I(11)).here();
  a.word(0);
  dialog(11);
  a.patch(to_out, a.here());
  a.raw({0x99}).word(V(0)).word(I(1));
  const u16 to_other = a.if_jump(V(0), 0, 12);
  dialog(12);
  a.patch(to_other, a.here());
  const u16 to_end = a.raw({0x94}).word(I(13)).here();
  a.word(0);
  a.run_blocking(1, 6);
  a.patch(to_end, a.here());
  a.stop();
  const u16 started = a.here();
  dialog(13);
  dialog(14);
  a.stop();
  const u16 touch = a.here();
  const u16 to_stop = a.if_jump(0x120, 0, 5);
  dialog(15);
  a.patch(to_stop, a.here());
  a.stop();
  const RoomScanResult result = scan_script(make_module(a, {{{2, talk}, {3, touch}}, {{6, started}}}), true);
  CHECK(unchecked_characters(result) == (std::vector<int>{10, 14, 15}));
  CHECK(unchecked_characters(result, [](int var) { return var == 0x120 ? 5 : 0; }) == (std::vector<int>{10, 14, 15}));
  CHECK(unchecked_characters(result, [](int) { return 0; }) == (std::vector<int>{10, 14}));
  // Entity 0 inactive, and no script of the room makes it active again: its scripts no longer run.
  CHECK(unchecked_characters(result, {}, [](int entity) { return entity == 0; }) == (std::vector<int>{14}));
  // A room that writes the variable itself: the test is not settled for its stay.
  Asm b;
  const u16 setter = b.here();
  b.set(0x120, 5).stop();
  const u16 guarded = b.here();
  const u16 skip = b.if_jump(0x120, 0, 5);
  b.raw({0xE3, 0x80 + 15, 0x01, 0x00, 0x00});
  b.patch(skip, b.here());
  b.stop();
  const RoomScanResult written = scan_script(make_module(b, {{{2, setter}, {3, guarded}}}), true);
  CHECK(unchecked_characters(written, [](int) { return 0; }) == (std::vector<int>{15}));
  // A scene for story values below 108 (story 110 now): left out while no SET_SCENARIO of the room can bring the story back below it.
  for (const int set_to : {120, 100}) {
    Asm c;
    const u16 setter_c = c.here();
    c.raw({0x6C}).word(I(set_to)).stop();
    const u16 scene = c.here();
    const u16 past = c.jump_if_story_ge(108);
    c.raw({0xE3, 0x80 + 22, 0x01, 0x00, 0x00});
    c.patch(past, c.here());
    c.stop();
    const RoomScanResult story = scan_script(make_module(c, {{{2, setter_c}, {3, scene}}}), true);
    CHECK(unchecked_characters(story, [](int var) { return var == 0 ? 110 : 0; }) == (set_to == 120 ? std::vector<int>{} : std::vector<int>{22}));
  }
  // A party entity's slot 5, started through party slot 0 (FF) behind IF_IN_PARTY 16, and its slot 2, started through character 17
  // (0x91): the party entity's talk slot is not an engine start (FieldWorld::step_triggers), so it inherits too.
  Asm d;
  const u16 pc_init = d.here();
  d.raw({0x0E, 0x00, 0x00}).stop();
  const u16 pc_line = d.here();
  d.raw({0xE3, 0x80 + 16, 0x01, 0x00, 0x00});
  d.stop();
  const u16 pc_other = d.here();
  d.raw({0xE3, 0x80 + 17, 0x01, 0x00, 0x00});
  d.stop();
  const u16 scene_d = d.here();
  const u16 not_in = d.raw({0x94}).word(I(16)).here();
  d.word(0);
  d.raw({0x07, 0xFF, 5});
  d.patch(not_in, d.here());
  d.raw({0x07, 0x91, 2});
  d.stop();
  const RoomScanResult party = scan_script(make_module(d, {{{3, scene_d}}, {{0, pc_init}, {2, pc_other}, {5, pc_line}}}), true);
  // The RUN_SCRIPT on character 17 is itself an unchecked reference (without 17 it is skipped); what it starts is checked.
  CHECK(unchecked_characters(party) == (std::vector<int>{17}));
  int checked_in_pc = 0;
  for (const CharRef& ref : party.char_refs)
    if (ref.entity == 1 && is_checked(ref)) ++checked_in_pc;
  CHECK_EQ(checked_in_pc, 2);
  // Without with_char_refs nothing is collected.
  CHECK(scan_script(make_module(d, {{{3, scene_d}}, {{0, pc_init}, {2, pc_other}, {5, pc_line}}})).char_refs.empty());
}

// The party facts: FIND_PARTY_SLOT equal to a slot counts (>= 0 does not), a write to the read variable drops it, two paths that meet
// keep only the facts both have, ADD_TO_PARTY gives none; a RUN_SCRIPT cycle with no other start, and a slot sharing its code with an
// unguarded one, inherit nothing.
void test_party_facts() {
  Asm a;
  const auto dialog = [&](int character) { a.raw({0xE3, 0x80 + character, 0x01, 0x00, 0x00}); };
  const u16 talk = a.here();
  a.raw({0x98}).word(V(0)).word(I(20));
  const u16 not_slot1 = a.if_jump(V(0), 0, 1);
  dialog(20);
  a.patch(not_slot1, a.here());
  a.raw({0x98}).word(V(1)).word(I(21));
  const u16 not_found = a.if_jump(V(1), 4, 0);
  dialog(21);
  a.patch(not_found, a.here());
  a.raw({0x99}).word(V(2)).word(I(1));
  a.set(V(2), 22);
  const u16 not_22 = a.if_jump(V(2), 0, 22);
  dialog(22);
  a.patch(not_22, a.here());
  a.stop();
  const u16 touch = a.here();
  a.raw({0x99}).word(V(3)).word(I(1));
  const u16 other = a.if_jump(V(3), 0, 23);
  const u16 to_meet = a.raw({0x01}).here();
  a.word(0);
  a.patch(other, a.here());
  a.patch(to_meet, a.here());
  dialog(23);
  a.raw({0x7B}).word(I(24));
  dialog(24);
  a.run_blocking(1, 5);
  a.stop();
  const u16 cycle_a = a.here();
  dialog(25);
  a.run_blocking(1, 7).stop();
  const u16 cycle_b = a.here();
  dialog(25);
  a.run_blocking(1, 6).stop();
  const u16 shared = a.here();
  dialog(26);
  a.stop();
  const u16 item = a.here();
  const u16 skip = a.raw({0x94}).word(I(26)).here();
  a.word(0);
  a.run_blocking(1, 8);
  a.patch(skip, a.here());
  a.run_blocking(1, 9).stop();
  // SET_ES6 1: a shown key item may start entity 0's item slot.
  const u16 init = a.here();
  a.raw({0xAE, 0x01}).stop();
  const RoomScanResult result = scan_script(
      make_module(a, {{{0, init}, {2, talk}, {3, touch}, {4, item}}, {{5, cycle_a}, {6, cycle_a}, {7, cycle_b}, {8, shared}, {9, shared}}}),
      true);
  CHECK(unchecked_characters(result) == (std::vector<int>{21, 22, 23, 24, 25, 26}));
}

// Slot 4 is the engine's only with SET_ES6 1 on the entity (a shown key item); otherwise only RUN_SCRIPT starts it. Entity 0's slot 4
// (a prop put on character 40) started by entity 1's talk behind IF_IN_PARTY 40: checked. Entity 2's slot 4 (character 41) that
// nothing starts, and the RUN_SCRIPT in it (entity 3's slot 5, character 42): never run. Entity 4's slot 4 (character 43) with
// SET_ES6 1 in its INIT: the engine may start it. A RUN_SCRIPT through Serge reaches a party entity's slot (character 44).
void test_item_slot() {
  Asm a;
  const auto dialog = [&](int character) { a.raw({0xE3, 0x80 + character, 0x01, 0x00, 0x00}); };
  const u16 prop_40 = a.here();
  dialog(40);
  a.stop();
  const u16 talk = a.here();
  const u16 without_40 = a.raw({0x94}).word(I(40)).here();
  a.word(0);
  a.run_blocking(0, 4);
  a.patch(without_40, a.here());
  a.run_blocking(0x80, 14);
  a.stop();
  const u16 dead = a.here();
  dialog(41);
  a.run_blocking(3, 5).stop();
  const u16 started_by_dead = a.here();
  dialog(42);
  a.stop();
  const u16 item_init = a.here();
  a.raw({0xAE, 0x01}).stop();
  const u16 shown = a.here();
  dialog(43);
  a.stop();
  // A party entity's slot 14, started through Serge (0x80) by entity 1's talk: reachable (character 44).
  const u16 pc_init = a.here();
  a.raw({0x0E, 0x00, 0x00}).stop();
  const u16 pc_scene = a.here();
  dialog(44);
  a.stop();
  const RoomScanResult result = scan_script(make_module(a, {{{4, prop_40}},
                                                            {{2, talk}},
                                                            {{4, dead}},
                                                            {{5, started_by_dead}},
                                                            {{0, item_init}, {4, shown}},
                                                            {{0, pc_init}, {14, pc_scene}}}),
                                            true);
  CHECK(unchecked_characters(result) == (std::vector<int>{43, 44}));
  int unreachable = 0;
  for (const CharRef& ref : result.char_refs)
    if (!ref.reachable) ++unreachable;
  CHECK_EQ(unreachable, 2);
}

// The limits of reachability. Entity 0's INIT sets it up as a party slot or as an NPC by a variable: not certainly a party entity, so
// the engine may start its talk slot itself, and the check at the RUN_SCRIPT that also starts it does not cover it (45). A walk that
// runs off the end of the code may hide a RUN_SCRIPT: every slot counts as reachable then (47, in a slot nothing starts).
void test_reachability_limits() {
  Asm a;
  const u16 init = a.here();
  const u16 to_npc = a.if_jump(0x140, 0, 1);
  a.raw({0x0E, 0x00, 0x00}).stop();
  a.patch(to_npc, a.here());
  a.raw({0x0F, 0x00, 0x80}).stop();
  const u16 talk = a.here();
  a.raw({0xE3, 0x80 + 45, 0x01, 0x00, 0x00}).stop();
  const u16 starter = a.here();
  const u16 without_45 = a.raw({0x94}).word(I(45)).here();
  a.word(0);
  a.run_blocking(0, 2);
  a.patch(without_45, a.here());
  a.stop();
  // Entity 2: two tests that both jump to SETUP_PC; the paths meet there with no common test, yet with both false the INIT stops
  // without it. Not certain either: its talk slot (48) is the engine's too.
  const u16 init_joined = a.here();
  const u16 first = a.if_jump(0x142, 0, 1);
  const u16 second = a.if_jump(0x144, 0, 1);
  a.stop();
  a.patch(first, a.here());
  a.patch(second, a.here());
  a.raw({0x0E, 0x00, 0x00}).stop();
  const u16 talk_joined = a.here();
  a.raw({0xE3, 0x80 + 48, 0x01, 0x00, 0x00}).stop();
  const u16 starter_joined = a.here();
  const u16 without_48 = a.raw({0x94}).word(I(48)).here();
  a.word(0);
  a.run_blocking(2, 2);
  a.patch(without_48, a.here());
  a.stop();
  const RoomScanResult maybe_party = scan_script(
      make_module(a, {{{0, init}, {2, talk}}, {{2, starter}, {3, starter_joined}}, {{0, init_joined}, {2, talk_joined}}}), true);
  CHECK(unchecked_characters(maybe_party) == (std::vector<int>{45, 48}));

  Asm b;
  const u16 unstarted = b.here();
  b.raw({0xE3, 0x80 + 47, 0x01, 0x00, 0x00}).stop();
  const u16 tail = b.here();
  b.raw({0xE3, 0x80 + 46, 0x01, 0x00, 0x00});
  const RoomScanResult cut = scan_script(make_module(b, {{{2, tail}, {5, unstarted}}}), true);
  CHECK(unchecked_characters(cut) == (std::vector<int>{46, 47}));
}

// A copy of a party slot read is the same read: V5 = PARTY_MEMBER_1 (variable 0x0E) compared with 12 checks 12 (hid_b06f's shape);
// V6 copied from an ordinary variable and compared with 13 checks nothing.
void test_party_var_copy() {
  Asm a;
  const u16 talk = a.here();
  a.raw({0x10}).word(V(5)).word(0x0E).raw({0x00});
  const u16 not_12 = a.if_jump(V(5), 0, 12);
  a.raw({0xE3, 0x80 + 12, 0x01, 0x00, 0x00});
  a.patch(not_12, a.here());
  a.raw({0x10}).word(V(6)).word(V(7)).raw({0x00});
  const u16 not_13 = a.if_jump(V(6), 0, 13);
  a.raw({0xE3, 0x80 + 13, 0x01, 0x00, 0x00});
  a.patch(not_13, a.here());
  a.stop();
  const RoomScanResult result = scan_script(make_module(a, {{{2, talk}}}), true);
  CHECK(unchecked_characters(result) == (std::vector<int>{13}));
}

// A scene that already ran: entity 0's idle addresses character 50, then parks on STOP_EXEC. With its record parked the reference is
// left out; entity 1 does the same with 51 but its talk slot runs KILL_ALL_SCRIPTS (resettable: kept); entity 2's INIT runs SETUP_PC
// (a party entity the host relinks: kept).
void test_parked_scene() {
  Asm a;
  const auto scene = [&](int character) {
    const u16 at = a.here();
    a.raw({0xE3, 0x80 + character, 0x01, 0x00, 0x00}).raw({0x3B});
    return at;
  };
  const u16 idle_0 = scene(50);
  const u16 idle_1 = scene(51);
  const u16 reset = a.here();
  a.raw({0x04});
  const u16 pc_init = a.here();
  a.raw({0x0E, 0x00, 0x00}).stop();
  const u16 idle_2 = scene(52);
  const RoomScanResult result =
      scan_script(make_module(a, {{{1, idle_0}}, {{1, idle_1}, {2, reset}}, {{0, pc_init}, {1, idle_2}}}), true);
  CHECK(!result.entities[0].resettable);
  CHECK(result.entities[1].resettable);
  CHECK(result.entities[2].resettable);
  CHECK(unchecked_characters(result) == (std::vector<int>{50, 51, 52}));
  const auto all_parked = [](int, int slot) { return slot == 1; };
  CHECK(unchecked_characters(result, {}, {}, {}, all_parked) == (std::vector<int>{51, 52}));
  // Not parked yet (the scene still to come): kept.
  CHECK(unchecked_characters(result, {}, {}, {}, [](int, int) { return false; }) == (std::vector<int>{50, 51, 52}));
  // A room whose walk stopped short (code that runs off the end): a reset op may be unseen, so parked scenes are not trusted.
  Asm b;
  const u16 parked_scene = b.here();
  b.raw({0xE3, 0x80 + 53, 0x01, 0x00, 0x00}).raw({0x3B});
  const u16 tail = b.here();
  b.raw({0x3A});
  const RoomScanResult cut = scan_script(make_module(b, {{{1, parked_scene}, {2, tail}}}), true);
  CHECK(cut.walk_cut);
  CHECK(unchecked_characters(cut, {}, {}, {}, all_parked) == (std::vector<int>{53}));
}

// The stay filter reads how the room writes a variable, bit by bit: a scene behind "not seen" (bit 1 of 0x120 clear) that sets the
// bit (30), a line behind bit 10 of a word the room writes only bit 3 of (31), one behind bit 2 that the room sets (32), one behind
// bit 0 clear that the room clears again (33), and one behind a value no literal the room writes passes (34).
void test_stay_filter_bits() {
  Asm a;
  const auto dialog = [&](int character) { a.raw({0xE3, 0x80 + character, 0x01, 0x00, 0x00}); };
  const u16 scene = a.here();
  const u16 to_scene = a.jump_if_bit_clear(0x120 << 4 | 1);
  a.stop();
  a.patch(to_scene, a.here());
  dialog(30);
  a.set_var_bit(0x120 << 4 | 1).stop();
  const u16 other_word = a.here();
  const u16 not_10 = a.if_jump(0x122, 6, 0x400);
  dialog(31);
  a.patch(not_10, a.here());
  a.set_bit(0x122, 3).stop();
  const u16 set_later = a.here();
  const u16 not_2 = a.if_jump(0x124, 6, 4);
  dialog(32);
  a.patch(not_2, a.here());
  a.set_var_bit(0x124 << 4 | 2).stop();
  const u16 cleared = a.here();
  const u16 to_clear = a.jump_if_bit_clear(0x126 << 4);
  a.stop();
  a.patch(to_clear, a.here());
  dialog(33);
  a.raw({0x72}).word(0x126 << 4).raw({0x80}).stop();
  const u16 value = a.here();
  const u16 not_7 = a.if_jump(0x128, 0, 7);
  dialog(34);
  a.patch(not_7, a.here());
  a.set(0x128, 3).stop();
  // Bit 15 clear, read signed (the IF_JUMP mask 0x8000 is -32768), which the room clears again (35); a value copied from another
  // variable, which may be anything when other scripts write that one (36).
  const u16 sign_bit = a.here();
  const u16 bit_15 = a.if_jump(0x12A, 6, 0x8000);
  a.stop();
  a.patch(bit_15, a.here());
  dialog(35);
  a.raw({0x16}).word(0x12A).word(15).raw({0x40}).stop();
  const u16 copied = a.here();
  a.set(0x130, 1);
  a.raw({0x10}).word(0x12C).word(0x130).raw({0x00});
  const u16 not_copied_2 = a.if_jump(0x12C, 0, 2);
  dialog(36);
  a.patch(not_copied_2, a.here());
  a.stop();
  // A test of -1 on a variable read unsigned (65535 passes it in the VM), never written by the room (37).
  const u16 minus_one = a.here();
  const u16 not_minus_one = a.if_jump(0x132, 0, -1);
  dialog(37);
  a.patch(not_minus_one, a.here());
  a.stop();
  const RoomScanResult result = scan_script(
      make_module(a, {{{1, set_later}, {2, scene}, {3, other_word}}, {{2, cleared}, {3, value}}, {{1, minus_one}, {2, sign_bit}, {3, copied}}}),
      true);
  CHECK(unchecked_characters(result) == (std::vector<int>{30, 31, 32, 33, 34, 35, 36, 37}));
  CHECK(unchecked_characters(result, [](int) { return 0; }) == (std::vector<int>{30, 32, 33, 35, 36}));
  CHECK(unchecked_characters(result, [](int var) { return var == 0x132 ? 0xFFFF : 0; }) == (std::vector<int>{30, 32, 33, 35, 36, 37}));
  // The scene seen on an earlier visit (the bit set when the room loaded), bit 0 of 0x126 and bit 15 of 0x12A set: the room never
  // clears the first, so its scene is over; it clears the others.
  const auto seen = [](int var) { return var == 0x120 ? 2 : var == 0x126 ? 1 : var == 0x12A ? -32768 : 0; };
  CHECK(unchecked_characters(result, seen, {}, seen) == (std::vector<int>{32, 33, 35, 36}));
  // Seen during this visit: the test passed when the room loaded, and a loop it started may still address the member.
  CHECK(unchecked_characters(result, seen, {}, [](int) { return 0; }) == (std::vector<int>{30, 32, 33, 35, 36}));
}

void test_helpers() {
  CHECK(give_class(0) == GiveClass::None);
  CHECK(give_class(0x40) == GiveClass::Item);
  CHECK(give_class(0x261) == GiveClass::Element);
  CHECK(give_class(0x400) == GiveClass::None);
  CHECK(give_class(0x43F) == GiveClass::KeyItem);
  CHECK(give_class(0x440) == GiveClass::None);
  CHECK_EQ(give_count(0x261), 5);
  CHECK_EQ(give_count(0x26B), 5);
  CHECK_EQ(give_count(0x26C), 1);
  const StoryRange range = story_range({Cond{Subject::Var, 0, Cmp::Gt, 36}, Cond{Subject::Var, 0, Cmp::Le, 100},
                                        Cond{Subject::Var, 0x88, Cmp::Lt, 5}});
  CHECK_EQ(range.lo, 37);
  CHECK_EQ(range.hi, 100);
  const ScanFlag bit{0x198, 3, 0};
  CHECK(bit.is_set([](int var) { return var == 0x198 ? 0x0008 : 0; }));
  CHECK(!bit.is_set([](int var) { return var == 0x198 ? 0x0004 : 0; }));
  const ScanFlag value{0x152, -1, 9};
  CHECK(value.is_set([](int) { return 9; }));
  CHECK(!ScanFlag{}.is_set([](int) { return 0xFFFF; }));
  CHECK(cond_text(Cond{Subject::Var, 0, Cmp::Ge, 40}) == "story>=40");
  CHECK(cond_text(Cond{Subject::Var, 0x88, Cmp::NoBit, 512}) == "$0088!&512");
  CHECK(flag_text(bit) == "$0198.3");
}

}  // namespace

int main() {
  test_chest();
  test_battles_and_pruning();
  test_flag_in_other_script();
  test_held_buttons();
  test_unchecked_characters();
  test_party_facts();
  test_item_slot();
  test_reachability_limits();
  test_parked_scene();
  test_party_var_copy();
  test_stay_filter_bits();
  test_helpers();
  if (failures) {
    std::printf("%d failure(s)\n", failures);
    return 1;
  }
  std::printf("script_scan: all passed\n");
  return 0;
}
