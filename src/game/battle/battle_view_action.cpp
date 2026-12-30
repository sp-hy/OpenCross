// BattleView: replaying the rules' ActionEvents with the models' animation-sequence scripts.
//
// One player command / enemy turn = one Act. Weapon: the actor runs its S5 entry 2 (approach: turn, run clip, MoveS to the target), then its
// atk script (entry 0, variant 0) once per hit with a = strength and b = hand toggle, whose React op starts the target's reaction
// (the ATTACKER's atk table, variant 7, run on the target model; CallDamage inside it makes the number appear), then S5 entry 3 (return).
// Element: kCastLead ticks after the confirm the charge starts (S5 entry 5 cast pose, the chant, the
// colour's "ch0N" charge pack with its own cameras ch10..ch13); its op 0x41 hands over to the element pack, whose ops
// start the release (0x4F -> S5 entry 6), the target reactions (0x46 -> the pack's 0x1A table, variant 7) and CallDamage (0x47). Without a
// pack: entry 6 + the 4 + 6k stagger. Defend: block clip. Run: S5 entry 7.
#include "game/battle/battle_view.h"
#include "game/cheats.h"
#include "game/battle/battle_view_util.h"

#include <algorithm>
#include <cmath>
#include <cstdlib>
#include <cstring>
#include <format>
#include <iterator>

#include "core/log.h"
#include "import/text.h"

