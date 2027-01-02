// One block of simulation (advance): the flow screens, the pause screen, movies, the main menu / shops / party screen / key-item list,
// the field itself and its auto-save; plus the live art-mode and audio switches.
#include "app/app.h"

#include <SDL3/SDL_gamepad.h>
#include <SDL3/SDL_scancode.h>

#include <algorithm>
#include <chrono>
#include <exception>
#include <format>
#include <string>

#include "core/log.h"
#include "game/disc_index.h"
#include "game/free_cam.h"
#include "platform/keymap.h"
#include "platform/rumble.h"
#include "render/imgui_mods_tab.h"
#include "script/field_host.h"
#include "script/field_vm.h"
#include "script/script_scan.h"

namespace oc::app {

namespace {

// A movie ends on the press of any PS1 button but Start, which opens the pause screen: the d-pad, face and shoulder actions of
// both keyboard sets, the Select key and the same pad buttons plus Back. The speed keys, triggers and stick clicks stay hotkeys.
bool movie_skip_edge(const platform::Input& in) {
  using platform::Action;
  for (Action action : {Action::Up, Action::Down, Action::Left, Action::Right, Action::Ok, Action::Cancel, Action::Item, Action::Menu,
                        Action::SelectLeft, Action::SelectRight})
    if (platform::action_pressed(in, action)) return true;
  if (in.key_pressed[platform::kSelectKey]) return true;
  if (!in.pad_connected) return false;
  for (SDL_GamepadButton button :
       {SDL_GAMEPAD_BUTTON_SOUTH, SDL_GAMEPAD_BUTTON_EAST, SDL_GAMEPAD_BUTTON_WEST, SDL_GAMEPAD_BUTTON_NORTH, SDL_GAMEPAD_BUTTON_BACK,
        SDL_GAMEPAD_BUTTON_LEFT_SHOULDER, SDL_GAMEPAD_BUTTON_RIGHT_SHOULDER, SDL_GAMEPAD_BUTTON_DPAD_UP, SDL_GAMEPAD_BUTTON_DPAD_DOWN,
        SDL_GAMEPAD_BUTTON_DPAD_LEFT, SDL_GAMEPAD_BUTTON_DPAD_RIGHT})
    if (in.pad_pressed[static_cast<size_t>(button)]) return true;
  return false;
}

}  // namespace

bool App::confirm_edge(const platform::Input& in) {
  return platform::action_pressed(in, platform::Action::Ok) || (in.pad_connected && in.pad_pressed[SDL_GAMEPAD_BUTTON_SOUTH]);
}

void App::apply_audio_config() {
  mixer.set_bus_gain(audio::Bus::Master, config.master);
  mixer.set_bus_gain(audio::Bus::Bgm, config.music);
  mixer.set_bus_gain(audio::Bus::Sfx, config.sfx);
  mixer.set_bus_gain(audio::Bus::Voice, float(config.voice_volume) / 100.0f);
  if (voice_player) voice_player->set_enabled(config.voices);
}

// Only the toggled feature changes now; Mods tab edits still wait for a restart.
void App::refresh_feature(int id) {
  const std::vector<features::ModInput> inputs = with_mods() ? mods.feature_inputs() : std::vector<features::ModInput>{};
  const features::Resolved now = features::resolve(inputs, config.features);
  features.values[id] = now.values.at(id);
  features.sources[id] = now.sources.at(id);
}

void App::set_feature_value(int id, const char* key, int value) {
  const features::Feature* feature = features::find(features::table(), id);
  if (!feature || !feature->section || !*feature->section) return;
  const std::string name = std::string(feature->section) + "." + key;
  const auto entry = std::find_if(config.features.begin(), config.features.end(), [&](const auto& each) { return each.first == name; });
  if (entry != config.features.end()) entry->second = std::to_string(value);
  else config.features.emplace_back(name, std::to_string(value));
  refresh_feature(id);
}

// Art mode switch (F6, the Esc options overlay, route `art`): a pure rendering swap everywhere. Nothing is reloaded or
// restarted - field room (title room included), battle, results, menus, shops - each part only rebuilds its art for the new mode.
// Modded = HD art + the mod overlay: the VFS is re-pointed (hd mode + overlay) and HD <-> Modded / mod list edits force the same swap.
void App::apply_art_mode() {
  const bool hd = platform::art_is_hd(config.art_mode);
  const ui::ArtMode am = hd ? ui::ArtMode::Hd : ui::ArtMode::Original;
  // A room being prepared ahead reads the file set that is about to change.
  if (world_ok) world.drop_room_prefetch();
  const std::uint32_t mod_gen = files.generation();
  mods.apply(files, render::mod_art(config.art_mode));
  const bool mods_changed = files.generation() != mod_gen;
  if (mods_changed) load_shader_looks();
  files.set_hd_mode(hd);
  if (world_ok) world.set_art_mode(hd, mods_changed);
  if (battle_ready) battle.set_art_mode(hd, mods_changed);
  spell_preview.set_art_mode(hd, mods_changed);
  if (results_ok) results.set_art_mode(hd, mods_changed);
  if (party_ok) party_screen.set_hd(hd);
  if (flow_ready) flow.set_art_mode(am);
  if (menu_ok) menu.set_mode(am);
  if (shop_ok) shop.set_mode(am);
  log::info("art mode: {}", config.art_mode == platform::ArtMode::Modded ? "modded" : hd ? "hd" : "original");
}

// A field-script movie hands the field back with the pad locked for 24 field frames, from the first field frame after the movie (the
// field runs behind the held / fading last frame).
static constexpr int kMovieInputLock = 24;

void App::end_movie() {
  // Keep the last frame over the field, which resumes behind it at once.
  movie_player.close(true, movie_fade);
  movie_open = false;
  ctx.set_clear_color(0.08f, 0.09f, 0.14f);
  world.movie_finished();
  world.lock_input(kMovieInputLock);
  log::info("movie: finished");
  if (flow_ready) flow.set_title_logo_ready(true);
}

void App::start_movie(const game::FieldWorld::MovieRequest& rq) {
  if (!open_movie(rq, world.disc())) {
    world.movie_finished();
    world.lock_input(kMovieInputLock);
    if (flow_ready) flow.set_title_logo_ready(true);
    return;
  }
  if (const auto* row = game::DiscIndex::movie_row(world.disc(), rq.index)) unlock_extra(save::Unlock::Movie, save::movie_key(world.disc(), row->number));
}

bool App::open_movie(const game::FieldWorld::MovieRequest& rq, int disc) {
  movie_player.set_mixer(mixer.device_open() ? &mixer : nullptr);
  // The field movie table's frame range: a few rows play part of a file (the title / Zelbess excerpts). The row's volume scales the
  // movie's sound (0 on two disc 2 rows: the movie plays silent under the field's music, which keeps playing through every movie).
  u32 mstart = 0, mend = 0;
  game::DiscIndex::movie_range(disc, rq.index, mstart, mend);
  const auto* row = game::DiscIndex::movie_row(disc, rq.index);
  // A disc's movie stream counts frames as the table does, so every row stops at its own end (the stream's frame count; the
  // Japanese opening's black tail after it is not shown).
  if (row && !mend && movie::resolve_member(files, rq.name, config.language).ends_with(".stv")) mend = row->end;
  const float level = row ? static_cast<float>(row->volume) / 127.0f : 1.0f;
  if (!movie_player.open(files, rq.name, config.language, mstart, mend, level) ||
      !movie_player.init_gpu(ctx, sprites)) {
    log::warn("movie: {} could not be opened; skipped", rq.name);
    movie_player.close();
    return false;
  }
  // The two ending_s rows (modes 3 / 4) show the staff roll: the movie in a panel beside the scrolling credits strip.
  if (row && (row->mode == 3 || row->mode == 4))
    movie_player.set_staff_roll(files, movie::staff_strip_member(config.language), row->mode == 4);
  movie_open = true;
  movie_fade = rq.fade;
  ctx.set_clear_color(0.0f, 0.0f, 0.0f);
  log::info("movie: {} ({}x{}, {:.1f} fps)", movie_player.member(), movie_player.width(), movie_player.height(), movie_player.fps());
  return true;
}

void App::open_main_menu(bool script) {
  world.capture_state();
  world.fade_screen_sounds(true);
  menu.open(flow.game_state(), world.can_save());
  menu_from_script = script;
  log::info("menu: opened ({}, saving {})", script ? "script" : "key", world.can_save() ? "allowed" : "blocked");
}

// A screen that replaces the field hands it back faded in from black, whatever an A8 left: the main menu, the name entry and the
// shops over 0x10 ticks, the party and relief screens over 0x20.
static constexpr int kScreenFadeIn = 0x10, kPartyFadeIn = 0x20;
// The pad lock after a menu screen and after the key-item list (field frames), and the wait before the menu button works again
// after a menu screen (ticks).
static constexpr int kScreenInputLock = 4, kKeyListInputLock = 8, kMenuButtonWait = 24;

void App::close_field_screen(int fade_ticks) {
  world.menu_closed();
  world.fade_screen_sounds(false);
  world.fade_in_from_black(fade_ticks);
  world.lock_input(kScreenInputLock, kMenuButtonWait);
}

void App::open_name_entry(int char_id) {
  // RDE shows the user guide first when MAP_ID (variable 6) is 0 or 8 (New Game+).
  const int map_var = world.vm().var(script::var::kMapId);
  world.fade_screen_sounds(true);
  flow.begin_rename(char_id, map_var == 0 || map_var == 8);
}

void App::open_shop(const game::FieldWorld::MenuRequest& rq) {
  using script::MenuKind;
  const ui::ShopKind kind = rq.kind == MenuKind::ElementShop ? ui::ShopKind::Element : rq.kind == MenuKind::TradingPost ? ui::ShopKind::Trading : ui::ShopKind::Smith;
  world.fade_screen_sounds(true);
  ui::shop::StockMap stock = randomizer_stock_map();
  if (stock && kind != ui::ShopKind::Trading) {
    std::string listed;
    for (int id : stock(kind, rq.arg, {})) listed += std::format(" {}", randomizer_pools->thing_name(kind == ui::ShopKind::Element ? 0x200 + id : id));
    log::info("randomizer: shop {} stock:{}", rq.arg, listed);
  }
  shop.set_stock_map(std::move(stock));
  shop.open(flow.game_state(), kind, rq.arg);
  shop_open = true;
  log::info("shop: {} {} opened", kind == ui::ShopKind::Element ? "element shop" : kind == ui::ShopKind::Trading ? "trading post" : "blacksmith", rq.arg);
}

void App::handle_script_menu(const game::FieldWorld::MenuRequest& rq) {
  using script::MenuKind;
  switch (rq.kind) {
    case MenuKind::MainMenu:
      if (menu_ok) {
        // Enhanced Save Points: a save point's menu is the small Save / Load / Tele-Porter window.
        const bool save_point = world.take_save_point_touch();
        if (save_point && features.enabled(features::kEnhancedSavePoints) && world.can_save()) {
          const ui::GameState& gs = world.game_state();
          save_popup.open(platform::art_is_hd(config.art_mode), gs.option(ui::opt::kCustomWindow) ? gs.skin : 0, lang,
                          party_ok && gs.has_key_item(1));
          save_popup_open = save_popup.active();
          if (save_popup_open) {
            log::info("save point: popup opened");
            return;
          }
        }
        open_main_menu(true);
        return;
      }
      break;
    case MenuKind::Save:
      // FE 85, the ending's save prompt: using debug tools only warns; the save list still opens.
      if (debug_tools.saving_disabled()) ui.toast("Debug tools were used this session");
      if (menu_ok) {
        world.capture_state();
        world.fade_screen_sounds(true);
        menu.open_save_list(flow.game_state());
        menu_from_script = true;
        return;
      }
      break;
    case MenuKind::ElementShop:
    case MenuKind::WeaponShop:
    case MenuKind::TradingPost:
      // The field fades out and holds black as before the main menu, then the shop fades in.
      if (shop_ok) {
        if (flow_ready) {
          screen_after_fade = rq;
          flow.begin_menu_open_fade();
          world.fade_screen_sounds(true);
          log::info("fade: shop fade-out started");
        } else {
          open_shop(rq);
        }
        return;
      }
      break;
    case MenuKind::PartyScreen:
      if (party_ok) {
        world.capture_state();
        world.fade_screen_sounds(true);
        party_screen.set_hd(platform::art_is_hd(config.art_mode));
        // Party swap's reserve slots (a mod's mod.ini; 0 = the vanilla screen).
        party_screen.set_reserve_size(features.enabled(features::kPartySwap) ? features.value(features::kPartySwap, "Reserve") : 0);
        party_screen.set_return_to_slot(features.enabled(features::kPartyScreen) && features.value(features::kPartyScreen, "ReturnToSlot") != 0);
        // Argument 1 opens the Relief Charm variant.
        if (rq.arg == 1) {
          party_screen.open_relief(world.game_state());
          return;
        }
        // A Tele-Porter used where only party swap's TelePorterAnywhere allows it: the members the room's scripts address without
        // testing them in the party first stay, as locked ones do (leaving the room frees them).
        std::vector<int> held;
        if (rq.hold_room_members) {
          const std::vector<int> party = world.party_chars();
          const script::FieldVM& vm = world.vm();
          const auto read_var = [&](int var) { return static_cast<int>(vm.var(static_cast<u16>(var))); };
          const auto entry_var = [&](int var) { return world.entry_var(var); };
          const auto parked = [&](int entity, int slot) { return vm.slot_parked(entity, slot); };
          const auto inactive = [&](int entity) {
            return entity < static_cast<int>(vm.entity_count()) && (vm.entity(entity).flags38 & script::flag38::kInactive) != 0;
          };
          const auto start = std::chrono::steady_clock::now();
          const script::RoomScanResult scan = script::scan_script(vm.module(), true);
          // The scan's ids are script ids: from 51 the room owner's own characters.
          for (const int script_id : script::unchecked_characters(scan, read_var, inactive, entry_var, parked))
            if (const int character = world.script_character(script_id); std::find(party.begin(), party.end(), character) != party.end())
              held.push_back(character);
          const double milliseconds = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - start).count();
          std::string ids;
          for (const int character : held) ids += std::format("{}{}", ids.empty() ? "" : ",", character);
          log::info("party screen: Tele-Porter where the room does not allow it, held [{}] (room scan {:.1f} ms)", ids, milliseconds);
        }
        party_screen.open(world.game_state(), held);
        return;
      }
      if (flow_ready) {
        world.capture_state();
        world.fade_screen_sounds(true);
        flow.begin_party();
        return;
      }
      break;
    case MenuKind::NameEntry:
      // The field fades out and holds black as before the main menu, then the name entry cuts in.
      if (flow_ready) {
        screen_after_fade = game::FieldWorld::MenuRequest{rq.kind, rq.arg < 0 ? 0 : rq.arg};
        flow.begin_menu_open_fade();
        world.fade_screen_sounds(true);
        log::info("fade: name-entry fade-out started");
        return;
      }
      break;
    case MenuKind::MonsterPicker:  // the Grand Slam round rq.arg over the Dopplegang pool; the room shows its picker frames meanwhile
      if (monster_picker_ok) {
        monster_picker.set_hd(platform::art_is_hd(config.art_mode));
        monster_picker.set_language(lang);
        world.set_picker_backdrop(true);
        monster_picker.open(world.dopple_mask(), rq.arg, world.grand_slam_table());
        return;
      }
      break;
    case MenuKind::NewGamePlus:  // in the ending room: the title list in variant 2 over the cleared game
      if (flow_ready) {
        world.capture_state();
        flow.begin_ng_plus(flow.game_state().slot);
        return;
      }
      break;
    default: log::info("menu: kind {} is not implemented; closed at once", static_cast<int>(rq.kind)); break;
  }
  world.menu_closed();
}

