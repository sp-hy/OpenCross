// The field -> battle hand-off (field A3 / C9): the field has faded to black; the BattleView runs on the field's party, then the
// result is handed back (rewards, HP, the game-over room). A versus battle takes the same path in and out with nothing of the save in it:
// no Relief Charm write, seed variable or party swap on the way in, no result, rewards, HP or BATTLE_RESULT on the way back.
// Retry battle (Cheats): the state each field battle starts from is kept; a wipe that would end the game asks first and can start the
// battle again from it.
#include "app/app.h"

#include <algorithm>
#include <array>
#include <chrono>
#include <cstdlib>
#include <format>
#include <string>

#include "battle/rng.h"
#include "battle/rules.h"
#include "battle/versus.h"
#include "core/log.h"
#include "game/game_session.h"
#include "platform/keymap.h"
#include "platform/paths.h"

namespace oc::app {

namespace {

// The Floating text addon, in field and versus battles alike: where each kind of floating text shows, and the labels' colours. Its labels
// are baked from RDE's fonts: off when played from the discs.
void floating_text_options(const features::Resolved& resolved, game::BattleView::StartOptions& bopt) {
  if (!resolved.enabled(features::kFloatingText) || platform::disc_mode()) return;
  for (size_t kind = 0; kind < bopt.float_text.size(); ++kind)
    bopt.float_text[kind] = static_cast<u8>(resolved.value(features::kFloatingText, game::bfloat::kKindKeys[kind]));
  bopt.hide_status_messages = resolved.value(features::kFloatingText, "HideStatusMessages") != 0;
  bopt.hide_steal_messages = resolved.value(features::kFloatingText, "HideStealMessages") != 0;
  bopt.hide_seal_messages = resolved.value(features::kFloatingText, "HideSealMessages") != 0;
  bopt.hide_guard_messages = resolved.value(features::kFloatingText, "HideGuardMessages") != 0;
  for (size_t tone = 0; tone < bopt.float_tones.size(); ++tone)
    bopt.float_tones[tone] = game::bfloat::swap_rb(static_cast<u32>(resolved.value(features::kFloatingText, game::bfloat::kToneKeys[tone])));
}

}  // namespace

data::CharNames App::char_names() { return {flow_ready ? &flow.machine().custom_names() : nullptr, &name_tables, lang}; }

FieldBattleArgs App::make_field_battle_args(const game::FieldWorld::BattleRequest& rq) {
  FieldBattleArgs battle_args;
  battle_args.rq = rq;
  // A versus battle: its carrier scene and stage, the sides it was given; the party argument is not used.
  if (versus_next) {
    battle_args.scene = tables_ok ? battle::versus_carrier_scene(tables, versus_next->battlefield) : -1;
    battle_args.bopt.flags = rq.flags;
    battle_args.bopt.battle_id = rq.battle_id;
    battle_args.bopt.battlefield = versus_next->battlefield;
    battle_args.bopt.versus = versus_next;
    floating_text_options(features, battle_args.bopt);
    return battle_args;
  }
  // Reproducible fights: the view reads its seed from this variable.
  if (config.debug_seed) {
    const std::string seed = std::to_string(config.debug_seed * 2654435761u + ++battle_counter * 40503u);
    _putenv_s("OC_BATTLE_SEED", seed.c_str());
  }
  if (tables_ok) {
    // The encounter's variant roll comes before the battle's generator starts: a stream of its own, derived from the battle seed so
    // seeded fights repeat their enemy group too.
    u32 seed = static_cast<u32>(std::chrono::steady_clock::now().time_since_epoch().count());
    if (const char* env = std::getenv("OC_BATTLE_SEED")) seed = static_cast<u32>(std::strtoul(env, nullptr, 10)) ^ 0x5CE7E5u;
    battle::GameRng rng(seed, tables.rng_table);
    battle_args.scene = battle::encounter_scene(rng, tables, rq.battle_id);
  }
  // Consumable stacks start the fight topped up from the element stock.
  if (tables_ok) game::restock_element_stacks(world.game_state(), tables);
  std::vector<battle::PartyMember> party;
  std::vector<int> battle_ids = world.party_chars();
  {  // Relief Charm: outside battle 0x3DD the relief member takes every battle slot holding Serge
    // A relief member who is no longer recruited is cleared first, as the field does when it leaves for a battle.
    save::SaveSlot& slot = world.game_state().slot;
    if (!slot.recruited(slot.relief())) slot.set_relief(-1);
    const int relief = slot.relief();
    if (rq.battle_id != 0x3DD && relief >= 0 && std::find(battle_ids.begin(), battle_ids.end(), relief) == battle_ids.end())
      for (int& id : battle_ids)
        if (id == 0) id = relief;
  }
  const data::CharNames names = char_names();
  if (tables_ok)
    for (int id : battle_ids) party.push_back(game::party_member_from_state(tables, flow_ready ? flow.game_state() : world.game_state(), id, &names));
  game::BattleView::StartOptions& bopt = battle_args.bopt;
  bopt.flags = rq.flags;
  // An id > 0x1FF plays the stage's 'boss' intro.
  bopt.battle_id = rq.battle_id;
  // The A3 / C9 battlefield operand picks the stage (battle/bg/bg_NN); the scene default applies only when it is out of range.
  bopt.battlefield = rq.field;
  if (tables_ok) {
    std::vector<int> ids;
    for (const battle::PartyMember& member : party) ids.push_back(member.char_id);
    const ui::GameState& gstate = flow_ready ? flow.game_state() : world.game_state();
    game::BattleSetup setup = game::battle_setup(tables, gstate, ids, static_cast<int>(gstate.slot.growth_progress()), &names);
    bopt.ng_plus = setup.ng_plus;
    bopt.growth = setup.growth;
    bopt.bench = std::move(setup.bench);
    bopt.dopple_mask = world.dopple_mask();
    bopt.saved_vars = world.battle_saved_vars();
    bopt.piggy_bank = world.vm().var(0x176);
    // The last Grand Slam picks; only a monster-party scene uses them.
    bopt.monster_party = world.monster_party();
    // The Lynx duel's room keeps the party member the third enemy becomes in this variable.
    bopt.duel_third = world.vm().var(0x1C8);
    // Party swap (a mod's mod.ini): with Reserve slots, the characters in them (slot order); with Reserve=0 every recruited character
    // outside the party that the party screen may show (not excluded by FE 60). NeedsTelePorter: no Swap before the Tele-Porter is owned.
    bopt.party_swap = features::party_swap_command(features, gstate.has_key_item(1));
    if (bopt.party_swap) {
      const auto benched = [&](int char_id) {
        return std::any_of(bopt.bench.begin(), bopt.bench.end(), [&](const battle::PartyMember& member) { return member.char_id == char_id; });
      };
      if (const int reserve_size = features.value(features::kPartySwap, "Reserve"); reserve_size > 0) {
        for (int char_id : gstate.reserve(reserve_size))
          if (char_id >= 0 && benched(char_id)) bopt.swap_reserve.push_back(char_id);
      } else {
        for (const battle::PartyMember& member : bopt.bench)
          if (gstate.available(member.char_id)) bopt.swap_reserve.push_back(member.char_id);
      }
    }
    floating_text_options(features, bopt);
    if (battle_args.scene == 0x1DD) {
      bopt.duel_names = game::duel_names(gstate, names);
      if (const int relief = gstate.slot.relief(); relief >= 0) bopt.duel_relief = relief;
    }
    randomize_battle(battle_args.scene, bopt);
  }
  battle_args.party = std::move(party);
  return battle_args;
}

// The load runs in slices of the frozen hold (the PS1 loads behind the white); the take-over frame then only finishes the start.
void App::field_battle_load_step() {
  if (!battle_ready) return;
  if (!fb_args) {
    fb_args = make_field_battle_args(world.peek_battle());
    if (fb_args->scene >= 0) battle.begin_load(fb_args->scene, fb_args->party, fb_args->bopt);
  }
  const bool loaded = fb_args->scene >= 0 && battle.load_step(3.0);
  // The battle 3D is drawn at the scene target's size: its effect targets are made one per frame once the load is done or the swirl's
  // first second has passed (they do not depend on the load, which can end only a few frames before the battle starts).
  if (fb_args->scene < 0 || config.ps1_res_graphics || !(loaded || fb_req_frames >= 60)) return;
  u32 tw = 0, th = 0;
  scene_extent(static_cast<float>(ctx.extent().width), static_cast<float>(ctx.extent().height), tw, th);
  battle.prepare_fx_targets(tw, th);
}

void App::start_field_battle() {
  // Read before take_battle() ends the intro.
  const int strip_clock = world.transition_main_clock();
  const game::FieldWorld::BattleRequest rq = world.take_battle();
  battle_flags = rq.flags;
  if (!fb_args) fb_args = make_field_battle_args(rq);
  FieldBattleArgs fa = std::move(*fb_args);
  fb_args.reset();
  const int scene = fa.scene;
  std::vector<battle::PartyMember> party = std::move(fa.party);
  const game::BattleView::StartOptions bopt = std::move(fa.bopt);
  if (battle_ready && scene >= 0 && battle.start(scene, std::move(party), bopt)) {
    // The field's last feed-back output (fb_rt[fb_cur]) is the 'previous output' of the battle's first frames: no black between the two.
    // The anchor is the last finished strip update's output.
    const render::TexRef fb_anchor = fb_flip_next ? fb_set[fb_cur] : fb_set[1 - fb_cur];
    battle.begin_transition(ctx, fb_last_n >= 0 && fb_anchor ? fb_anchor : render::TexRef{}, strip_clock);
    battle_in_field = true;
    battle_scene = scene;
    battle_story = rq.story;
    battle_tuning = bopt.enemy_tuning;
    ++battle_starts;
    versus_running = bopt.versus.has_value();
    versus_next.reset();
    if (versus_running) retry_point.reset();
    else take_retry_point(rq, scene);
    oc_achievements.battle_started();
    log::info("battle: field encounter id {:#x} -> scene {}{}", rq.battle_id, scene, versus_running ? " (versus)" : "");
    record_battle_start();
  } else if (bopt.versus) {
    log::warn("battle: could not start the versus battle (carrier scene {})", scene);
    versus_next.reset();
    finish_versus_battle();
  } else {
    log::warn("battle: could not start encounter id {:#x} (scene {}); skipped as fled", rq.battle_id, scene);
    world.end_battle(2);
  }
}

namespace {

// The battle's dev switches: a versus battle does not start while one is set (both games must run the same rules).
constexpr const char* kVersusRefusedEnv[] = {"OC_BATTLE_MISS", "OC_BATTLE_FIELD", "OC_DOPPLE_SLOTS", "OC_GHOST",     "OC_ROUTE_ELEM",
                                             "OC_ROUTE_GAUGE", "OC_DEV_CHIST",    "OC_DEV_FORM",     "OC_DEV_HP1",   "OC_DEV_ONLY",
                                             "OC_DEV_TGTMEM",  "OC_DEV_VAR",      "OC_DEV_WTGT"};
// The local opponent of a route battle: the built-in party at this star.
constexpr int kTestStar = 20;
const std::vector<int> kTestParty = {3, 4, 26};

}  // namespace

bool App::start_versus_battle(game::BattleView::VersusSetup setup, std::unique_ptr<game::VersusLink> link, bool net) {
  for (const char* name : kVersusRefusedEnv)
    if (const char* value = std::getenv(name); value && *value) {
      log::warn("battle: no versus battle while {} is set", name);
      return false;
    }
  if (!battle_ready || !tables_ok || !world_ok || battle_in_field || battle_ok || world.battle_active() || world.battle_requested() || versus_next ||
      battle::versus_carrier_scene(tables, setup.battlefield) < 0)
    return false;
  versus_link = std::move(link);
  battle.set_versus_link(versus_link.get());
  versus_net = net;
  const int battlefield = setup.battlefield;
  versus_next = std::move(setup);
  // The boss theme (flag 0x40) through the field's own request: the encounter effect, the load, the swirl. A network battle's theme
  // already plays from the versus screen on.
  world.request_battle(0, battlefield, kVersusBattleFlags, false);
  return true;
}

std::optional<battle::VersusSide> App::local_versus_side() {
  if (!world_ok || !tables_ok) return std::nullopt;
  const data::CharNames names = char_names();
  battle::VersusSide side = game::versus_side(tables, flow_ready ? flow.game_state() : world.game_state(), world.party_chars(), world.dopple_mask(), &names);
  if (side.party.empty()) return std::nullopt;
  return side;
}

bool App::start_local_versus(u32 seed, int side) {
  std::optional<battle::VersusSide> own = local_versus_side();
  if (!own) return false;
  game::BattleView::VersusSetup setup;
  setup.seed = seed;
  setup.local_side = side & 1;
  battle::VersusSide other = battle::versus_test_side(tables, kTestParty, kTestStar);
  setup.side_a = setup.local_side == 0 ? std::move(*own) : std::move(other);
  setup.side_b = setup.local_side == 0 ? std::move(other) : std::move(*own);
  setup.battlefield = battle::versus_battlefield(tables, seed);
  setup.opponent = "Opponent";
  auto opponent = std::make_unique<game::LocalVersusOpponent>(1 - setup.local_side, seed ^ game::kLocalOpponentSalt);
  return start_versus_battle(std::move(setup), std::move(opponent), false);
}

void App::finish_versus_battle() {
  const game::BattleView::VersusResult result = versus_running ? battle.versus_result() : game::BattleView::VersusResult::Void;
  const bool desync = versus_link && versus_link->status() == game::VersusLink::Status::Desync;
  log::info("battle: versus battle over ({}{})", static_cast<int>(result), desync ? ", out of step" : "");
  battle_in_field = false;
  versus_running = false;
  battle.set_versus_link(nullptr);
  versus_link.reset();
  world.end_sandbox_battle();
  if (versus_net && mp_client) {
    using game::BattleView;
    mp_client->end_pvp(result == BattleView::VersusResult::Won    ? net::PvpResult::Won
                       : result == BattleView::VersusResult::Lost ? net::PvpResult::Lost
                       : result == BattleView::VersusResult::Draw ? net::PvpResult::Draw
                       : desync                                   ? net::PvpResult::Desync
                                                                  : net::PvpResult::Aborted);
  }
  versus_net = false;
}

void App::finish_field_battle(bool after_results) {
  int code = 0;
  switch (battle.outcome()) {
    case battle::Outcome::Victory: code = 0; break;
    case battle::Outcome::Wiped: code = 1; break;
    // A scripted end (op 83) gives its own code (3 / 4 ...).
    case battle::Outcome::Scripted: code = battle.battle() ? battle.battle()->result_code() : 3; break;
    default: code = 2; break;
  }
  battle_in_field = false;
  // RDE's battle counter: +1 when a fight ends in result 0 or 3, capped.
  if (code == 0 || code == 3) ext_host.battles = std::min<u32>(ext_host.battles + 1, 0xFFFF);
  achievements.battle_ended(battle_scene, code, ext_host.battles);
  if (const battle::Battle* fight = battle.battle()) {
    int standing = 0;
    for (int i = 0; i < battle::kPcSlots; ++i) standing += fight->unit(i).present && fight->unit(i).hp > 0 ? 1 : 0;
    const bool boss = tables_ok && battle_scene >= 0 && static_cast<size_t>(battle_scene) < tables.scenes.size() && tables.scenes[static_cast<size_t>(battle_scene)].boss();
    oc_achievements.battle_ended(battle_scene, code, boss, standing, fight->ring());
  }
  record_battle_end(code);
  // A monster-party fight (the Grand Slam) writes nothing back: no rewards, records, HP or Dopplegang pool.
  const bool written_back = battle.battle() && !battle.battle()->monster_party();
  const int pip_form_before = world.game_state().slot.chars[static_cast<size_t>(battle::kPipCharId)].model_id;
  // Consume results stock before apply_battle_result restocks stacks from the inventory.
  if (results_ok && written_back)
    for (const game::BattleResults::StockHeal& used : results.take_stock_used())
      for (int copy = 0; copy < used.qty; ++copy) world.game_state().take_element(used.id);
  if (written_back) {
    int progress = static_cast<int>(world.game_state().slot.growth_progress());
    game::apply_battle_result(world.game_state(), tables, *battle.battle(), &progress);
    world.game_state().slot.set_growth_progress(static_cast<u32>(progress));
  }
  // Party swap: the formation comes back unless the mods keep the lineup the battle ended with, and always after a story fight: the
  // scene that started it goes on with the party it set (rules/battle.md 11). The Relief Charm's member stood in for Serge when he is in
  // the party and it is not (make_field_battle_args).
  if (written_back && !battle_story && features.value(features::kPartySwap, "KeepLineup") != 0) {
    const std::vector<int> saved = world.game_state().party();
    const int relief = world.game_state().slot.relief();
    const bool stood_in = relief >= 0 && std::find(saved.begin(), saved.end(), 0) != saved.end() && std::find(saved.begin(), saved.end(), relief) == saved.end();
    if (game::keep_swapped_lineup(world.game_state(), *battle.battle(), stood_in ? relief : -1, features.value(features::kPartySwap, "Reserve")))
      world.state_edited();
  }
  // The Dopplegang pool and script vars 0x00..0x0E go back to the globals.
  if (written_back) {
    world.set_dopple_mask(battle.battle()->dopple_mask());
    world.set_battle_saved_vars(battle.battle()->saved_vars());
  }
  // The results screen's HP: growth gain + heal menu.
  if (std::array<int, battle::kPcSlots> hp; results_ok && written_back && results.take_final_hp(hp)) {
    const auto& pm = battle.battle()->party();
    for (size_t i = 0; i < pm.size() && i < hp.size(); ++i)
      if (hp[i] >= 0 && world.game_state().slot.is_character(pm[i].char_id)) {
        save::SaveChar& save_char = world.game_state().slot.chars[static_cast<size_t>(pm[i].char_id)];
        save_char.cur_hp = static_cast<u16>(std::clamp(hp[i], 1, static_cast<int>(save_char.max_hp)));
      }
  }
  game::settle_pip_form(world.game_state(), tables, pip_form_before);
  world.end_battle(code, after_results ? game::BattleResults::kFieldFadeDelay : 0);
  retry_point.reset();
  if (game::wipe_ends_game(battle.outcome(), battle_flags)) enter_game_over();
}

// Party wiped in a fight that is not losable (BATTLE flag 2 clear): the next map becomes 9 (the game-over room, map digit 009 = the room
// file after the title room 008) and is loaded; its own script shows the screen and leaves. The title is only the fallback when that
// room cannot be loaded.
void App::enter_game_over() {
  const std::string over = world.room_stem_for_id(9);
  log::info("game over: map 9 ({})", over.empty() ? "?" : over);
  mixer.stop();
  if ((over.empty() || !world.load_room(over, 0)) && flow_ready) flow.start(game::FlowState::Title);
}

namespace {

// The retry log's view of the state: gold, the inventory and element stock (kinds and copies) and the party's HP.
std::string retry_state_line(const ui::GameState& gs) {
  int items = 0, item_copies = 0, elements = 0, element_copies = 0;
  for (const save::ItemStack& stack : gs.slot.items)
    if (stack.id != 0 && stack.qty != 0) ++items, item_copies += stack.qty;
  for (const save::ItemStack& stack : gs.slot.elements)
    if (stack.id != 0 && stack.qty != 0) ++elements, element_copies += stack.qty;
  std::string hp;
  for (const int id : gs.slot.party()) {
    if (!gs.slot.is_character(id)) continue;
    const save::SaveChar& member = gs.slot.chars[static_cast<size_t>(id)];
    hp += std::format("{}{}/{}", hp.empty() ? "" : " ", member.cur_hp, member.max_hp);
  }
  return std::format("gold {}, items {} ({} copies), elements {} ({} copies), HP {}", gs.gold(), items, item_copies, elements, element_copies, hp);
}

}  // namespace

void App::take_retry_point(const game::FieldWorld::BattleRequest& rq, int scene) {
  retry_point = RetryPoint{game::take_battle_snapshot(world.game_state(), world.vm().variables()), rq, scene, ext_host.battles};
}

bool App::retry_offered() {
  return config.retry_battle && retry_point && !versus_running && battle.battle() && game::wipe_ends_game(battle.outcome(), battle_flags);
}

void App::open_retry() {
  const ui::GameState& gs = world.game_state();
  retry_prompt.open(platform::art_is_hd(config.art_mode), gs.option(ui::opt::kCustomWindow) ? gs.skin : 0, lang);
  retry_choosing = true;
  log::info("retry: party wiped in scene {} (battle id {:#x}, flags {:#x}): Retry / Retry after changes / Give up", battle_scene,
            retry_point->request.battle_id, battle_flags);
}

bool App::retry_step(const platform::Input& in, double dt, int ticks) {
  if (retry_menu) {
    menu.update(in, ticks);
    if (!menu.closed()) return true;
    retry_menu = false;
    world.state_edited();
    log::info("retry: menu closed: {}", retry_state_line(world.game_state()));
    restart_field_battle();
    return true;
  }
  if (!retry_choosing) return false;
  const int dy = (platform::action_pressed(in, platform::Action::Down) || (in.pad_connected && in.pad_pressed[SDL_GAMEPAD_BUTTON_DPAD_DOWN])) -
                 (platform::action_pressed(in, platform::Action::Up) || (in.pad_connected && in.pad_pressed[SDL_GAMEPAD_BUTTON_DPAD_UP]));
  if (const int sfx = retry_prompt.input(dy, confirm_edge(in))) ui_sfx(sfx);
  retry_prompt.update(static_cast<float>(dt));
  switch (retry_prompt.take_choice()) {
    case ui::RetryPrompt::Choice::None:
      break;
    case ui::RetryPrompt::Choice::Retry:
      retry_choosing = false;
      log::info("retry: Retry");
      restore_retry_point();
      restart_field_battle();
      break;
    case ui::RetryPrompt::Choice::RetryAfterChanges:
      retry_choosing = false;
      log::info("retry: Retry after changes");
      restore_retry_point();
      if (menu_ok) {
        menu.open_limited(world.game_state());
        retry_menu = true;
      } else {
        restart_field_battle();
      }
      break;
    case ui::RetryPrompt::Choice::GiveUp:
      retry_choosing = false;
      log::info("retry: Give up");
      finish_field_battle();
      break;
  }
  return true;
}

void App::restore_retry_point() {
  if (const battle::Battle* fight = battle.battle()) {
    std::string hp;
    for (int i = 0; i < battle::kPcSlots; ++i)
      if (fight->unit(i).present) hp += std::format("{}{}", hp.empty() ? "" : " ", fight->unit(i).hp);
    log::info("retry: the battle ended with HP {}; before the restore: {}", hp, retry_state_line(world.game_state()));
  }
  game::restore_battle_snapshot(retry_point->state, world.game_state(), world.vm().variables());
  ext_host.battles = retry_point->battles;
  log::info("retry: restored the battle's start: {}", retry_state_line(world.game_state()));
}

// The same scene (the encounter's enemy group as first rolled) on the same battlefield, with the same flags (music, disguise) and the
// party as the state now holds it; the battle draws new random numbers. The field stays in its battle state throughout.
void App::restart_field_battle() {
  const game::FieldWorld::BattleRequest rq = retry_point->request;
  const int scene = retry_point->scene;
  FieldBattleArgs fa = make_field_battle_args(rq);
  // The scene is the one first rolled, so its randomizer tuning is too.
  fa.bopt.enemy_tuning = battle_tuning;
  take_retry_point(rq, scene);
  if (battle_ready && battle.start(scene, std::move(fa.party), fa.bopt)) {
    battle.begin_transition(ctx, render::TexRef{}, 0);
    ++battle_starts;
    oc_achievements.battle_started();
    log::info("retry: battle restarted: scene {} on battlefield {}, {}", scene, rq.field, retry_state_line(world.game_state()));
    return;
  }
  log::warn("retry: could not start scene {} again; the game over follows", scene);
  battle_in_field = false;
  retry_point.reset();
  world.end_battle(1);
  enter_game_over();
}

// Title scene (attract demo) battle request. dem_06's `C9 #415` is reachable only with ROOM_PARAM 3 (the attract chain enters it with
// 1 = the cutscene path), i.e. never from the title scene; a request that still arrives in scene mode is never a real battle (the dummy
// title party would be wiped and GAME OVER would show): it is dropped and the script is told "won" (result 0).
void App::scene_battle() {
  if (!world.battle_requested() || !world.battle_ready()) return;
  log::info("title scene: battle request {} dropped, reported as won", world.peek_battle().battle_id);
  fb_args.reset();
  world.take_battle();
  world.end_battle(0);
}

}  // namespace oc::app