namespace oc::game {

using namespace bv;

// ----------------------------------------------------------------------------------------------------------- update
void BattleView::set_route_trace(std::vector<std::string>* lines, const u64* tick) {
  rtrace_ = lines;
  rtrace_tick_ = tick;
  if (!lines) {
    bseq::Vm::sink = nullptr;
    return;
  }
  bseq::Vm::sink = [this](const bseq::Vm& vm, const bseq::Table* table, int pc, const s16* words, int len) {
    if (!rtrace_) return;
    int unit = &vm == &pa_.vm ? battle::kUnits : -1;
    for (int i = 0; i < battle::kUnits && unit < 0; ++i)
      if (&vis_[static_cast<size_t>(i)].vm == &vm) unit = i;
    std::string line = std::format("a {} {} {} {}", *rtrace_tick_, unit, trace_table_name(table), pc);
    for (int k = 0; k < len; ++k) line += std::format(" {}", words[k]);
    rtrace_->push_back(std::move(line));
  };
}

std::string BattleView::trace_table_name(const bseq::Table* table) const {
  if (!table) return "?";
  if (fx_pack_) {
    if (table == &fx_pack_->anim) return "pack:anim";
    for (const auto& [tag, pack_table] : fx_pack_->tables)
      if (table == &pack_table) return "pack:" + tag;
  }
  for (const auto& [stem, sc] : model_cache_.scripts)
    if (sc && table == &sc->s5) return "s5:" + stem;
    else if (sc && table == &sc->atk) return "atk:" + stem;
  if (table == &model_cache_.fallback_atk) return "atk:fallback";
  if (table == &pa_.own_table) return "own";
  return "?";
}

void BattleView::trace_seq(std::string_view seq, const assets::SeqCmd& cmd) {
  if (!rtrace_) return;
  std::string line = std::format("s {} {} {} {}", *rtrace_tick_, seq.empty() ? std::string("?") : std::string(seq), cmd.offset, cmd.op);
  line += ' ';
  for (u8 byte : cmd.data) line += std::format("{:02x}", byte);
  if (cmd.data.empty()) line += '-';
  rtrace_->push_back(std::move(line));
}

const char* BattleView::action_phase_name(int phase) {
  static constexpr const char* kNames[] = {"none", "approach", "hit", "return", "cast", "release", "run", "swap", "settle"};
  return phase >= 0 && phase < static_cast<int>(std::size(kNames)) ? kNames[phase] : "?";
}

bool BattleView::route_idle() const {
  if (!battle_ || ui_ == Ui::Intro || finish_ != Finish::None || dbg_.cast_element > 0 || dbg_.weapon >= 0) return false;
  if (!queue_.empty() || act_.phase != Act::Phase::None || !pending_.empty() || script_busy() || cast_handover_ > 0) return false;
  for (int i = 0; i < battle::kUnits; ++i)
    if (bunit(i).present && vis_[static_cast<size_t>(i)].spawn && vis_[static_cast<size_t>(i)].vm.running()) return false;
  return true;
}

void BattleView::update(float dt, const platform::Input& in) {
  // The pause screen: nothing ticks (battle_view.h set_paused).
  if (paused_) return;
  if (trans_wait_ || trans_run_) update_transition(dt);
  // The transition holds the battle (the field freeze).
  if (!battle_ || trans_run_ || trans_wait_) return;
  time_ += dt;
  // Dev: OC_DEV_VAR="0x448=1,..." writes script variables (byte offsets) once, after the slot-0 init pass: Fire Dragon
  // 453's damage budget (var 0x448, init = the unit's HP) at 1 makes the first hit start the henshin: `OC_DEV_VAR=0x448=1 opencross battleview 453`.
  if (const char* dv = std::getenv("OC_DEV_VAR"); (dv || std::getenv("OC_DEV_CHIST")) && !dev_var_done_ && brain_.vm()) {
    dev_var_done_ = true;
    for (std::string rest(dv ? dv : ""); !rest.empty();) {
      const size_t comma = rest.find(','), equals = rest.find('=');
      if (equals != std::string::npos && equals < comma) brain_.vm()->set_var(static_cast<int>(std::strtol(rest.c_str(), nullptr, 0)), std::atoi(rest.c_str() + equals + 1));
      rest = comma == std::string::npos ? std::string() : rest.substr(comma + 1);
    }
    // OC_DEV_CHIST="5,4,1,6,3,2,7": the colour history entries (colour + 1) as if those casts had been made, oldest first (op AE's true-ending test).
    if (const char* history = std::getenv("OC_DEV_CHIST"))
      for (std::string rest(history); !rest.empty();) {
        const size_t comma = rest.find(',');
        brain_.vm()->note_cast_colour(std::atoi(rest.c_str()) - 1);
        rest = comma == std::string::npos ? std::string() : rest.substr(comma + 1);
      }
  }
  // No cheat or debug invincibility reaches a versus battle.
  if (!versus_) {
    battle_->set_invincible(dbg_.inv_party, dbg_.inv_enemies);
    battle_->set_cheats(battle_cheats());
  }
  const auto st = stepper_.advance(static_cast<double>(dt));
  // The ticks see the stepper's remainder as before (fx attach / skin reads of alpha_).
  alpha_ = tick_alpha_;
  const int casts = fx_casts_;
  for (int i = 0; i < st.ticks; ++i) tick();
  // The pack builds under way step once per video frame, however many ticks the frame ran; not in a frame that started a pack (the charge,
  // the hand-over), which has work enough of its own.
  if (fx_casts_ == casts) fx_prefetch_step();
  tick_alpha_ = st.alpha;
  alpha_ = fx_slow_alpha(st.alpha);
  for (LogLine& line : log_) line.ttl -= dt;
  std::erase_if(log_, [](const LogLine& line) { return line.ttl <= 0; });
  if (ui_ == Ui::Result) result_age_ += dt;

  // The menu's hand-over steps after a PC's element command hold the next menu (not the end of a finished battle).
  const bool handing_over = cast_handover_ > 0 && battle_->outcome() == battle::Outcome::Ongoing;
  auto presenting = [&] { return !queue_.empty() || act_.phase != Act::Phase::None || !pending_.empty() || script_busy() || handing_over; };
  versus_pump(st.ticks, !presenting());
  const bool busy = presenting();
  // Dev (route battle_dash): every grid cell of PC 0 = element <id>, the other enemies down, the last one at 1 HP when an element is confirmed.
  if (const char* re = std::getenv("OC_ROUTE_ELEM"); re && !route_elem_done_ && !versus_) {
    route_elem_done_ = true;
    if (std::getenv("OC_ROUTE_GAUGE")) bunit_mut(0).gauge = bunit(0).gauge_max;
    for (int cell = 0; cell < data::kGridCells; ++cell) if (bunit(0).cells[static_cast<size_t>(cell)] & 0x3FFF) bunit_mut(0).cells[static_cast<size_t>(cell)] = static_cast<u16>(std::atoi(re));
    for (int i = battle::kPcSlots + 1; i < battle::kUnits; ++i) if (bunit(i).present) { bunit_mut(i).hp = 0; bunit_mut(i).lo |= battle::st::kKO; }
  }
  // Dev: the harness action waits for the spawn scripts (S5 entry 8, start_spawn) - the first command of a real battle comes after them; an
  // action at tick 2 would cut Serge's entry 8 while the model is still hidden, leaving him invisible for the whole fight.
  bool spawning = false;
  for (int i = 0; i < battle::kUnits; ++i) spawning = spawning || (bunit(i).present && vis_[static_cast<size_t>(i)].spawn && vis_[static_cast<size_t>(i)].vm.running());
  if (preview_element_ > 0) preview_tick(busy || spawning, dt);
  // A Debug tab cast is dropped in a versus battle.
  if (versus_) dbg_.cast_element = 0, dbg_.weapon = -1;
  // Dev: a pending harness cast does not wait for a button on the scene's script windows.
  if (dbg_.cast_element > 0 && ui_ != Ui::Intro) smsg_input(true);
  // Dev: ocbattleview --cast / --ecast / --weapon.
  if ((dbg_.cast_element > 0 || dbg_.weapon >= 0) && ui_ != Ui::Intro && !busy && !spawning && finish_ == Finish::None) {
    const int el = dbg_.cast_element, weapon = dbg_.weapon;
    dbg_.cast_element = 0;
    dbg_.weapon = -1;
    ++debug_actions_;
    // Dev: OC_GHOST="u:flag,..." sets the script ghost word of those units before the cast (1 = off-stage, 0 = shown), so a ghost-pair scene's
    // harness cast starts from the state a real script run would have reached (scene 431: Bunyip's two forms, u3 hidden / u4 shown).
    if (const char* ghost_env = std::getenv("OC_GHOST"); ghost_env && brain_.vm())
      for (std::string rest(ghost_env); !rest.empty();) {
        const size_t comma = rest.find(','), colon = rest.find(':');
        if (colon != std::string::npos && colon < comma) {
          const int gu = std::atoi(rest.c_str());
          const bool on = std::atoi(rest.c_str() + colon + 1) != 0;
          brain_.vm()->set_hidden(gu, on);
          if (gu >= 0 && gu < battle::kUnits) ghost_view_[static_cast<size_t>(gu)] = on;
        }
        rest = comma == std::string::npos ? std::string() : rest.substr(comma + 1);
      }
    // Dev: OC_DEV_FORM is the creature slot (-1 = own form).
    if (const char* form_env = std::getenv("OC_DEV_FORM"); form_env && el == 238) pending_form_ = std::atoi(form_env), pending_form_unit_ = std::max(0, dbg_.cast_actor);
    int first = -1;
    for (int i = battle::kPcSlots; i < battle::kUnits && first < 0; ++i)
      if (bunit(i).present && bunit(i).standing()) first = i;
    // Dev: OC_DEV_WTGT=<unit> aims the --weapon attack at that unit, OC_DEV_HP1=1 leaves it with 1 HP first (a scripted death / form-2 kill:
    // `OC_GHOST=3:1,4:0 OC_DEV_WTGT=4 OC_DEV_HP1=1 ocbattleview 431 --weapon 2`).
    if (weapon >= 0) {
      if (const char* wt = std::getenv("OC_DEV_WTGT"); wt && *wt) first = std::atoi(wt);
      // "owedK" = the K-th (0-based) enemy unit the AI scripts have marked with op 5C.
      if (const char* wt = std::getenv("OC_DEV_WTGT"); wt && !std::strncmp(wt, "owed", 4)) {
        int owed_index = std::atoi(wt + 4);
        first = -1;
        for (int i = battle::kPcSlots; i < battle::kUnits; ++i)
          if (bunit(i).present && brain_.death_owed(i) && owed_index-- == 0) first = i;
        log::info("deathtrace: owed unit {}", first);
      }
      if (first >= 0 && first < battle::kUnits && std::getenv("OC_DEV_HP1") != nullptr) bunit_mut(first).hp = 1;
      // Dev: OC_DEV_ONLY=1 also downs every other enemy unit (hp 0 + KO, no kill script), so the one kill ends the fight (victory check of a scripted death)
      if (first >= 0 && std::getenv("OC_DEV_ONLY") != nullptr)
        for (int i = battle::kPcSlots; i < battle::kUnits; ++i)
          if (i != first && bunit(i).present) bunit_mut(i).hp = 0, bunit_mut(i).lo |= battle::st::kKO;
    }
    if (weapon >= 0 && first >= 0) {
      battle_->do_pc_weapon_hit(dbg_.lead, first, weapon);
      // Reactions + the end test, as Battle::apply does after a command.
      battle_->finish_external_action();
      collect_events();
      ui_ = Ui::Wait;
    } else if (dbg_.cast_actor >= 0 && dbg_.cast_target >= 0 && static_cast<size_t>(el) < tables_->elements.size()) {
      // Debug tab: an explicit caster and target. An all-targets element (pgdat +4 bit 0x10) hits every present unit on the target's side that
      // the all-target cast mask allows.
      const int asked = dbg_.cast_actor, ct = dbg_.cast_target;
      dbg_.cast_actor = dbg_.cast_target = -1;
      const int ca = asked < battle::kUnits && ct < battle::kUnits && bunit(asked).present && bunit(ct).present ? dev_group_hint(asked, el) : -1;
      if (ca >= 0) {
        const battle::TargetSpec ts = battle::target_spec(tables_->elements[static_cast<size_t>(el)]);
        const bool pc_side = ct < battle::kPcSlots;
        // Party + enemies + all (elements 46 53 65 71 77 83 84 ...) is every unit of both sides (Serge faces the bounding-box midpoint
        // of all units, yaw 1024, and the charge camera frame follows).
        const bool both = ts.all && ts.party && ts.enemies;
        const int lo = both ? 0 : ts.all ? (pc_side ? 0 : battle::kPcSlots) : ct, hi = both ? battle::kUnits : ts.all ? (pc_side ? battle::kPcSlots : battle::kUnits) : ct + 1;
        bool ring = true;
        const u32 reach = battle_->cast_mask();
        // Dev: OC_CAST_PARTY=n limits a party-side all-targets cast to the first n PCs. With Serge alone (units 0, 3, 4, 5) a per-target
        // sequence loop (op 0x4D) runs once, and three times with the full party.
        static const int party_cap = std::getenv("OC_CAST_PARTY") ? std::atoi(std::getenv("OC_CAST_PARTY")) : 99;
        battle_->begin_external_action();
        // A cast the other side's trap holds is caught instead (ocbattleview --etrap / --ptrap).
        const bool caught = battle_->catch_in_trap(ca, el, 0, ct);
        for (int i = lo; i < hi && !caught; ++i) {
          if (!bunit(i).present) continue;
          if (i < battle::kPcSlots && i >= party_cap) continue;
          if (ts.all && i >= battle::kPcSlots && !(reach >> i & 1u)) continue;
          battle_->do_element(ca, el, 0, i, ring);
          ring = false;
        }
        battle_->set_group_hint(std::array<u8, 6>{0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF});
        // A kill by the Debug tab's cast ends the battle like any other.
        battle_->finish_external_action();
        collect_events();
        ui_ = Ui::Wait;
      }
    } else if (dbg_.enemy_cast && first >= 0 && static_cast<size_t>(el) < tables_->elements.size()) {
      // The enemy's own side for the party-side elements (party-only target spec), else the first PC.
      const battle::TargetSpec ts = battle::target_spec(tables_->elements[static_cast<size_t>(el)]);
      if (const int caster = dev_group_hint(first, el); caster >= 0) {
        battle_->begin_external_action();
        if (const int target = ts.party && !ts.enemies ? caster : 0; !battle_->catch_in_trap(caster, el, 0, target)) battle_->do_element(caster, el, 0, target, true);
        battle_->set_group_hint(std::array<u8, 6>{0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF});
        battle_->finish_external_action();
        collect_events();
        ui_ = Ui::Wait;
      }
    } else if (first >= 0 && static_cast<size_t>(el) < tables_->elements.size() && dev_group_hint(dbg_.lead, el) >= 0) {
      const battle::TargetSpec ts = battle::target_spec(tables_->elements[static_cast<size_t>(el)]);
      // ally: the party side.
      const bool ally = ts.party && !ts.enemies;
      const int lo = ally ? 0 : first, hi = ally || !ts.enemies ? battle::kPcSlots : battle::kUnits;
      // A double or triple tech is cast by every participant in the party, as from the menu (dev_group_hint above).
      battle_->begin_external_action();
      const bool caught = battle_->catch_in_trap(dbg_.lead, el, 0, lo);
      for (int i = lo; i < hi && !caught; ++i) {
        if (!bunit(i).present || (ts.ko_only ? bunit(i).standing() : !bunit(i).standing()) || (!ts.all && i != lo)) continue;
        battle_->do_element(dbg_.lead, el, 0, i, i == lo);
      }
      battle_->set_group_hint(std::array<u8, 6>{0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF});
      battle_->finish_external_action();
      collect_events();
      ui_ = Ui::Wait;
    }
    handle_input(in);
    apply_camera(alpha_);
    build_hud();
    return;
  }
  // The PC's turn is over: the menu passes on with SFX 0x16 (enemy actions that follow close the window again, tick_menu_entry). The
  // re-entry restarts the idle of the PC it goes to, or of the PC whose turn ended when nobody can take the menu; an attacker that keeps
  // its menu is not re-entered.
  if (turn_open_ && turn_over()) {
    turn_open_ = false;
    if (battle_->outcome() == battle::Outcome::Ongoing && finish_ == Finish::None) {
      const int pc = menu_pc_after();
      const bool kept = last_kind_ == battle::Command::Kind::Attack && pc >= 0 && pc == last_actor_;
      const bool reenter = !kept && (last_kind_ == battle::Command::Kind::Attack || last_kind_ == battle::Command::Kind::Element ||
                                     last_kind_ == battle::Command::Kind::Defend);
      if (const int restart = pc >= 0 ? pc : last_actor_; reenter && battle::is_pc_slot(restart)) start_idle(restart, true);
      if (reenter) hit_meter_reenter();
      begin_menu_entry(pc);
      if (pc >= 0 && !auto_) audio_.play_menu(0x16);
    }
  }
  if (ui_ != Ui::Intro && !busy && finish_ == Finish::None) {
    if (battle_->outcome() == battle::Outcome::Ongoing) {
      if (ui_ == Ui::Wait && engage_arrive_) {
        // approach act still owns the PC (handled by tick_action)
      } else if (ui_ == Ui::Wait && engaged_ && active_pc_ >= 0) {
        sync_shown();
        const bool more = can_act(active_pc_) && bunit(engaged_target_).standing() && !engaged_after_cast_;
        // A pick that waited for the hit's end starts on the tick the hit's action ends; with none the menu takes the buttons again.
        if (more && !start_waiting_hit()) {
          ui_ = Ui::Chain;
        } else if (!more) {
          engaged_after_cast_ = false;
          if (!bunit(engaged_target_).standing()) saved_pc_ = -1;
          begin_disengage();
        }
      } else if (ui_ == Ui::Wait && battle_->menu_locked()) {
        // Op AF: no command menu opens while the script lock is set (evt409 locks it until its first message is read).
      } else if (ui_ == Ui::Wait) {
        ui_ = Ui::Top;
        hit_box_ = false;
        top_cursor_ = 0;
        sync_shown();
        // The top menu reopens on the PC that attacked while it can still act - after its chain ends, an enemy turn in between or the
        // target's death; after an Element / Defend command (or when it cannot act) it goes to the next PC in slot order (actor + 1,
        // actor + 2, the actor itself last). -1 = nobody: handle_input settles / re-picks. A left HIT% menu names its PC (pass_pc_).
        const int passed = pass_pc_;
        const bool switched = pass_switch_;
        pass_pc_ = -1;
        pass_switch_ = false;
        assign_active_pc(passed >= 0 && can_act(passed) ? passed : menu_pc_after());
        if (cursor_memory_ && active_pc_ >= 0 && active_pc_ < battle::kPcSlots) top_cursor_ = top_mem_[active_pc_];
        if (switched && active_pc_ >= 0) {
          // A switch key in the HIT% menu: once the PC is home the menu passes on with SFX 0x16, the new PC's idle restarts and its
          // window opens again, also when the menu stays on the same PC.
          audio_.play_menu(0x16);
          start_idle(active_pc_, true);
          hit_meter_reenter();
          begin_menu_entry(active_pc_);
        } else {
          // Cross in the HIT% menu: its sound plays once the PC is home.
          if (passed >= 0) audio_.play_menu(6);
          // The first menu of the battle, or the PC the turn's end picked can no longer act: the window opens for this PC.
          if (active_pc_ >= 0 && active_pc_ != entry_pc_) begin_menu_entry(active_pc_);
        }
        if (const int retarget = std::exchange(companion_retarget_, -1);
            retarget >= battle::kPcSlots && active_pc_ >= 0 && can_act(active_pc_) && bunit(retarget).present && bunit(retarget).standing() && !untargetable(retarget)) {
          pending_cmd_ = {};
          pending_cmd_.actor = active_pc_;
          pending_cmd_.kind = battle::Command::Kind::Attack;
          tgt_mem_[active_pc_] = retarget;
          begin_engage(active_pc_, retarget);
        }
      }
      bool any = false;
      for (int i = 0; i < battle::kPcSlots; ++i) any = any || can_act(i);
      // Nobody can open a menu: let the rules run on (a versus battle's turns run on by themselves).
      if (!any && !versus_) {
        battle_->settle();
        collect_events();
      }
    } else if (wipe_hold_ > 0) {
      // The frozen-wipe hold counts down in tick().
    } else if (froze_ && presented_outcome() == battle::Outcome::Wiped) {
      froze_ = false;
      wipe_hold_ = kFrozenWipeHold;
    } else {
      begin_finish();
    }
  }
  handle_input(in);
  // The PC whose top menu has taken over gives up its guard, however the menu came to it; the idle script then drops the block pose.
  if (menu_live() && battle::is_pc_slot(active_pc_) && !battle_->menu_locked()) open_menu_now();
  sync_menu_facing();
  // HUD projections use the current camera.
  apply_camera(alpha_);
  build_hud();
}

// ------------------------------------------------------------------------------------------------------------ events
void BattleView::collect_events() {
  std::vector<battle::ActionEvent> ev = battle_->drain_events();
  for (battle::ActionEvent& event : ev) {
    map_event(event);
    if (!event.texts.empty()) float_after_.push_back(event);
    if (queue_.empty() || queue_.back().front().action != event.action) queue_.emplace_back();
    queue_.back().push_back(event);
  }
  for (battle::TextEvent text : battle_->take_stray_texts()) {
    text.unit = rules_unit(text.unit);
    float_text_event(text);
  }
  // The panel shows each event's own line when it is presented.
  for (const std::string& line : battle_->drain_log()) log::debug("battle: {}", line);
  // Battle-script presentation requests (pac_vm.h Event): presented by script_event when the rules emit them (the scripts run inside the
  // rules' turn, so a request shows when that turn is collected, not in step with the replay of its hits).
  for (const battle::pac::Event& event : brain_.drain_events()) {
    log::debug("battle script event {} unit {} a {} b {} vt {} seq {}", static_cast<int>(event.kind), event.unit, event.a, event.b, event.vt, event.seq);
    // The battle script's first run belongs to the command phase (after the bti / pli intro): its shot (ev01 ...) and window come after
    // the party intro, not over it: script_pump waits while Ui::Intro.
    script_stream_.push_back(event);
  }
}

void BattleView::begin_engage(int pc, int target) {
  act_ = Act{};
  act_.actor = pc;
  act_.targets = {target};
  engaged_target_ = target;
  engage_arrive_ = true;
  engage_interrupted_ = false;
  Visual& visual = vis_[static_cast<size_t>(pc)];
  audio_.activate(visual.sound_key);
  camera_.stop_sequences();
  camera_.set_bank(visual.scripts ? &visual.scripts->cam : &bank_);
  face_toward(pc, target);
  select_approach();
  act_.phase = Act::Phase::Approach;
  // The other game shows the run-up as well.
  if (versus_) {
    battle::Command engage;
    engage.kind = battle::Command::Kind::Engage;
    engage.actor = rules_unit(pc);
    engage.target = rules_unit(target);
    versus_apply(engage, true);
  }
  if (!(visual.scripts && visual.scripts->has_s5 && start_script(pc, &visual.scripts->s5, 2, 0, kApproach))) {
    visual.script_done = true;
    const float dist = approach_distance(pc, target);
    const Visual& target_visual = vis_[static_cast<size_t>(target)];
    const float dx = target_visual.x - visual.x, dz = target_visual.z - visual.z, length = std::max(1.0f, std::hypot(dx, dz));
    begin_move(pc, visual.x + dx / length * dist, visual.z + dz / length * dist, 30, false);
  }
  ui_ = Ui::Wait;
  // The HIT% box is up from the confirm; Accuracy Selection = Auto puts its cursor at the confirm and at each hit's start.
  hit_box_ = true;
  hit_queue_.clear();
  if (companion_active_) hit_meter_clear();
  chain_auto_cursor();
}

// The way home ends the camera's tasks first; a cancelled HIT% menu then starts the approach shot again for the hop, any other end of the turn
// leaves the pose to the menu camera. A visit whose last hit spent the stamina keeps the meter up through the hop, unless the target fell.
void BattleView::begin_disengage(bool approach_shot) {
  const int pc = active_pc_;
  const bool was_engaged = engaged_;
  engaged_ = false;
  engage_arrive_ = false;
  hit_box_ = false;
  hit_queue_.clear();
  hit_meter_drop_waiting();
  meter_tail_ = meter_tail_ && engaged_target_ >= 0 && bunit(engaged_target_).standing();
  if (pc < 0 || !act_.ev.empty() || act_.phase != Act::Phase::None) return;
  if (was_engaged) {
    end_camera_tasks();
    if (approach_shot) select_approach();
  }
  // A PC knocked out at its target (the poison step of its own hit) hops home all the same; the return script's end picks the
  // knocked-out pose from the death flag.
  act_.actor = pc;
  start_return();
  ui_ = Ui::Wait;
}

// The HIT% menu is up from the target confirm on, so its leave keys also work while the PC runs up to the target: the run stops where the PC
// stands and it hops home from there under the approach shot. The top menu opens once the PC is home, with SFX 6 for Cross or SFX 0x16 for
// a switch key (update).
void BattleView::leave_hit_menu(int pass) {
  pass_pc_ = pass == 0 ? active_pc_ : switch_target(pass);
  pass_switch_ = pass != 0;
  turn_open_ = false;
  saved_ok_ = false;
  if (engage_arrive_ && act_.phase == Act::Phase::Approach) {
    cut_script(active_pc_);
    vis_[static_cast<size_t>(active_pc_)].move.on = false;
    act_ = Act{};
    engaged_ = true;
  }
  begin_disengage(true);
  ui_ = Ui::Wait;
}

// A pick of the percentage menu: one hit at once, from where the PC stands. A hit the stamina cannot start (a PC without stamina cost whose
// stamina is below the hit's unfatigued cost) is dropped and the menu stays open. The box stays up while the hit runs, unless the hit
// leaves the stamina below 10, which ends the visit.
bool BattleView::chain_pick(int strength) {
  battle::Command cmd;
  cmd.kind = battle::Command::Kind::Attack;
  cmd.actor = active_pc_;
  cmd.target = engaged_target_;
  cmd.chain = {strength};
  if (!validate_command(cmd)) return false;
  execute(cmd);
  if (ui_ != Ui::Wait) return false;
  hit_box_ = bunit(active_pc_).stamina >= 10;
  meter_tail_ = !hit_box_;
  chain_auto_cursor();
  return true;
}

void BattleView::assign_active_pc(int pc) {
  if (companion_active_ && active_pc_ != pc) hit_meter_clear();
  active_pc_ = pc;
}

bool BattleView::start_waiting_hit() {
  while (!hit_queue_.empty()) {
    const int strength = hit_queue_.front();
    hit_queue_.erase(hit_queue_.begin());
    if (chain_pick(strength)) return true;
  }
  return false;
}

void BattleView::execute(const battle::Command& cmd) {
  std::string why;
  if (cmd.kind == battle::Command::Kind::Element) saved_pc_ = -1;
  if (std::getenv("OC_ROUTE_ELEM") && cmd.kind == battle::Command::Kind::Element) bunit_mut(cmd.target).hp = 1;
  if (!apply_command(cmd, &why)) {
    log_.push_back({import::utf8_to_u32("Cannot: " + why), 4.0f});
    battle_audit_note(std::format("apply refused: actor {} kind {} cell {} target {}: {}", cmd.actor, static_cast<int>(cmd.kind), cmd.cell, cmd.target, why));
    ui_ = Ui::Top;
    return;
  }
  // A versus battle's Dopplegang pick is the rules' command right after the cast; a cast that opened the pick without one keeps the form.
  const bool picked = pending_form_ != -2 && pending_form_unit_ == cmd.actor;
  if (versus_ && cmd.kind == battle::Command::Kind::Element && (picked || battle_->form_owed() == rules_unit(cmd.actor))) {
    battle::Command form;
    form.kind = battle::Command::Kind::Form;
    form.actor = rules_unit(cmd.actor);
    form.form = picked ? pending_form_ : -1;
    if (!versus_apply(form, true, &why)) log::warn("battle: Dopplegang pick refused: {}", why);
  }
  collect_events();
  // A confirmed command closes the system plate.
  plate_ = ScriptMsg{};
  chain_.clear();
  // The engaged PC keeps its menu while it can still act; otherwise update() picks the next PC (next_pc_after).
  assign_active_pc(cmd.actor);
  last_actor_ = cmd.actor;
  last_kind_ = cmd.kind;
  last_cell_ = cmd.cell;
  last_element_id_ = -1;
  if (cmd.kind == battle::Command::Kind::Element && cmd.cell >= 0 && cmd.actor >= 0 && cmd.actor < battle::kUnits) {
    last_element_id_ = cell_element(cmd.actor, cmd.cell);
  }
  turn_open_ = true;
  ui_ = Ui::Wait;
}

// The Dopplegang list: entry 0 = the caster's character, then every pool slot 0..255 whose bit is set, ascending, no dedupe (two slots
// may share a name, e.g. the two Dodo rows) - also the bits past the 220-row creature table (the pick refuses those). The debug flag
// lists the table's non-zero `val` rows instead (`OC_DOPPLE_SLOTS=debug`).
void BattleView::open_dopple() {
  dop_list_.assign(1, -1);
  for (const int slot : battle_->dopple_pool(versus_side_)) dop_list_.push_back(slot);
  dop_cur_ = dop_top_ = 0;
  // The scroll limit = 1 + (n8 - 11) - (n8 - 11) / 2 (C division), negative -> 0; n8 = the creature count in a BYTE, so all 256
  // pool bits wrap to 0 and the list cannot scroll (0 with 256 bits, 12 with 32).
  const int n8 = static_cast<int>(dop_list_.size() - 1) & 0xFF;
  dop_max_ = std::max(0, 1 + (n8 - 11) - (n8 - 11) / 2);
  dop_len_.clear();
  for (int k = 0; k < static_cast<int>(dop_list_.size()); ++k) dop_len_.push_back(static_cast<int>(dop_name(k).size()));
  dop_named_ = dop_typing_ = 0;
  dop_left_ = dop_len_.empty() ? 0 : dop_len_[0];
  // The info window and the target cursor show the caster while the list is open.
  tgt_mode_ = Tgt::Self;
  targets_.assign(1, active_pc_);
  target_cursor_ = 0;
  ui_ = Ui::Dopple;
}

// A form change: the Unit record is swapped by Battle::transform (in a versus battle the Form command did it); the model, scripts, sounds
// and weapon follow, the idle clip restarts.
void BattleView::apply_form(int unit, int form) {
  if (unit < 0 || unit >= player_slots() || (!versus_ && !battle_->transform(unit, form))) return;
  bind_unit_model(unit);
  form_show_unit_ = unit;
  Visual& visual = vis_[static_cast<size_t>(unit)];
  visual.script_pose = 1;
  if (visual.has_model) {
    visual.pose.play(1, 0);
    start_idle(unit);
    float hx = 0, hy = 0, hz = 0;
    // The height word of the new model.
    if (visual.pose.attach_now(14, 1.0f, hx, hy, hz) && -hy > 50.0f) visual.height = -hy;
  }
  trail_eye_reset(unit);
  log::info("battle: unit {} form -> {} ({})", unit, form, bunit(unit).name);
}

void BattleView::apply_pip_form(int unit) {
  if (unit < 0 || unit >= battle::kPcSlots) return;
  // The model is rebuilt but the unit keeps its hidden flag: the caster's anmseq hid it (op 0x1A at the `chng` start) while the pack's act0
  // figure stands in, so the unit stays hidden from the hide through the swap until the action ends (`form_show_unit_`).
  const bool hid = anm_hidden(unit);
  bind_unit_model(unit);
  anm_set_hidden(unit, hid);
  form_show_unit_ = unit;
  Visual& visual = vis_[static_cast<size_t>(unit)];
  visual.script_pose = 1;
  if (visual.has_model) {
    visual.pose.play(1, 0);
    start_idle(unit);
    float hx = 0, hy = 0, hz = 0;
    // The height word of the new model.
    if (visual.pose.attach_now(14, 1.0f, hx, hy, hz) && -hy > 50.0f) visual.height = -hy;
  }
  trail_eye_reset(unit);
  log::info("battle: tick {} unit {} form -> kind {:#x} ({})", tick_count_, unit, bunit(unit).kind, unit_model_stem(bunit(unit)));
}

void BattleView::bind_swapped_unit(int unit) {
  if (unit < 0 || unit >= battle::kPcSlots) return;
  const battle::Unit& unit_rec = bunit(unit);
  Visual& visual = vis_[static_cast<size_t>(unit)];
  visual.vm.stop();
  bind_unit_model(unit);
  if (visual.weapon)
    if (const data::GearRec* gear = tables_->gear_rec(unit_rec.eq.weapon_id)) visual.weapon_prism = gear->tier() == 5;
  // The leaver's display state goes with it: the HUD counts from the newcomer's own HP.
  visual.hp_disp = static_cast<float>(unit_rec.hp);
  visual.hp_shown = unit_rec.hp;
  visual.revive_hp = -1;
  visual.status_shown = unit_rec.lo;
  reset_bar_flashes(unit);
  visual.ko_shown = visual.ko_hit = visual.ko_reacted = visual.ko_resolved = visual.death_owed = false;
  visual.zero_hp_actions = 0;
  std::erase_if(float_labels_, [&](const FloatLabel& label) { return label.unit == unit; });
  std::erase_if(float_pending_, [&](const PendingLabel& pending) { return pending.unit == unit; });
  visual.flash = visual.flash_prev = 0.0f;
  visual.fade = visual.fade_prev = 1.0f;
  visual.script_pose = 1;
  trail_eye_reset(unit);
  anm_eye_arm(unit);
  // Run in from behind the spot, facing the enemies, fading in.
  visual.x = visual.home_x - visual.home_fx * kSwapRunFrom;
  visual.z = visual.home_z - visual.home_fz * kSwapRunFrom;
  visual.face_x = visual.pface_x = visual.home_fx;
  visual.face_z = visual.pface_z = visual.home_fz;
  visual.spawn = false;
  if (visual.has_model) visual.pose.play(3, 0);
  begin_move(unit, visual.home_x, visual.home_z, kSwapRunIn, true);
  anm_fade_in(unit, kSwapRunIn);
  log::info("battle: tick {} unit {} swapped in {} ({})", tick_count_, unit, unit_rec.name, unit_model_stem(unit_rec));
}

void BattleView::fx_form_phase(int phase) {
  log::debug("battle: hensin form phase {} (pending form {})", phase, pending_form_);
  // tumaru 0x181 or the action's end.
  if (pending_evolve_unit_ >= 0) {
    const int unit = pending_evolve_unit_;
    pending_evolve_unit_ = -1;
    apply_pip_form(unit);
    return;
  }
  // Phase 1 = hensin 0x181 (the swap), 2 = 0x182 / 0x183 or the action's end (the fallback).
  if (pending_form_ == -2) return;
  const int form = pending_form_, unit = pending_form_unit_;
  pending_form_ = -2;
  apply_form(unit, form);
}

void BattleView::fx_set_pose(int unit, int pose) {
  if (unit < 0 || unit >= battle::kUnits || !bunit(unit).present) return;
  Visual& visual = vis_[static_cast<size_t>(unit)];
  visual.script_pose = pose;
  // A running idle picks the word up; one that ran out stays on its last pose.
  if (visual.script_kind == kIdle && visual.vm.running()) start_idle(unit);
}

int BattleView::next_pc_after(int pc) const {
  if (pc < 0) pc = battle::kPcSlots - 1;
  for (int k = 1; k <= battle::kPcSlots; ++k) {
    const int slot = (pc + k) % battle::kPcSlots;
    if (can_act(slot)) return slot;
  }
  return -1;
}

int BattleView::menu_pc_after() const {
  if (last_actor_ >= 0 && last_kind_ == battle::Command::Kind::Attack && can_act(last_actor_)) return last_actor_;
  return next_pc_after(last_actor_ >= 0 ? last_actor_ : active_pc_);
}

std::string BattleView::route_menu() const {
  std::string out = menu_live() && battle::is_pc_slot(active_pc_) ? std::to_string(active_pc_) : std::string("-");
  out += ' ';
  for (int i = 0; i < battle::kPcSlots; ++i) out += battle_ && bunit(i).guard ? '1' : '0';
  return out;
}

std::string BattleView::route_hit_box() const {
  if (!battle_ || !battle::is_pc_slot(active_pc_)) return "- - - -";
  return std::format("{} {} {} {}", hit_box_shown() ? 1 : 0, chain_cursor_, hit_queue_.size(), bunit(active_pc_).stamina);
}

std::string BattleView::route_facing() const {
  std::string out;
  for (int i = 0; i < battle::kPcSlots; ++i) {
    const Visual& visual = vis_[static_cast<size_t>(i)];
    const int yaw = static_cast<int>(std::lround(std::atan2(-visual.face_x, -visual.face_z) * (4096.0f / (2.0f * kPi)))) & 0xFFF;
    out += (i ? " " : "") + (battle_ && bunit(i).present ? std::to_string(yaw) : std::string("-"));
  }
  return out;
}

// In the top command menu Right / Square / R1 pick the NEXT PC and Left / L1 the PREVIOUS one: the three slots are walked from active +- 1
// (wrapping 0..2) and the first that can act is taken (a character, no KO / blocking status 0x20304080, stamina > 9); the third candidate is the
// active PC itself = nobody else can act: the menu stays on it, with no sound. Either way the PC's idle restarts with its blend (a guarding
// PC's block pose plays again until its top menu takes over) and the menu entry starts again. A change also ends the camera's tasks, plays
// SFX 0x16 and restores the PC's cursor memory (the facing pass is sync_menu_facing). L1 / R1 in the attack target ring close the ring and
// do the same with SFX 6 in place of 0x16, played also when the menu stays on the PC; the camera's tasks end either way.
int BattleView::switch_target(int dir) const {
  for (int k = 1; k < battle::kPcSlots; ++k) {
    const int next = ((active_pc_ + (dir > 0 ? k : -k)) % battle::kPcSlots + battle::kPcSlots) % battle::kPcSlots;
    if (can_act(next)) return next;
  }
  return active_pc_;
}

void BattleView::switch_active_pc(int dir) {
  const bool ring = ui_ == Ui::Target && pending_cmd_.kind == battle::Command::Kind::Attack;
  if (!(ui_ == Ui::Top || ring) || active_pc_ < 0 || dir == 0 || engaged_) return;
  const int slot = switch_target(dir);
  if (ring) {
    audio_.play_menu(6);
    hdr_on_ = false;
    pending_cmd_.chain.clear();
    ui_ = Ui::Top;
  }
  if (ring || slot != active_pc_) end_camera_tasks();
  if (slot != active_pc_) {
    assign_active_pc(slot);
    top_cursor_ = cursor_memory_ ? top_mem_[slot] : 0;
    if (!ring) audio_.play_menu(0x16);
  }
  start_idle(slot, true);
  hit_meter_reenter();
  begin_menu_entry(slot);
}

bool BattleView::companion_press_row(int row) {
  if (!battle_ || row < 0 || row > 8) return false;
  if (ui_ != Ui::Top && ui_ != Ui::Chain && !(ui_ == Ui::Wait && hit_box_)) return false;
  companion_row_ = row;
  companion_ok_ = true;
  return true;
}

bool BattleView::companion_command(const battle::Command& cmd) {
  if (!battle_) return false;
  // Element from companion: mirror in-game cell confirm — open the target ring (do not auto-cast).
  // All-target rings show every candidate arrow; companion_set_target confirms.
  if (cmd.kind == battle::Command::Kind::Element && cmd.cell >= 0) {
    if (cmd.actor >= 0 && cmd.actor < battle::kPcSlots && can_act(cmd.actor)) assign_active_pc(cmd.actor);
    if (active_pc_ < 0 || !element_usable(active_pc_, cmd.cell)) {
      execute(cmd);
      return true;
    }
    const int id = cell_element(active_pc_, cmd.cell);
    pending_cmd_ = {};
    pending_cmd_.actor = active_pc_;
    pending_cmd_.kind = battle::Command::Kind::Element;
    pending_cmd_.cell = cmd.cell;
    // Creature list (0xEE): same as pad confirm — open Dopple, no target ring.
    if (id == 0xEE) {
      cell_ = cmd.cell;
      hdr_on_ = true;
      hdr_cell_ = cmd.cell;
      hdr_.reset((tick_count_ >> 2) & 3);
      open_dopple();
      return true;
    }
    // target_candidates() reads pending_cmd_ for the element's target_spec.
    if (target_candidates().empty()) return false;
    hdr_on_ = true;
    hdr_cell_ = cmd.cell;
    hdr_.reset((tick_count_ >> 2) & 3);
    end_camera_tasks();
    enter_target(target_mode(cmd.cell));
    return ui_ == Ui::Target;
  }
  execute(cmd);
  return true;
}

float BattleView::companion_unit_home_x(int i) const {
  if (i < 0 || i >= battle::kUnits || static_cast<size_t>(i) >= vis_.size()) return 0.0f;
  const size_t u = static_cast<size_t>(i);
  const bool menu_camera = (ui_ == Ui::Top || ui_ == Ui::Target || ui_ == Ui::Chain) && !cam_dynamic_;
  if (menu_camera || !companion_sx_ok_[u]) {
    const Visual& visual = vis_[u];
    companion_sx_[u] = cam_.right[0] * (visual.home_x - cam_.eye[0]) - cam_.right[1] * cam_.eye[1] + cam_.right[2] * (visual.home_z - cam_.eye[2]);
    companion_sx_ok_[u] = menu_camera;
  }
  return companion_sx_[u];
}

bool BattleView::companion_unit_hidden(int i) const {
  if (i < 0 || i >= battle::kUnits || static_cast<size_t>(i) >= vis_.size()) return true;
  const size_t u = static_cast<size_t>(i);
  const Visual& visual = vis_[u];
  // no model yet → companion may still list by rules presence
  if (!visual.has_model) return false;
  // A spell effect hides models for a moment; the companion's card of a living unit stays up through it.
  const battle::Unit& unit = bunit(i);
  const bool alive = unit.hp > 0 && unit.in_turn_order();
  const bool passing = alive && (fx_ != nullptr || act_.phase != Act::Phase::None);
  if (unplaced_[u] || (!alive && fx_hidden_[u]) || (!passing && anm_hidden(i))) return true;
  if (visual.fade <= 0.0f) return true;
  if (ghosted(i) && !entry_shown_[u]) return true;
  return false;
}

bool BattleView::companion_hp_float_visible(int unit) const {
  // CallDamage pops: kind 0 enemy dmg, 1 PC dmg, 2 heal (and panel hud lines of those kinds).
  for (const Pop& pop : pops_) {
    if (pop.unit != unit) continue;
    if (pop.kind == 0 || pop.kind == 1 || pop.kind == 2) return true;
  }
  // Floating-text path that also flies a number / damage digit.
  for (const FloatLabel& label : float_labels_) {
    if (label.unit == unit && (label.number != 0 || label.popped)) return true;
  }
  return false;
}

bool BattleView::companion_set_target(int unit) {
  if (!battle_ || unit < 0 || unit >= battle::kUnits || active_pc_ < 0) return false;
  if (ui_ == Ui::Target) {
    const auto at = std::find(targets_.begin(), targets_.end(), unit);
    if (at == targets_.end()) return false;
    if (tgt_mode_ == Tgt::Enemy || tgt_mode_ == Tgt::Ally) target_cursor_ = static_cast<int>(at - targets_.begin());
    companion_ok_ = true;
    return true;
  }
  if (hit_box_shown() && unit >= battle::kPcSlots) {
    if (unit == engaged_target_) return true;
    const bool run_up = ui_ == Ui::Wait && engage_arrive_;
    if (ui_ != Ui::Chain && !run_up) return false;
    if (!bunit(unit).present || !bunit(unit).standing() || untargetable(unit)) return false;
    companion_retarget_ = unit;
    leave_hit_menu(0);
    return true;
  }
  return false;
}

bool BattleView::companion_select_pc(int slot) {
  if (!battle_ || slot < 0 || slot >= battle::kPcSlots || active_pc_ < 0) return false;
  if (!can_act(slot)) return false;
  // HIT% box: same PC = Cancel/B (leave to top); other PC = named pass (like L1/R1 leave, but absolute slot).
  if (hit_box_shown()) {
    if (slot == active_pc_) return companion_back();
    const bool run_up = ui_ == Ui::Wait && engage_arrive_;
    const bool hit_running = (ui_ == Ui::Wait && !run_up) || !hit_queue_.empty();
    if (hit_running) return false;
    pass_pc_ = slot;
    pass_switch_ = true;
    turn_open_ = false;
    if (engage_arrive_ && act_.phase == Act::Phase::Approach) {
      cut_script(active_pc_);
      vis_[static_cast<size_t>(active_pc_)].move.on = false;
      act_ = Act{};
      engaged_ = true;
    }
    begin_disengage(true);
    ui_ = Ui::Wait;
    return true;
  }
  const bool ring = ui_ == Ui::Target && pending_cmd_.kind == battle::Command::Kind::Attack;
  if (!(ui_ == Ui::Top || ring) || engaged_) return false;
  if (slot == active_pc_) {
    // Target ring on the active PC with no ally/self targets: Cancel/B out of the ring.
    if (ring) return companion_back();
    return true;
  }
  if (ring) {
    audio_.play_menu(6);
    hdr_on_ = false;
    pending_cmd_.chain.clear();
    ui_ = Ui::Top;
  }
  end_camera_tasks();
  assign_active_pc(slot);
  top_cursor_ = cursor_memory_ ? top_mem_[slot] : 0;
  if (!ring) audio_.play_menu(0x16);
  start_idle(slot, true);
  begin_menu_entry(slot);
  return true;
}

void BattleView::begin_menu_entry(int pc) {
  entry_pc_ = pc;
  entry_age_ = 0;
  entry_ready_ = false;
  entry_live_ = -1;
}

// Once a tick: the window grows; then the menu state steps on and the top menu takes over, each on a tick when the menu is free (the
// actions in between hold both). An enemy action, running or next in the queue, closes the window: the entry starts again from the outline
// once it is over, with SFX 0x16 when the PC can act.
bool BattleView::enemy_turn_pending() const {
  return (act_.phase != Act::Phase::None && act_.actor >= battle::kPcSlots) || (!queue_.empty() && queue_.front().front().actor >= battle::kPcSlots);
}

void BattleView::tick_menu_entry() {
  if (entry_pc_ < 0) return;
  if (enemy_turn_pending()) {
    entry_age_ = 0;
    entry_ready_ = false;
    entry_live_ = -1;
    entry_chime_ = true;
    return;
  }
  if (entry_chime_ && can_act(entry_pc_) && battle_->outcome() == battle::Outcome::Ongoing && finish_ == Finish::None) {
    entry_chime_ = menu_chime_ = false;
    if (!auto_) audio_.play_menu(0x16);
  }
  if (entry_live_ >= 0) {
    entry_live_ = std::min(entry_live_ + 1, 2);
    return;
  }
  const bool free = ui_ == Ui::Top && active_pc_ == entry_pc_;
  if (entry_ready_) {
    if (free) {
      entry_live_ = 0;
      log::debug("battle: top menu takes over at tick {}", tick_count_);
    }
  } else if (entry_age_ < kEntryGrowTicks) {
    ++entry_age_;
  } else if (free) {
    entry_ready_ = true;
  }
}

bool BattleView::turn_over() const {
  if (ui_ != Ui::Wait || engaged_ || engage_arrive_ || cast_handover_ > 0) return false;
  if (!queue_.empty() && queue_.front().front().actor == last_actor_) return false;
  const bool defending = !act_.ev.empty() && act_.ev.front().kind == battle::ActionEvent::Kind::Defend;
  return act_.phase == Act::Phase::None || act_.actor != last_actor_ || defending;
}

// The facing of the units outside an action.
//  * Entering the top menu turns nobody home; the home pass belongs to the step after a PC's ELEMENT command (tick_action).
//  * While the target ring is open every cursor placement (opening, or a move) turns the active PC to the cursor unit (atan2 of the position
//    difference); the cursor on the PC itself gives the home facing byte. Dead units are skipped.
//    Cancelling back to the top menu does NOT run it (the PC keeps the cursor yaw).
void BattleView::sync_menu_facing() {
  const bool idle = act_.phase == Act::Phase::None && queue_.empty() && finish_ == Finish::None && !engage_arrive_;
  if (!idle || active_pc_ < 0 || !battle_) {
    menu_face_ui_ = ui_;
    tgt_face_unit_ = -2;
    return;
  }
  // Entering the top menu runs NO home pass: the home pass is the step AFTER AN ELEMENT COMMAND was issued; an attack and Defend only
  // re-enter the menu, and so do the L1 / R1 switch and the end of an enemy turn.
  // So a unit keeps the yaw an action gave it (the PC an enemy attacked stays turned to the attacker) until its own action ends (end_group)
  // or the step after a PC's element command sweeps everyone (tick_action).
  if (ui_ == Ui::Target && !targets_.empty()) {
    const int cursor_unit = targets_[static_cast<size_t>(std::clamp(target_cursor_, 0, static_cast<int>(targets_.size()) - 1))];
    if (cursor_unit != tgt_face_unit_ || menu_face_ui_ != Ui::Target) {
      tgt_face_unit_ = cursor_unit;
      Visual& active = vis_[static_cast<size_t>(active_pc_)];
      if (cursor_unit == active_pc_) {
        if (!active.ko_shown) {
          active.turn.on = false;
          active.face_x = active.pface_x = active.home_fx;
          active.face_z = active.pface_z = active.home_fz;
        }
      } else {
        active.turn.on = false;
        face_toward(active_pc_, cursor_unit);
      }
    }
  } else {
    tgt_face_unit_ = -2;
  }
  menu_face_ui_ = ui_;
  menu_face_pc_ = active_pc_;
}

// In the DYNAMIC target camera (toggled with Triangle) EVERY present unit is semi-transparent except the cursor unit; leaving the target menu
// (confirm, cancel, PC switch) clears the flag on all and unhides the living, non-ghost ones. The blend is the model's own ABR, set at unit
// load to ABR 0 = (B + F) / 2.
bool BattleView::dynamic_translucent(int unit) const {
  if (ui_ != Ui::Target || !cam_dynamic_ || targets_.empty()) return false;
  return unit != targets_[static_cast<size_t>(std::clamp(target_cursor_, 0, static_cast<int>(targets_.size()) - 1))];
}

void BattleView::sync_shown() {
  for (int i = 0; i < battle::kUnits; ++i) {
    const battle::Unit& unit = bunit(i);
    Visual& visual = vis_[static_cast<size_t>(i)];
    if (!unit.present) continue;
    visual.hp_shown = unit.hp;
    visual.revive_hp = -1;
    visual.status_shown = unit.lo;
    // Only the KO bit is a death on screen: a frozen unit stands, visible, in its held pose. A member knocked out by its save record has no
    // death flag and stands.
    const bool ko = !unit.in_turn_order() && !unit.record_ko;
    if (ko != visual.ko_shown) {
      visual.ko_shown = ko;
      if (!ko) visual.ko_hit = visual.ko_reacted = false, visual.zero_hp_actions = 0;
      // Re-pick the idle / KO pose (a KO no action shows: ocbattleview --ko). A KO an action resolved restarts nothing: the unit keeps its
      // clip (the poison step's KO restarted it at the resolve, begin_group).
      if (visual.script_done && visual.script_kind == kIdle && !visual.ko_resolved) start_idle(i);
    }
    visual.ko_resolved = false;
  }
}

}  // namespace oc::game