// Applies what the flow asked for (New Game / Continue load a room, settings, quit).
// Enhanced Save Points: the field waits on the popup; its choices open the same screens the pause menu holds.
void App::step_save_popup(const platform::Input& in, double dt, int ticks) {
  using Choice = ui::SavePointPopup::Choice;
  const int dy = (platform::action_pressed(in, platform::Action::Down) || (in.pad_connected && in.pad_pressed[SDL_GAMEPAD_BUTTON_DPAD_DOWN])) -
                 (platform::action_pressed(in, platform::Action::Up) || (in.pad_connected && in.pad_pressed[SDL_GAMEPAD_BUTTON_DPAD_UP]));
  const bool cancel = platform::action_pressed(in, platform::Action::Cancel) || in.key_pressed[SDL_SCANCODE_ESCAPE] ||
                      (in.pad_connected && in.pad_pressed[SDL_GAMEPAD_BUTTON_EAST]);
  if (const int sfx = save_popup.input(dy, confirm_edge(in), cancel)) ui_sfx(sfx);
  save_popup.update(static_cast<float>(dt));
  if (world_ok) world.advance_heal_pops(ticks);
  const Choice choice = save_popup.take_choice();
  if (choice == Choice::None) return;
  save_popup_open = false;
  switch (choice) {
    case Choice::Save:
    case Choice::Load:
      if (debug_tools.saving_disabled() && choice == Choice::Save) ui.toast("Debug tools were used this session");
      world.capture_state();
      world.fade_screen_sounds(true);
      menu.open_save_list(flow.game_state(), choice == Choice::Load);
      menu_from_script = true;
      break;
    case Choice::TelePorter: {
      game::FieldWorld::MenuRequest rq;
      rq.kind = script::MenuKind::PartyScreen;
      handle_script_menu(rq);
      break;
    }
    default:
      world.menu_closed();
      world.fade_screen_sounds(false);
      world.lock_input(kScreenInputLock, kMenuButtonWait);
      break;
  }
}

void App::apply_flow_action(const game::FlowAction& flow_action) {
  game::FlowAction action = flow_action;
  // New Game goes where the title script's jump says (game_flow.h: #22 #0 as shipped), so a mod's title script can start elsewhere.
  if (action.load_room && action.movie_row == game::kNewGameMovieRow && world_ok && world.room_name() == game::kTitleRoom) {
    int room_id = -1, param = 0;
    if (world.script_map_jump(room_id, param) && (room_id != game::kNewGameRoomId || param != action.param)) {
      if (const std::string stem = world.room_stem_for_id(room_id); !stem.empty()) {
        log::info("flow: New Game starts in room {} ({}) entrance {} (the title script's jump)", room_id, stem, param);
        action.room = stem;
        action.param = param;
        action.opening_room_id = room_id;
      }
    }
  }
  // After a load / Continue / New Game the next tick only records the location.
  if (action.state_changed && flow.state() != game::FlowState::Opening) {
    autosave.note_load();
    note_dialogue_load();
    record_slot("load");
  }
  if (action.quit) quit_requested = true;
  if (action.open_settings) ui.options_open = true;
  if (action.stop_music && world_ok) world.stop_music();
  if (action.state_changed && world_ok) {
    world.set_game_state(&flow.game_state());
    if (flow.state() == game::FlowState::Opening) world.reset_for_new_game();
    else world.restore_vars();
  }
  // The title script plays its movie before the jump (its D4 #2,#520).
  if (action.load_room && world_ok && action.movie_row >= 0) {
    world.play_movie(action.movie_row, 0x208);
    if (world.movie_pending()) {
      deferred_flow = action;
      deferred_flow.movie_row = -1;
      deferred_flow.state_changed = false;
      deferred_flow.stop_music = false;
      deferred_flow_set = true;
      start_movie(world.take_movie());
      if (movie_open) return;
      // The movie could not open: load the room at once.
      deferred_flow_set = false;
    }
  }
  if (action.load_room && world_ok) {
    std::string room = action.room;
    // Continue: the saved id names a room on the saved disc (variable 0x42 was restored above).
    if (action.room_id >= 0) {
      const std::string stem = world.room_stem_for_id(action.room_id);
      if (!stem.empty()) room = stem;
    }
    // A save made in a mod room: by its stem (the location word is its mod's own id). A card save from a mod room has only the word:
    // the first mod in the list that uses that id.
    if (!action.mod_room.empty()) room = action.mod_room;
    else if (room.empty() && action.room_id >= features::kModRoomFirst) room = mod_rooms.first_listing(action.room_id);
    // New Game is the title script's DC jump, taken when its movie ends: PREVIOUS_MAP_ID = the title room's register (8, left by its
    // FE 2F), and the register names the opening room.
    if (flow.state() == game::FlowState::Opening && action.room_id < 0) {
      world.vm().set_room_register(8);
      world.vm().note_room_change(action.opening_room_id);
    }
    if (room.empty() || !world.load_room(room, action.param)) {
      log::error("flow: could not load {}", room);
      flow.start(game::FlowState::Title);
    }
  }
}

// Start (RDE: pad Start, keyboard Space) over a running battle or an FMV, and the pause screen's modal input (all contexts). A battle allows
// pausing for the whole fight (the field allows it per frame, FieldWorld::pause_allowed); pausing an FMV is our addition (RDE never does).
// The pad's Start opens it on the release of a short press (a long one opens the settings window) and closes it on the press.
bool App::pause_modal(const platform::Input& in) {
  if (!pause_ok) return false;
  const bool start_edge = in.key_pressed[platform::kStartKey] || start_tap;
  if (!pause_screen.active()) {
    // Not over the title scene (its logo / attract movies) or the title's own screens (menu, slot list, name entry).
    if (flow_ready && (flow.scene_mode() || flow.owns_screen())) return false;
    // Not over a versus battle: the other player's game does not pause.
    const bool over_battle = (battle_ok || battle_in_field) && !battle.transition_active() && !versus_running && !retry_busy();
    if (start_edge && (over_battle || movie_open)) {
      open_pause();
      log::info("pause: opened over {} (vibration {})", movie_open ? "a movie" : "a battle", pause_screen.vibration());
      return true;
    }
    return false;
  }
  const int dx = (platform::action_pressed(in, platform::Action::Right) || (in.pad_connected && in.pad_pressed[SDL_GAMEPAD_BUTTON_DPAD_RIGHT])) -
                 (platform::action_pressed(in, platform::Action::Left) || (in.pad_connected && in.pad_pressed[SDL_GAMEPAD_BUTTON_DPAD_LEFT]));
  const int dy = (platform::action_pressed(in, platform::Action::Down) || (in.pad_connected && in.pad_pressed[SDL_GAMEPAD_BUTTON_DPAD_DOWN])) -
                 (platform::action_pressed(in, platform::Action::Up) || (in.pad_connected && in.pad_pressed[SDL_GAMEPAD_BUTTON_DPAD_UP]));
  // Start again or B closes.
  const bool close = in.key_pressed[platform::kStartKey] || platform::action_pressed(in, platform::Action::Cancel) ||
                     (in.pad_connected && (in.pad_pressed[SDL_GAMEPAD_BUTTON_START] || in.pad_pressed[SDL_GAMEPAD_BUTTON_EAST]));
  if (const int sfx = pause_screen.input(dx, dy, confirm_edge(in), close)) ui_sfx(sfx);
  // The Start press that closed it neither reopens it on its release nor opens the settings window when held.
  if (close && !pause_screen.active()) start_held = false;
  // Switching vibration on gives a test pulse.
  if (pause_screen.vibration() && !world.game_state().option(ui::opt::kVibration)) platform::Rumble::instance().pulse();
  // The vibration option is saved with the game.
  world.game_state().set_option(ui::opt::kVibration, pause_screen.vibration());
  // World Names = script var 0x52 (the world-map scripts and the HD name read it), written back on closing while its row is shown.
  if (!pause_screen.active() && pause_screen.world_row() && world_ok) world.vm().set_var(0x52, pause_screen.world_names() ? 1 : 0);
  return true;
}

// The World Names row needs a map with a world name (var 0x50) and the scenario past Viper Manor's first talk with Melchior (0x34).
void App::open_pause() {
  pause_screen.set_language(lang);
  const bool world_row = world_ok && world.vm().var(script::var::kScenario) >= 0x34 && world.vm().var(0x50) != 0;
  pause_screen.open(world.game_state().option(ui::opt::kVibration), world_row, world_ok && world.vm().var(0x52) != 0);
}

// Whatever is running stops, and the game starts over from the boot logo in this process.
void App::restart_game() {
  restart_requested = false;
  if (!flow_ready) return;
  log::info("restart: back to the title");
  ui.options_open = false;
  if (pause_ok) pause_screen.close();
  if (movie_open) {
    movie_player.close();
    movie_open = theatre_open = false;
    ctx.set_clear_color(0.08f, 0.09f, 0.14f);
  }
  extras_music = false;
  deferred_flow_set = false;
  battle_in_field = false;
  battle_scene = -1;
  fb_args.reset();
  retry_point.reset();
  retry_choosing = retry_menu = false;
  if (results_ok) results.abort();
  if (menu_ok) menu.close();
  menu_from_script = false;
  if (shop_ok) shop.close();
  shop_open = false;
  screen_after_fade.reset();
  mixer.stop();
  flow_enabled = true;
  title_scene_tick0 = world.tick_count();
  flow.restart(!routing && !replaying);
}

void App::return_to_title() {
  menu_from_script = false;
  screen_after_fade.reset();
  title_scene_tick0 = world.tick_count();
  flow.return_to_title();
}

void App::update_achievements(int ticks) {
  const bool wanted = steam_allowed && config.steam;
  if (wanted != steam_wanted) {
    steam_wanted = wanted;
    if (!wanted) steam.disconnect();
    else if (steam.connect()) steam.set_meta(game::Achievements::meta_api_name(), game::Achievements::api_names());
  }
  steam.pump();
  while (const std::optional<std::string> title = steam.next_unlocked())
    if (!config.hide_achievement_notices) ui.toast("Achievement unlocked - " + *title);
  // Off, nothing is earned, so what happens meanwhile can still count once it is on. Scripted runs evaluate without Steam.
  if (steam_allowed && !wanted) return;
  if (!world_ok || (flow_ready && flow.scene_mode())) return;
  if (ticks > 0) {
    const save::SaveSlot& slot = world.game_state().slot;
    game::Achievements::Progress progress;
    progress.room = world.vm().var(script::var::kMapId);
    progress.prev_room = world.vm().var(script::var::kPrevMapId);
    progress.window_frames = slot.frames;
    progress.stars = slot.stars_total();
    progress.fled = battle_in_field && battle.outcome() == battle::Outcome::Fled;
    progress.all_recruited = true;
    for (int i = 0; i < save::kNumChars; ++i) progress.all_recruited = progress.all_recruited && slot.recruited(i);
    achievements.tick(ticks, progress, battle_in_field);
  }
  if (shop_ok)
    if (const int forged = shop.take_first_forged()) achievements.forged(forged);
  // A versus battle earns nothing: its casts include the other player's.
  if (battle_ready)
    for (const int element : battle.take_cast_elements())
      if (!battle.versus()) achievements.element_cast(element);
  // A session changed by the debug tools earns nothing.
  for (const char* name : achievements.take_earned()) {
    if (debug_tools.saving_disabled()) continue;
    log::info("achievement earned: {}", name);
    earned_achievements.emplace_back(name);
    steam.unlock(name);
  }
}

// `ticks` field ticks (or battle / menu / movie time) for the input `raw` over `dt` seconds.
void App::advance(const platform::Input& raw, double dt, int ticks) {
  if (restart_requested) restart_game();
  // A reset at the title itself (its room's entry) changes nothing; one during play ends the game.
  if (world_ok && world.take_game_reset() && flow_ready && flow_enabled &&
      (flow.state() == game::FlowState::Field || flow.state() == game::FlowState::Opening))
    return_to_title();
  screen_clock += dt * 60.0;
  update_achievements(ticks);
  update_oc_achievements(ticks);
  // Every screen below reads the left stick as the d-pad.
  platform::Input in = raw;
  platform::stick_to_dpad(in, stick_dpad);
  // Play time: the retail main loop adds the elapsed vsyncs every iteration, so it runs through field, battle,
  // results, menus and shops alike (+1 per 60 Hz frame in a battle). Not during a movie (the host player owns the loop) or the
  // title scene (New Game / a load replaces the state). The options window pauses the simulation (ticks = 0).
  if (ticks > 0 && (flow_ready || world_ok) && !movie_open && !(flow_ready && flow.scene_mode())) {
    auto& pslot = flow_ready ? flow.game_state().slot : world.game_state().slot;
    pslot.set_playtime_frames(pslot.playtime_frames() + static_cast<u32>(ticks));
  }
  if (title_bd.running() && world.room_name() != game::kTitleRoom) title_bd.stop();
  // The held last movie frame over the scene behind it; a long frame (a room load) counts as one.
  if (movie_player.held() && !movie_open && world_ok) movie_player.step_held(std::min(dt, 1.0 / 60.0));
  // Screen fades around a load (title Continue / in-game Load): the game stands still while it fades out.
  if (flow_ready) {
    const bool out = flow.fading_out();
    // The saved room is prepared on a worker during the fade-out; a save made on disc 2 continues on disc 2.
    if (const ui::SlotEntry* slot = flow.loading_slot(); slot && world_ok) {
      const int need = slot->data.var(0x42) + 1;
      world.prefetch_room(slot->data.location(), need == 1 || need == 2 ? need : world.disc());
      world.prefetch_party_models(slot->data);
    }
    const game::FlowAction fa = flow.tick_fade(static_cast<float>(dt));
    if (out) {
      // Continue+ (New Game+ list): the ending room's FE 61 is answered before the loaded room replaces it.
      if (flow.take_ng_plus_result() == game::GameFlow::NgPlusResult::ContinuePlus) world.menu_closed();
      apply_flow_action(fa);
      return;
    }
    // Field main menu, script name entry or shop: the fade-out and the black hold are over, the screen cuts in; a shop fades in
    // from black as the field does when it closes.
    const bool shop_next = screen_after_fade && screen_after_fade->kind != script::MenuKind::NameEntry;
    if (flow.take_open_ready(shop_next ? kScreenFadeIn / 60.0f : 0.0f)) {
      if (screen_after_fade) {
        const game::FieldWorld::MenuRequest rq = *screen_after_fade;
        screen_after_fade.reset();
        if (rq.kind == script::MenuKind::NameEntry) {
          open_name_entry(rq.arg);
          log::info("fade: name entry opened after the fade-out");
        } else {
          open_shop(rq);
        }
        return;
      }
      if (menu_ok && menu.closed()) {
        open_main_menu(false);
        log::info("fade: menu opened after the fade-out");
        return;
      }
    }
  }
  // The pause screen (any context) owns the input; battle / movie / field stand still under it.
  if (pause_modal(in)) return;
  // The dialogue log window (any time in the field): everything under it stands still while it is open.
  if (dialogue_log_step(in)) return;
  if (battle_ok) {
    if (results_ok && results.active()) {
      results.update(static_cast<float>(dt), in);
      return;
    }
    apply_loop_speed(loop_speed.battle_factor, false);
    battle.update(static_cast<float>(dt) * loop_speed.battle_factor, in);
    if (battle.finished() && results_ok && !results_shown && battle.battle()) {
      results_shown = true;
      results.open(*battle.battle(), config.debug_battle);
    }
    return;
  }
  // Entering the title: run the title room behind the menu.
  if (flow_ready && flow.take_scene_request()) {
    title_scene_tick0 = world.tick_count();
    world.reset_for_new_game();
    if (world.load_room(game::kTitleRoom, 0)) {
      log::info("title: scene room {} running", game::kTitleRoom);
    } else {
      log::warn("title: could not load {}; plain title screen", game::kTitleRoom);
      flow.set_title_scene(false);
      flow.start(game::FlowState::Title);
    }
  }
  if (movie_open) {
    movie_player.update(dt);
    if (world_ok && !theatre_open)
      for (int tick = 0; tick < ticks; ++tick) world.movie_tick();
    if (movie_skip_edge(in)) movie_player.skip();
    if (movie_player.finished() && theatre_open) {
      end_theatre();
    } else if (movie_player.finished()) {
      end_movie();
      if (deferred_flow_set) {
        deferred_flow_set = false;
        apply_flow_action(deferred_flow);
      }
    }
    return;
  }
  if (flow_ready && flow.scene_mode() && field_visible()) {
    // The title room's script runs (logo FMV, then the pulsing logo scene); the title screen reads the buttons while it is the scene.
    if (world.movie_pending()) {
      start_movie(world.take_movie());
      return;
    }
    if (world.menu_pending()) {
      world.take_menu();
      world.menu_closed();
    }
    // A title-scene battle request is dropped (see scene_battle).
    scene_battle();
    if (world.room_name() == game::kTitleRoom) {
      const auto ph = flow.title().phase();
      flow.set_title_scene_fading(world.fade_level() > 0.0f);
      apply_flow_action(flow.update(in, static_cast<float>(dt)));
      // Cancel brought the prompt back from the menu: the room's song starts again; the scene keeps running.
      if (ph == ui::TitleScreen::Phase::Menu && flow.title().phase() == ui::TitleScreen::Phase::Prompt) world.restart_song();
      // Hold the idle timer from the press on the prompt (the room's script stops counting on Start), in the menu, and while the
      // Debug free camera is on (no attract demo / opening FMV while flying the sea).
      if (ph == ui::TitleScreen::Phase::Menu || ph == ui::TitleScreen::Phase::FadeOut || flow.title().leaving_prompt() || game::free_cam().on())
        world.vm().set_var(0x404, 0);
    // An attract demo is running: any button returns to the title logo.
    } else if (game::GameFlow::any_button(in)) {
      if (world.load_room(game::kTitleRoom, 1)) flow.title().restart_prompt(), flow.set_title_logo_ready(true);
    }
    if (flow.scene_mode()) {
      apply_loop_speed(1.0f, true);
      world.update(platform::Input{}, ticks);
      // An attract demo room that could not be entered: the title starts again.
      if (world.take_room_lost()) flow.start(game::FlowState::Title);
    }
    if (title_bd.running() && world.room_name() == game::kTitleRoom)
      for (int i = 0; i < ticks; ++i) title_bd.tick();
    return;
  }
  if (flow_ready && flow.owns_screen()) {
    apply_flow_action(flow.update(in, static_cast<float>(dt)));
    if (flow.take_rename_finished()) close_field_screen(kScreenFadeIn);
    if (flow.ng_plus_active()) {
      // the list stays up
    } else if (flow.take_ng_plus_result() == game::GameFlow::NgPlusResult::NewGamePlus) {
      // New Game+: the state was replaced in place; the field takes its variables (0x7E = 2, MAP_ID 8, disc 1) and party, then the
      // ending room's script goes on (it names Serge, the dream party, then records its DC jump, which movie 2's end takes).
      autosave.note_load();
      world.restore_vars();
      // The previous map id becomes 8 (opn_a01i then has PREVIOUS_MAP_ID 8).
      world.vm().set_room_register(8);
      world.state_edited();
      world.menu_closed();
    }
    if (flow.take_party_finished()) {
      // The party changed: rebind the party entities and models.
      world.state_edited();
      close_field_screen(kPartyFadeIn);
    }
    return;
  }
  if (battle_in_field) {
    // The results screen: the rewards are written back when it has exited.
    if (results_ok && results.active()) {
      results.update(static_cast<float>(dt), in);
      if (results.done()) finish_field_battle(true);
      return;
    }
    // Retry battle: the choice after a wipe, or the limited menu before the battle starts again.
    if (retry_step(in, dt, ticks)) return;
    apply_loop_speed(loop_speed.battle_factor, false);
    battle.update(static_cast<float>(dt) * loop_speed.battle_factor, in);
    // A versus battle has no results screen and writes nothing back.
    if (battle.finished() && versus_running) finish_versus_battle();
    else if (battle.finished() && retry_offered()) open_retry();
    else if (battle.finished() && !(results_ok && battle.battle() && results.open(*battle.battle(), battle_scene))) finish_field_battle();
    return;
  }
  // Some room exits want the frame shown at the exit captured.
  if (world_ok && world.capture_wanted())
    ctx.request_capture([this](std::vector<u8>&& pixels, u32 width, u32 height) {
      world.set_captured_frame(std::move(pixels), width, height);
    });
  if (menu_ok && !menu.closed()) {
    menu.update(in, ticks);
    if (menu.closed()) {
      // Save/Load > Load: start the slot like Continue.
      if (auto lr = menu.take_load_request()) {
        ui::SlotEntry entry;
        entry.card = lr->card;
        entry.slot = lr->slot;
        entry.block = lr->block;
        entry.data = std::move(lr->data);
        log::info("menu: load slot {}", entry.slot);
        menu_from_script = false;
        if (flow_ready) apply_flow_action(flow.load_slot(entry));
        return;
      }
      world.state_edited();
      if (menu.saved()) record_slot("save");
      // The menu hands the skin byte back to the field as variable 0x44.
      world.vm().set_var(script::var::kCurrentFrame, flow.game_state().skin);
      world.fade_screen_sounds(false);
      if (menu_from_script) world.menu_closed(menu.saved() ? 1 : 0);
      menu_from_script = false;
      world.fade_in_from_black(kScreenFadeIn);
      world.lock_input(kScreenInputLock, kMenuButtonWait);
      log::info("fade: field fade-in after menu close (0x10 ticks)");
    }
    return;
  }
  // The party screen owns the input until its closing fade has run.
  if (party_ok && party_screen.active()) {
    if (const int sfx = party_screen.update(in, static_cast<float>(dt))) ui_sfx(sfx);
    if (party_screen.take_finished()) {
      // The Relief Charm variant stores the relief member.
      if (party_screen.kind() == ui::PartyScreen::Kind::Relief) {
        world.game_state().slot.set_relief(party_screen.relief_result());
      } else {
        world.game_state().slot.set_party(party_screen.result());
        if (const std::vector<int> reserve = party_screen.reserve_result(); !reserve.empty()) world.game_state().slot.set_reserve(reserve);
        // The party changed: rebind the party entities and models.
        world.state_edited();
      }
      close_field_screen(kPartyFadeIn);
    }
    return;
  }
  if (save_popup_open) {
    step_save_popup(in, dt, ticks);
    return;
  }
  // The Grand Slam picker owns the input until the picks are written; they are the party of the monster-party battle that follows.
  if (monster_picker_ok && monster_picker.active()) {
    if (const int sfx = monster_picker.update(in, static_cast<float>(dt))) ui_sfx(sfx);
    if (monster_picker.take_finished()) {
      world.set_monster_party(monster_picker.result());
      world.set_picker_backdrop(false);
      world.menu_closed();
    }
    return;
  }
  // A room load clears the field windows, a held key-item list with them.
  if (key_popup_ok && key_popup.active() && world.room_loads() != key_popup_room) key_popup.close();
  // Modal: the field waits while the key-item list is up (a held list neither runs nor draws, the field goes on).
  if (key_popup_ok && key_popup.active() && !world.key_list_held()) {
    // The Item key / pad-button key-item list: the stick / arrows move the hand.
    const int dx = (platform::action_pressed(in, platform::Action::Right) || (in.pad_connected && in.pad_pressed[SDL_GAMEPAD_BUTTON_DPAD_RIGHT])) -
                   (platform::action_pressed(in, platform::Action::Left) || (in.pad_connected && in.pad_pressed[SDL_GAMEPAD_BUTTON_DPAD_LEFT]));
    const int dy = (platform::action_pressed(in, platform::Action::Down) || (in.pad_connected && in.pad_pressed[SDL_GAMEPAD_BUTTON_DPAD_DOWN])) -
                   (platform::action_pressed(in, platform::Action::Up) || (in.pad_connected && in.pad_pressed[SDL_GAMEPAD_BUTTON_DPAD_UP]));
    // Confirm uses the item (sfx 8) or refuses it (0x18); cancel / the list button closes (6). RDE pad: B cancels, X (the list button) closes.
    const bool cancel = platform::action_pressed(in, platform::Action::Cancel) || in.key_pressed[SDL_SCANCODE_ESCAPE] ||
                        platform::action_pressed(in, platform::Action::Item) ||
                        (in.pad_connected && (in.pad_pressed[SDL_GAMEPAD_BUTTON_EAST] || in.pad_pressed[SDL_GAMEPAD_BUTTON_WEST]));
    if (const int sfx = key_popup.list_input(dx, dy, confirm_edge(in), cancel)) ui_sfx(sfx);
    if (const int used = key_popup.take_used()) {
      log::info("key item list: used {}", used);
      world.use_key_item(used);
    }
    if (const int refused = key_popup.take_refused()) world.refuse_key_item(refused);
    key_popup.update(static_cast<float>(dt));
    if (!key_popup.active()) world.lock_input(kKeyListInputLock);
    return;
  }
  // Item key (F / R) / pad button (RDE; pad: X = key items): the key-item list panel opens straight over the field, without the main menu.
  if (key_popup_ok && !key_popup.active() && menu_ok && world_ok && world.view().loaded() && !world.menu_active() && !world.battle_active() && world.idle() && !world.input_locked() && menu.closed() &&
      (platform::action_pressed(in, platform::Action::Item) || (in.pad_connected && in.pad_pressed[SDL_GAMEPAD_BUTTON_WEST]))) {
    std::vector<ui::KeyItemPopup::ListEntry> list;
    for (const int id : world.game_state().key_items()) {
      const std::string nm = id < static_cast<int>(tables.key_item_names.size()) ? tables.key_item_names[static_cast<size_t>(id)] : std::string("?");
      list.push_back({id, import::utf8_to_u32(nm), world.key_item_usable(id)});
    }
    const ui::GameState& kgs = world.game_state();
    key_popup.set_style(platform::art_is_hd(config.art_mode), kgs.option(ui::opt::kCustomWindow) ? kgs.skin : 0, lang == import::Lang::Jp);
    // Row names come from the system messages in the text language.
    key_popup.set_language(lang);
    std::string ids;
    for (const auto& entry : list) ids += std::to_string(entry.id) + (entry.enabled ? " " : "(off) ");
    log::info("key item list: opened, owned {}", ids);
    // The list opens without a sound.
    key_popup.open_list(std::move(list));
    key_popup_room = world.room_loads();
    return;
  }
  // Start (RDE: pad Start, keyboard Space): the pause screen over the frozen field / world map, message windows and cutscenes included.
  if (pause_ok && world_ok && world.view().loaded() && world.pause_allowed() && menu.closed() &&
      (in.key_pressed[platform::kStartKey] || start_tap)) {
    open_pause();
    log::info("pause: opened (vibration {}, world names row {})", pause_screen.vibration(), pause_screen.world_row());
    return;
  }
  if (shop_open) {
    shop.update(in, ticks);
    if (shop.closed()) {
      shop_open = false;
      world.state_edited();
      close_field_screen(kScreenFadeIn);
    }
    return;
  }
  if (!world_ok || !world.view().loaded()) return;
  if (world.menu_pending() && controlled && config.debug_skip_menus) {
    // [Debug] SkipMenus: a screen a script opens (a save point's menu, a shop, name entry) closes at once, as when the player backs
    // out of it (var 0x4C = 0: not saved); the scene goes on. A trace notes it (`u <tick> <kind>`).
    const int kind = static_cast<int>(world.take_menu().kind);
    world.menu_closed();
    if (auto* trace = world.vm().trace()) trace->notes.push_back(std::format("u {} {}", trace->tick, kind));
    log::info("menu: kind {} skipped ([Debug] SkipMenus)", kind);
  } else if (world.menu_pending()) {
    handle_script_menu(world.take_menu());
    return;
  }
  if (world.movie_pending() && controlled && config.debug_skip_movies) {
    world.take_movie();
    world.movie_finished();
    world.lock_input(kMovieInputLock);
    log::info("movie: skipped ([Debug] SkipMovies)");
  } else if (world.movie_pending()) {
    start_movie(world.take_movie());
    return;
  }
  // The Menu key (I / Tab) / pad Y opens the menu (Start = the pause screen).
  if (menu_ok && !world.menu_active() && !world.battle_active() && world.menu_idle() && world.menu_key_allowed() &&
      !(key_popup_ok && key_popup.active()) &&
      (platform::action_pressed(in, platform::Action::Menu) || (in.pad_connected && in.pad_pressed[SDL_GAMEPAD_BUTTON_NORTH]))) {
    // Fade to black, then open the menu.
    if (flow_ready) {
      log::info("fade: menu-open fade-out started");
      flow.begin_menu_open_fade();
      world.fade_screen_sounds(true);
    } else {
      open_main_menu(false);
    }
    return;
  }
  // The field loop: its own ticks under fast / slow mode, drawn at their interpolation.
  apply_loop_speed(loop_speed.on ? loop_speed.field_factor : 1.0f, true);
  if (loop_speed.on) step.alpha = loop_speed.field.alpha;
  world.set_save_point_heal(features.enabled(features::kSavePointsHeal));
  world.update(in, loop_speed.on ? loop_speed.field.ticks : ticks);
  // A room change that could not enter its room leaves nothing to play in: back to the title, as a failed game-over room load does.
  if (world.take_room_lost()) {
    if (flow_ready) flow.start(game::FlowState::Title);
    return;
  }
  if (flow_ready && config.auto_save && have_save_dat && !save_path.empty() && world.view().loaded() && flow.state() == game::FlowState::Field) {
    // RDE auto-save on a location change: card 1 slot 0 in the save.dat the Save menu uses, and / or the OpenCross page's
    // auto-save (Autosave::targets: each only where saves already exist; with none anywhere, the OpenCross page).
    // A mod room's internal id is folded into 0x8000.. (no game room's id) so a move between rooms still reads as one.
    const int map = std::max(world.map_id(), 0);
    const u16 location = static_cast<u16>(game::ModRooms::internal(map) ? 0x8000 | (map & 0x7FFF) : map);
    if (autosave.update({location, world.can_save(), world.map_id(), world.entrance_param()})) {
      world.capture_state();
      const game::Autosave::Targets targets = game::Autosave::targets(&save_dat, &oc_saves);
      bool written = false;
      try {
        if (targets.card && game::Autosave::write(save_dat, flow.game_state().slot)) {
          save_dat.save(save_path);
          written = true;
        }
        if (targets.page) {
          game::Autosave::write(oc_saves, flow.game_state().slot);
          written = true;
        }
      } catch (const std::exception& error) {
        log::warn("autosave failed: {}", error.what());
      }
      if (written) {
        log::info("autosave: map {:#x} written ({}{})", world.map_id(), targets.card ? "card 1" : "", targets.page ? (targets.card ? " + OpenCross" : "OpenCross") : "");
        // RDE's "AUTO SAVE" strip.
        if (feature_icons_ok) feature_icons.show_autosave();
        record_slot("autosave");
      }
    }
  }
  if (flow_ready) {
    flow.note_field(world.room_name());
  }
  // The effects library + JP HUD fonts load on worker threads from the title / first room, not at the first encounter.
  if (battle_ready && !battle_warmed && flow_ready) battle.warm_up(), battle_warmed = true;
  const bool skip_battle = controlled && !config.debug_skip_battles.empty();
  if (world.battle_requested() && !skip_battle) {
    // Fallback (a no-op when warmed): the JP fonts load on a worker thread during the swirl.
    if (!fb_prefetched && battle_ready) battle.prefetch_fonts(), fb_prefetched = true;
    // From the request on (the swirl is ~105 ticks of idle time) the load runs ~3 ms per frame; not on the frames that start the effect.
    if (++fb_req_frames >= 4) field_battle_load_step();
  } else {
    fb_prefetched = false;
    fb_req_frames = 0;
  }
  // A title-scene (attract demo) request that arrived while the view was not loaded (room change) is never a real battle: the dummy
  // title party was wiped and the GAME OVER panel showed.
  if (world.battle_ready() && flow_ready && flow.scene_mode()) {
    world.take_battle();
    world.end_battle(0);
  } else if (world.battle_ready() && skip_battle) {
    // [Debug] SkipBattles: the hand-over played, the fight is not; the field comes back with the result. A trace notes it
    // (`b <tick> <battle id> <result>`).
    const int id = world.take_battle().battle_id;
    const std::vector<int>& results = config.debug_skip_battles;
    const int result = results[std::min(skipped_battles++, results.size() - 1)];
    world.end_battle(result);
    if (auto* trace = world.vm().trace()) trace->notes.push_back(std::format("b {} {} {}", trace->tick, id, result));
    log::info("battle: encounter {:#x} skipped as {} ([Debug] SkipBattles)", id, result);
  } else if (world.battle_ready() && (!battle_ready || battle.load_complete())) {
    // A late load keeps the field (white) up, never waits.
    start_field_battle();
  }
}

}  // namespace oc::app
