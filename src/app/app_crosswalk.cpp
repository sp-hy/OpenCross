// CrossWalk Protocol v1: local companion snapshots (HTTP+SSE on 127.0.0.1).
// Element allocate writeback: POST /api/v1/command → queue → game-thread GameState (out of battle).
#include "app/app.h"
#include "app/crosswalk_features.h"

#include <algorithm>
#include <array>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <exception>
#include <filesystem>
#include <fstream>
#include <functional>
#include <optional>
#include <sstream>
#include <string>
#include <tuple>
#include <vector>

#include "game/model_files.h"
#include "game/randomizer.h"
#include "ui/menu/menu_model.h"

#include <stb_image.h>
#include <stb_image_write.h>

#include "battle/battle.h"
#include "battle/rules.h"
#include "game/battle/hud_rules.h"
#include "core/element_icon.h"
#include "core/log.h"
#include "core/version.h"
#include "crosswalk/json_escape.h"
#include "crosswalk/server.h"
#include "crosswalk/snapshot.h"
#include "data/battlefields.h"
#include "data/bestiary.h"
#include "data/char_name.h"
#include "data/tables.h"
#include "import/ps1_font.h"
#include "import/spritefont.h"
#include "import/text.h"
#include "import/tim.h"
#include "movie/player.h"
#include "platform/paths.h"
#include "script/field_vm.h"
#include "ui/menu/game_state.h"
#include "ui/menu/ps1_art.h"
#include "ui/dialogue_box.h"
#include "ui/shop/shop_logic.h"
#include "ui/ps1_font.h"
#include "ui/window_frame.h"
#include "ui/world_name.h"

namespace oc::app {
namespace {

constexpr std::uint32_t kBurnPersist = 0x08u;

std::string mode_for(const App& /*unused*/, bool world_ok, bool flow_ready, bool battle_in_field, bool battle_ok,
                     bool movie_open, bool game_screen_up, bool options_open, bool results_up, game::FlowState flow_state,
                     bool field_visible) {
  if (movie_open) return "movie";
  if (results_up) return "results";
  if (battle_in_field || battle_ok) return "battle";
  // Title/Opening before in-game menus: flow.owns_screen() makes game_screen_up() true, but companion
  // must see mode=title (not menu) so Field chrome stays off under attract / New Game.
  if (flow_ready) {
    switch (flow_state) {
      case game::FlowState::Title:
        return "title";
      case game::FlowState::Opening:
        // Intro FMV uses mode=movie above. Once the world is playable in opn_* rooms,
        // companion must leave black and fade into Field.
        if (world_ok && field_visible) return "field";
        return "title";
      case game::FlowState::SlotSelect:
      case game::FlowState::NameEntry:
        // continue / name — still pre-world; title_phase_for keeps Kid
        return "menu";
      case game::FlowState::Field:
        break;
    }
  }
  // The in-game X/triangle menu (and its sub-screens) keeps the field companion open: only menus before the world exists are "menu".
  const bool in_world_play = flow_ready && flow_state == game::FlowState::Field && world_ok;
  if ((game_screen_up || options_open) && !in_world_play) return "menu";
  if (world_ok && (field_visible || in_world_play)) return "field";
  if (!world_ok) return "noData";
  return "booting";
}

std::string lower_ascii(std::string str);

// Companion boot / attract chrome. Values are passed in (App members are private to free helpers).
// Important: App::game_screen_up() is true during Title/SlotSelect/NameEntry (flow.owns_screen()).
// That must NOT map to "field" — the companion would paint the Field menu under attract / New Game.
std::string title_phase_for(bool world_ok, bool flow_ready, bool battle_in_field, bool battle_ok, bool movie_open,
                            bool game_screen_up, bool options_open, bool results_up, game::FlowState flow_state,
                            bool field_visible, bool title_logo_ready, bool scene_mode, bool in_title_room,
                            ui::TitleScreen::Phase title_ui_phase, const std::string& movie_name) {
  // A pre-title company-logo movie (its member name says "logo") is "seLogo": the companion drops Now Loading and holds black. Every other movie - the
  // opening FMV (a01op, which plays at boot while the title still has no logo) included - is "logo", the CrossWalk logo that fades in over it.
  if (movie_open) {
    std::string name = lower_ascii(movie_name);
    const bool company_logo = name.find("logo") != std::string::npos;
    return (company_logo && flow_ready && flow_state == game::FlowState::Title && !title_logo_ready) ? "seLogo" : "logo";
  }
  // Live battle / results own the companion even if flow still sits on Title (standalone [Debug] Battle).
  if (results_up || battle_in_field || battle_ok) return "field";
  // Title / continue / opening: companion keeps Kid (or logo) — never Field.
  if (flow_ready) {
    switch (flow_state) {
      case game::FlowState::SlotSelect:
      case game::FlowState::NameEntry:
        // Continue / name entry still show the title-menu Kid still on top — keep it on the companion
        // until the top screen actually fades (Opening / Title FadeOut).
        return "titleIdle";
      case game::FlowState::Opening:
        // During intro FMV: movie_open → "logo" above. After FMV, opn_* is playable world —
        // publish field so companion fades in (not stuck on fading/black).
        if (world_ok && field_visible) return "field";
        return "fading";
      case game::FlowState::Title: {
        if (!title_logo_ready) return "seLogo";
        // Attract demos: Kid title still + Press any button on the companion.
        if (scene_mode && world_ok && !in_title_room) return "attract";
        if (title_ui_phase == ui::TitleScreen::Phase::FadeOut) return "fading";
        if (title_ui_phase == ui::TitleScreen::Phase::Menu) return "titleIdle";
        // FadeIn / Prompt — Kid title still + flashing Press any button.
        return "prompt";
      }
      case game::FlowState::Field:
        break;
    }
  }
  // In-game overlays only (pause/menu/shop/etc.). Title owns_screen is handled above.
  if (results_up || battle_in_field || battle_ok || options_open) return "field";
  if (game_screen_up && flow_ready && flow_state == game::FlowState::Field) return "field";
  if (world_ok && field_visible && flow_ready && flow_state == game::FlowState::Field) return "field";
  // World up but not yet in Field play (boot / pre-flow): hold loading — never Field.
  if (!world_ok) return "loading";
  if (!flow_ready) return "loading";
  return "loading";
}

void append_cap(::oc::crosswalk::CompanionSnapshot& snap, const char* id) {
  for (const std::string& existing : snap.capabilities) {
    if (existing == id) return;
  }
  snap.capabilities.emplace_back(id);
}

std::string lower_ascii(std::string str) {
  for (char& ch : str) {
    if (ch >= 'A' && ch <= 'Z') ch = static_cast<char>(ch - 'A' + 'a');
  }
  return str;
}

// Why Party Swap / the Tele-Porter must stay shut right now, or empty. A script-locked member (Korcha while Mel is searched for, Kid joining at
// Cape Howl: the FE 5D party lock) is a mandatory party; an open dialog, a locked field or a scripted camera is a cutscene. Unknown state is open.
std::string party_swap_block_reason(const ui::GameState& gs, const game::FieldWorld* world) {
  try {
    for (const int member : gs.slot.party()) {
      if (member > 0 && gs.slot.char_flag(member, save::kCharLocked)) return "The party is fixed for now";
    }
  } catch (...) {
  }
  try {
    if (world && (world->dialogue_is_open() || world->input_locked() || world->camera_scripted())) return "Unavailable during this scene";
  } catch (...) {
  }
  return {};
}

// Party SWAP teleporter: replace party[slot] with an available roster character (out of battle).
// rejects Serge-locked / duplicate / unavailable quietly.
bool apply_party_swap(ui::GameState& gs, int party_slot, int incoming) {
  if (party_slot < 0 || party_slot >= 3) return false;
  if (incoming < 0 || !gs.available(incoming)) return false;
  std::array<int, 3> party = gs.slot.party();
  const int outgoing = party[static_cast<size_t>(party_slot)];
  if (outgoing == incoming) return false;
  // Vanilla: Serge (0) is not swapped out of the active party via this teleporter.
  if (outgoing == 0) return false;
  for (int id : party) {
    // already seated
    if (id == incoming) return false;
  }
  party[static_cast<size_t>(party_slot)] = incoming;
  gs.slot.set_party(party);

  std::vector<int> reserve = gs.slot.reserve();
  for (int& slot : reserve) {
    if (slot == incoming) slot = -1;
  }
  if (outgoing >= 0) {
    bool seated = false;
    for (int& slot : reserve) {
      if (slot < 0) {
        slot = outgoing;
        seated = true;
        break;
      }
    }
    if (!seated) reserve.push_back(outgoing);
  }
  if (!reserve.empty()) gs.slot.set_reserve(reserve);
  gs.slot.stamp_preview_party();
  return true;
}

// Roster pane: swap two available recruited characters (active or reserve). Unrecruited ids are refused.
bool apply_roster_place_swap(ui::GameState& gs, int a, int b) {
  if (a < 0 || b < 0 || a == b) return false;
  if (!gs.available(a) || !gs.available(b)) return false;
  std::array<int, 3> party = gs.slot.party();
  int ia = -1, ib = -1;
  for (int i = 0; i < 3; ++i) {
    if (party[static_cast<size_t>(i)] == a) ia = i;
    if (party[static_cast<size_t>(i)] == b) ib = i;
  }
  if (ia >= 0 && ib >= 0) {
    if (a == 0 || b == 0) return false;
    std::swap(party[static_cast<size_t>(ia)], party[static_cast<size_t>(ib)]);
    gs.slot.set_party(party);
    gs.slot.stamp_preview_party();
    return true;
  }
  if (ia >= 0) return apply_party_swap(gs, ia, b);
  if (ib >= 0) return apply_party_swap(gs, ib, a);
  std::vector<int> reserve = gs.slot.reserve();
  int ra = -1, rb = -1;
  for (int i = 0; i < static_cast<int>(reserve.size()); ++i) {
    if (reserve[static_cast<size_t>(i)] == a) ra = i;
    if (reserve[static_cast<size_t>(i)] == b) rb = i;
  }
  if (ra < 0) {
    reserve.push_back(a);
    ra = static_cast<int>(reserve.size()) - 1;
  }
  if (rb < 0) {
    reserve.push_back(b);
    rb = static_cast<int>(reserve.size()) - 1;
  }
  std::swap(reserve[static_cast<size_t>(ra)], reserve[static_cast<size_t>(rb)]);
  gs.slot.set_reserve(reserve);
  gs.slot.stamp_preview_party();
  return true;
}

bool is_combat_op(const std::string& op) {
  return op == "attack" || op == "defend" || op == "run" || op == "element_cast" || op == "cast" ||
         op == "battle_element" || op == "battle_swap" || op == "focus" || op == "element_menu" ||
         op == "form" || op == "engage" || op == "end_turn" || op == "endturn" || op == "select_unit" ||
         op == "select_pc" || op == "switch_unit" || op == "menu_back" || op == "press_row" || op == "menu_row" || op == "set_target";
}

int combat_actor(const ::oc::crosswalk::ElementCommand& cmd) {
  if (cmd.char_id >= 0) return cmd.char_id;
  if (cmd.row >= 0) return cmd.row;
  return 0;
}

// Key-item activation via FieldWorld (sets USED_KEY_ITEM / opens Tele-Porter / Smith / Relief paths).
// missing ownership or FieldWorld refuse is ignored.
bool apply_key_item(game::FieldWorld& world, ui::GameState* gs, const ::oc::crosswalk::ElementCommand& cmd) {
  const int item = cmd.element_id > 0 ? cmd.element_id : cmd.char_id;
  if (item < 1) return false;
  if (gs && !gs->has_key_item(item)) return false;
  if (item == 1 && gs && !party_swap_block_reason(*gs, &world).empty()) return false;
  world.use_key_item(item);
  return true;
}

// In-battle combat writeback → BattleView::companion_command (same path as a confirmed menu pick).
bool apply_combat_command(game::BattleView& view, const ::oc::crosswalk::ElementCommand& cmd) {
  if (!view.battle()) return false;
  const std::string op = lower_ascii(cmd.op);
  // Party-card tap: switch active PC (not a rules Command::Kind).
  if (op == "select_unit" || op == "select_pc" || op == "switch_unit") {
    int slot = cmd.row;
    if (slot < 0) slot = cmd.char_id;
    if (slot < 0) slot = cmd.target;
    return view.companion_select_pc(slot);
  }
  if (op == "menu_back") return view.companion_back();
  if (op == "set_target" || op == "target") return view.companion_set_target(cmd.target);
  if (op == "press_row" || op == "menu_row") return view.companion_press_row(cmd.row);
  battle::Command battle_cmd;
  battle_cmd.actor = combat_actor(cmd);
  battle_cmd.target = cmd.target;
  battle_cmd.cell = cmd.cell >= 0 ? cmd.cell : (cmd.element_id > 0 && op != "attack" ? cmd.element_id : -1);
  battle_cmd.swap_in = cmd.swap_in >= 0 ? cmd.swap_in : cmd.target_char;
  battle_cmd.form = cmd.form;
  battle_cmd.chain = cmd.chain;
  if (op == "attack") {
    battle_cmd.kind = battle::Command::Kind::Attack;
    if (battle_cmd.chain.empty() && cmd.element_id >= 0 && cmd.element_id <= 2) battle_cmd.chain.push_back(cmd.element_id);
    if (battle_cmd.chain.empty()) battle_cmd.chain.push_back(0);
  } else if (op == "defend") {
    battle_cmd.kind = battle::Command::Kind::Defend;
  } else if (op == "run") {
    battle_cmd.kind = battle::Command::Kind::Run;
  } else if (op == "element_cast" || op == "cast" || op == "battle_element") {
    battle_cmd.kind = battle::Command::Kind::Element;
    if (battle_cmd.cell < 0) return false;
  } else if (op == "battle_swap") {
    battle_cmd.kind = battle::Command::Kind::Swap;
  } else if (op == "focus") {
    battle_cmd.kind = battle::Command::Kind::Focus;
  } else if (op == "element_menu") {
    battle_cmd.kind = battle::Command::Kind::ElementMenu;
  } else if (op == "form") {
    battle_cmd.kind = battle::Command::Kind::Form;
  } else if (op == "engage") {
    battle_cmd.kind = battle::Command::Kind::Engage;
  } else if (op == "end_turn" || op == "endturn") {
    battle_cmd.kind = battle::Command::Kind::EndTurn;
  } else {
    return false;
  }
  return view.companion_command(battle_cmd);
}

// Companion writeback: apply one queued command to mutable GameState.
// illegal ops / Why rejects are ignored; drain always forces a fresh snapshot.
bool apply_write_command(ui::GameState& gs, const ::oc::crosswalk::ElementCommand& cmd) {
  try {
    const std::string op = lower_ascii(cmd.op);
    const int character = cmd.char_id;

    // ---- element allocate ----
    if (op == "place") {
      if (character < 0 || cmd.row < 0 || cmd.col < 0 || cmd.element_id <= 0) return false;
      return gs.place(character, cmd.row, cmd.col, cmd.element_id, platform::cheats().more_summons) == ui::Why::Ok;
    }
    if (op == "remove") {
      if (character < 0 || cmd.row < 0 || cmd.col < 0) return false;
      const ui::Why why = gs.remove(character, cmd.row, cmd.col);
      return why == ui::Why::Ok || why == ui::Why::Empty;
    }
    if (op == "swap") {
      // Grid↔grid cell swap on one character.
      if (character < 0 || cmd.row < 0 || cmd.col < 0 || cmd.row_b < 0 || cmd.col_b < 0) return false;
      return gs.swap(character, cmd.row, cmd.col, cmd.row_b, cmd.col_b) == ui::Why::Ok;
    }
    if (op == "clear" || op == "clear_all" || op == "removeall" || op == "remove_all") {
      if (character < 0) return false;
      gs.clear_all(character);
      return true;
    }
    if (op == "fill") {
      if (character < 0) return false;
      gs.auto_fill(character, /*reset=*/false);
      return true;
    }
    if (op == "autofill" || op == "auto" || op == "auto_fill" || op == "autoallocate") {
      if (character < 0) return false;
      gs.auto_fill(character, /*reset=*/true);
      return true;
    }

    // ---- equipment ----
    if (op == "equip") {
      // row carries equip slot (0 weapon, 1 armour, 2..4 accessories). itemId in element_id (0 = unequip accessory).
      if (character < 0 || cmd.row < 0) return false;
      return gs.equip(character, cmd.row, cmd.element_id);
    }
    if (op == "unequip_accessories" || op == "unequipall" || op == "unequip_all") {
      if (character < 0) return false;
      gs.unequip_accessories(character);
      return true;
    }

    // ---- party SWAP teleporter ----
    if (op == "party_swap" || op == "partyswap" || op == "swap_party") {
      // charId = current party member being replaced; targetCharId = incoming roster id.
      // Prefer explicit party slot in `row` when provided (0..2); else find charId in party.
      int slot = cmd.row;
      if (slot < 0 || slot > 2) {
        if (character < 0) return false;
        const std::array<int, 3> party = gs.slot.party();
        slot = -1;
        for (int i = 0; i < 3; ++i) {
          if (party[static_cast<size_t>(i)] == character) {
            slot = i;
            break;
          }
        }
      }
      if (!party_swap_block_reason(gs, nullptr).empty()) return false;
      return apply_party_swap(gs, slot, cmd.target_char);
    }
    if (op == "roster_swap" || op == "rosterswap") {
      if (!party_swap_block_reason(gs, nullptr).empty()) return false;
      if (!gs.has_key_item(1)) return false;
      return apply_roster_place_swap(gs, character, cmd.target_char);
    }

    // ---- options / settings ----
    if (op == "set_option" || op == "option") {
      // element_id carries the option mask; `on` enables/clears the bit.
      const std::uint16_t mask = static_cast<std::uint16_t>(cmd.element_id & 0xFFFF);
      if (mask == 0) return false;
      gs.set_option(mask, cmd.on);
      if (mask == ui::opt::kCustomWindow && !cmd.on) {
        gs.skin = 0;
        gs.store_window_frame();
      }
      return true;
    }
    if (op == "set_skin" || op == "window_skin" || op == "set_window_skin") {
      // element_id = skin byte 0..14; require owned bit in slot.frames (allow if mask empty).
      const int skin = cmd.element_id;
      if (skin < 0 || skin > 14) return false;
      const std::uint16_t owned = gs.slot.frames & 0x7FFF;
      if (owned != 0 && ((owned >> skin) & 1) == 0) return false;
      gs.skin = static_cast<std::uint8_t>(skin);
      gs.set_option(ui::opt::kCustomWindow, true);
      gs.store_window_frame();
      return true;
    }

    // ---- element use (heal/cure from bag, out of battle) ----
    if (op == "use_element" || op == "use") {
      // elementId = bag element; targetCharId or charId = heal target.
      const int id = cmd.element_id;
      const int target = cmd.target_char >= 0 ? cmd.target_char : character;
      if (id <= 0 || target < 0) return false;
      return gs.use_element(id, target) == ui::Why::Ok;
    }
  } catch (...) {
  }
  return false;
}

void store_feature(platform::Config& config, const std::string& key, int value) {
  for (auto& entry : config.features) {
    if (entry.first == key) {
      entry.second = std::to_string(value);
      return;
    }
  }
  config.features.emplace_back(key, std::to_string(value));
}

bool apply_cheat(platform::Config& config, const features::Resolved& feats, const ::oc::crosswalk::ElementCommand& cmd, bool toggle) {
  platform::Cheats& cheats = config.cheats;
  std::string key = lower_ascii(cmd.name);
  if (key.empty()) {
    // Optional numeric id map for curl convenience.
    switch (cmd.element_id) {
      case 1: key = "no_encounters"; break;
      case 2: key = "battle_boost"; break;
      case 3: key = "auto_battle"; break;
      case 4: key = "god_mode"; break;
      case 5: key = "max_stamina"; break;
      case 6: key = "free_elements"; break;
      case 7: key = "no_clip"; break;
      case 8: key = "always_hit"; break;
      case 9: key = "fast_mode"; break;
      case 10: key = "slow_mode"; break;
      default: return false;
    }
  }
  // Normalize aliases.
  if (key == "noencounters" || key == "no-encounters") key = "no_encounters";
  if (key == "battleboost" || key == "battle-boost") key = "battle_boost";
  if (key == "autobattle" || key == "auto-battle") key = "auto_battle";
  if (key == "godmode" || key == "god-mode") key = "god_mode";
  if (key == "maxstamina" || key == "max-stamina") key = "max_stamina";
  if (key == "freeelements" || key == "free-elements") key = "free_elements";
  if (key == "noclip" || key == "no-clip") key = "no_clip";
  if (key == "alwayshit" || key == "always-hit" || key == "hit") key = "always_hit";
  if (key == "fast" || key == "fastmode" || key == "fast-mode" || key == "fast_forward" || key == "fastforward")
    key = "fast_mode";
  if (key == "slow" || key == "slowmode" || key == "slow-mode" || key == "slow_mo" || key == "slowmo") key = "slow_mode";
  if (key == "hd_sd" || key == "hdsd" || key == "hd-sd" || key == "art_mode" || key == "artmode" || key == "hd" ||
      key == "sd" || key == "remaster" || key == "ps1")
    key = "hd_sd";

  // Companion HD/SD: flip Remaster↔PS1 for art + music together, plus a PS1 graphics pack.
  // Also sets [Video] FrameCap (OpenCross frame-rate limit): HD → 60, SD → 30.
  if (key == "hd_sd") {
    const bool want_hd = toggle ? !platform::art_is_hd(config.art_mode) : cmd.on;
    // SD (the PS1 4:3 look) switches Widescreen off - the one other setting the toggle touches. HD restores it only if SD turned it off.
    static bool wide_cleared_by_sd = false;
    static bool packed_by_sd = false;
    static bool prev_jitter = false, prev_ps1_gfx = false, prev_ps1_ui = false, prev_legacy = true;
    static bool prev_outlines = false, prev_rim = false, prev_spell_rim = false, prev_cast_glow = false;
    static platform::FullscreenShader prev_shader = platform::FullscreenShader::Off;
    if (want_hd) {
      config.art_mode = platform::ArtMode::Hd;
      config.bgm_source = "remastered";
      // [Video] FrameCap — live via FrameLimiter::wait each frame
      config.frame_cap = 60;
      if (wide_cleared_by_sd) config.widescreen = true;
      wide_cleared_by_sd = false;
      if (packed_by_sd) {
        config.ps1_jitter = prev_jitter;
        config.ps1_res_graphics = prev_ps1_gfx;
        config.ps1_res_ui = prev_ps1_ui;
        config.legacy_field_models = prev_legacy;
        config.fullscreen_shader = prev_shader;
        config.outlines = prev_outlines;
        config.rim = prev_rim;
        config.spell_rim = prev_spell_rim;
        config.cast_glow = prev_cast_glow;
        packed_by_sd = false;
      }
    } else {
      config.art_mode = platform::ArtMode::Original;
      config.bgm_source = "original";
      // [Video] FrameCap — SD companion / PS1 look
      config.frame_cap = 30;
      if (config.widescreen) {
        config.widescreen = false;
        wide_cleared_by_sd = true;
      }
      if (!packed_by_sd) {
        prev_jitter = config.ps1_jitter;
        prev_ps1_gfx = config.ps1_res_graphics;
        prev_ps1_ui = config.ps1_res_ui;
        prev_legacy = config.legacy_field_models;
        prev_shader = config.fullscreen_shader;
        prev_outlines = config.outlines;
        prev_rim = config.rim;
        prev_spell_rim = config.spell_rim;
        prev_cast_glow = config.cast_glow;
        packed_by_sd = true;
      }
      // SD pack: PS1 jitter / UI / graphics / legacy models / composite; off: outlines, rim, cast glow.
      config.ps1_jitter = true;
      config.ps1_res_graphics = true;
      config.ps1_res_ui = true;
      config.legacy_field_models = true;
      config.fullscreen_shader = platform::FullscreenShader::Composite;
      config.outlines = false;
      config.rim = false;
      config.spell_rim = false;
      config.cast_glow = false;
    }
    return true;
  }

  if (key == "battle_ui" || key == "battleui" || key == "battle-ui" || key == "battleui_mode") {
    int mode = cmd.on ? 2 : 0;
    if (!cmd.value.empty()) {
      const std::string word = lower_ascii(cmd.value);
      mode = word.starts_with("top") ? 1 : word.starts_with("bottom") ? 2 : 0;
    } else if (toggle) {
      mode = (feats.value(features::kDualScreenCompanion, "BattleUi") + 1) % 3;
    }
    store_feature(config, "DualScreenCompanion.BattleUi", mode);
    return true;
  }

  // Stat Boosts: 0 Active Party Only, 1 Active + Swapped, 2 Active Plus Reserve, 3 Full roster growth and heals.
  if (key == "stat_boosts" || key == "statboosts" || key == "stat-boosts" || key == "shared_growth" ||
      key == "sharedgrowth" || key == "growth_for_everyone") {
    int mode = cmd.on ? 3 : 0;
    if (!cmd.value.empty()) {
      if (cmd.value == "on" || cmd.value == "true" || cmd.value == "full" || cmd.value == "roster") mode = 3;
      else if (cmd.value == "reserve") mode = 2;
      else if (cmd.value == "swapped") mode = 1;
      else mode = std::atoi(cmd.value.c_str());
    }
    crosswalk_features::set_stat_boosts(config, mode, toggle);
    return true;
  }

  // Audio buses + rumble intensity (Customize / companion Chrono Cross settings).
  // Companion sends element_id as music/sfx 0..100 or rumble half-steps (0..6 → 0.0..3.0).
  auto parse_unit01 = [&](float fallback) -> float {
    if (!cmd.value.empty()) {
      try {
        const float v = std::stof(cmd.value);
        if (v > 1.0f) return std::clamp(v / 100.0f, 0.0f, 1.0f);
        return std::clamp(v, 0.0f, 1.0f);
      } catch (...) {
      }
    }
    if (cmd.element_id >= 0 && cmd.element_id <= 100) return static_cast<float>(cmd.element_id) / 100.0f;
    return fallback;
  };
  if (key == "master_volume" || key == "master" || key == "master_vol") {
    config.master = parse_unit01(config.master);
    return true;
  }
  if (key == "music_volume" || key == "music" || key == "bgm_volume" || key == "bgm") {
    config.music = parse_unit01(config.music);
    return true;
  }
  if (key == "sfx_volume" || key == "sfx" || key == "sound_volume" || key == "sound") {
    config.sfx = parse_unit01(config.sfx);
    return true;
  }
  if (key == "ambience" || key == "ambience_volume" || key == "menu_sfx" || key == "menu_sfx_volume") {
    float* volume = crosswalk_features::extra_volume(config, key);
    if (!volume) return false;
    *volume = parse_unit01(*volume);
    return true;
  }
  if (key == "voice_volume" || key == "voice") {
    float unit = parse_unit01(static_cast<float>(config.voice_volume) / 100.0f);
    config.voice_volume = std::clamp(static_cast<int>(std::lround(unit * 100.0f)), 0, 100);
    return true;
  }
  if (key == "rumble_intensity" || key == "rumble" || key == "vibration_intensity" || key == "rumble_scale") {
    float* rumble = crosswalk_features::extra_volume(config, "rumble");
    if (!rumble) return false;
    float ri = -1.0f;
    if (!cmd.value.empty()) {
      try {
        ri = std::stof(cmd.value);
      } catch (...) {
        ri = -1.0f;
      }
    }
    if (ri < 0.0f && cmd.element_id >= 0 && cmd.element_id <= 6) ri = static_cast<float>(cmd.element_id) * 0.5f;
    if (ri < 0.0f) ri = *rumble;
    // Snap to 0.5 steps, clamp 0..3.
    ri = std::round(std::clamp(ri, 0.0f, 3.0f) * 2.0f) / 2.0f;
    if (toggle) {
      int step = static_cast<int>(std::lround(*rumble * 2.0f));
      step = (step + 1) % 7;
      ri = static_cast<float>(step) * 0.5f;
    }
    *rumble = ri;
    return true;
  }

  // RDE FastMode / SlowMode are exclusive session toggles on Config (not Cheats).
  if (key == "fast_mode" || key == "slow_mode") {
    const bool on = toggle ? (key == "fast_mode" ? !config.fast_mode : !config.slow_mode) : cmd.on;
    if (key == "fast_mode") {
      config.fast_mode = on;
      if (on) config.slow_mode = false;
    } else {
      config.slow_mode = on;
      if (on) config.fast_mode = false;
    }
    return true;
  }

  bool* slot = nullptr;
  if (key == "no_encounters") slot = &cheats.no_encounters;
  else if (key == "battle_boost") slot = &cheats.battle_boost;
  else if (key == "auto_battle") slot = &cheats.auto_battle;
  else if (key == "god_mode") slot = &cheats.god_mode;
  else if (key == "max_stamina") slot = &cheats.max_stamina;
  else if (key == "free_elements") slot = &cheats.free_elements;
  else if (key == "no_clip") slot = &cheats.no_clip;
  else if (key == "always_hit") slot = &cheats.always_hit;
  if (!slot) return false;
  *slot = toggle ? !*slot : cmd.on;
  return true;
}

// Drain companion → engine queue. Game-thread only.
// Out-of-battle: GameState + FieldWorld key-item path. In-battle: combat Command path (allocate/equip dropped).
// Cheats / dialogue log hooks are passed from App:: (private members). Returns true when queue was non-empty.
bool drain_element_commands(::oc::crosswalk::Server& server, platform::Config& config, const features::Resolved& feats, ui::GameState* gs,
                            game::FieldWorld* world, game::BattleView* battle, bool in_battle,
                            const std::function<void()>& open_log, const std::function<void()>& close_log,
                            const std::function<void(int)>& play_sfx,
                            const std::function<void()>& quick_save,
                            const std::function<void(const ::oc::crosswalk::ElementCommand&)>& play_fmv,
                            const std::function<void()>& pause_fmv, const std::function<void()>& stop_fmv,
                            const std::function<void(bool)>& power) {
  std::vector<::oc::crosswalk::ElementCommand> cmds = server.take_commands();
  if (cmds.empty()) return false;
  for (const ::oc::crosswalk::ElementCommand& cmd : cmds) {
    try {
      const std::string op = lower_ascii(cmd.op);
      try {
        log::info("crosswalk: op={} name={} value={} battle={} ff={} slow={}", op, cmd.name, cmd.value, in_battle ? 1 : 0,
                  config.fast_mode ? 1 : 0, config.slow_mode ? 1 : 0);
      } catch (...) {
      }
      // Dual Screen Astral FMV: top engine FMV + companion bottom sync.
      if (op == "astral_config" || op == "astral_handoff") {
        if (play_fmv) {
          try {
            ::oc::crosswalk::ElementCommand cfg = cmd;
            cfg.op = "astral_config";
            play_fmv(cfg);
          } catch (...) {
          }
        }
        continue;
      }
      if (op == "play_fmv" || op == "play_movie" || op == "astral_fmv" ||
          ((op == "set_cheat" || op == "cheat") && (lower_ascii(cmd.name) == "astral_fmv" || lower_ascii(cmd.name) == "astral"))) {
        if (play_fmv) {
          try {
            play_fmv(cmd);
          } catch (...) {
          }
        }
        continue;
      }
      if (op == "pause_fmv" || op == "pause_movie") {
        if (pause_fmv) {
          try {
            pause_fmv();
          } catch (...) {
          }
        }
        continue;
      }
      if (op == "stop_fmv" || op == "stop_movie" || op == "close_fmv") {
        if (stop_fmv) {
          try {
            stop_fmv();
          } catch (...) {
          }
        }
        continue;
      }
      if (op == "set_cheat" || op == "cheat" || op == "toggle_cheat" || op == "set_audio" || op == "audio") {
        const std::string cheat = lower_ascii(!cmd.name.empty() ? cmd.name : cmd.value);
        if (cheat == "hp_bars" || cheat == "hpbars" || cheat == "hp-bars") {
          const std::string mode = lower_ascii(cmd.value);
          const bool party = mode == "all" || mode == "party" || mode == "party_only";
          const bool foes = mode == "all" || mode == "foes" || mode == "foes_only";
          if (mode == "all" || mode == "party" || mode == "party_only" || mode == "foes" || mode == "foes_only" || mode == "off" ||
              mode == "all_off") {
            config.cheats.enemy_hp_mode = foes ? platform::EnemyHpMode::Always : platform::EnemyHpMode::Off;
            config.party_hp_bars = party;
          }
          continue;
        }
        (void)apply_cheat(config, feats, cmd, op == "toggle_cheat");
        continue;
      }
      if (op == "set_element_symbols" || op == "element_symbols") {
        config.element_symbols = cmd.on;
        continue;
      }
      if (op == "dual_screen_handshake" || op == "companion_handshake") {
        // Companion presence is already noted by POST /command. Handshake must not flip
        // DualScreenCompanion.Enabled or DualScreenAstralFmv; only dual_screen_power does that.
        continue;
      }
      if (op == "dual_screen_power") {
        const bool on = !(cmd.value == "0" || cmd.value == "off" || cmd.value == "false" || (!cmd.on && cmd.value == "power_off"));
        if (power) power(on);
        if (!on) break;
        continue;
      }
      if (op == "set_feature") {
        // Saved to [Features] as the settings tabs save it.
        const features::Feature* feature = features::find(features::table(), cmd.name);
        if (!feature || !feature->player || feature->settings.empty()) continue;
        const std::string prefix = std::string(feature->section) + ".";
        if (!cmd.setting.empty()) {
          for (const features::Setting& setting : feature->settings) {
            if (cmd.setting != setting.key) continue;
            const int value = std::clamp(std::atoi(cmd.value.c_str()), setting.min, setting.max);
            if (crosswalk_features::set_shared_setting(config, *feature, setting.key, value)) break;
            store_feature(config, prefix + setting.key, value);
            break;
          }
        } else if (feature->id == features::kRandomizer) {
          // Seed is slot 0. The randomizer is on while any of its switches is on.
          static constexpr const char* kSwitches[] = {"Items", "Elements", "Enemies", "StartGear", "StartElements"};
          bool any = false;
          for (const char* key : kSwitches) any = any || feats.value(features::kRandomizer, key) != 0;
          for (const char* key : kSwitches) {
            const std::string_view name = key;
            if (!cmd.on) store_feature(config, prefix + key, 0);
            else if (!any && (name == "Items" || name == "Elements")) store_feature(config, prefix + key, 1);
          }
        } else if (feature->id == features::kDualScreenCompanion) {
          if (power) power(cmd.on);
          if (!cmd.on) break;
        } else if (std::string_view(feature->settings.front().key) == "Enabled") {
          store_feature(config, prefix + "Enabled", cmd.on ? 1 : 0);
        }
        continue;
      }
      if (op == "play_sfx" || op == "sfx" || op == "menu_sfx") {
        // Companion UI sound, played in-engine.
        if (play_sfx) {
          const int id = cmd.element_id > 0 ? cmd.element_id : (cmd.char_id >= 0 ? cmd.char_id : 1);
          try { play_sfx(id); } catch (...) {}
        }
        continue;
      }
      if (op == "quick_save" || op == "quicksave" || op == "autosave_now") {
        if (quick_save) {
          try { quick_save(); } catch (...) {}
        }
        continue;
      }
      if (op == "open_dialogue_log" || op == "dialogue_log" || op == "open_log") {
        // Companion bottom-only log — never open (or keep) the top-screen Dialogue Log window.
        const bool companion_only = cmd.companion || (cmd.has_top && !cmd.top);
        if (companion_only) {
          if (close_log) {
            try {
              close_log();
            } catch (...) {
            }
          }
          continue;
        }
        if (open_log) open_log();
        continue;
      }
      if (op == "close_dialogue_log" || op == "close_log") {
        if (close_log) close_log();
        continue;
      }
      if (is_combat_op(op)) {
        if (in_battle && battle) (void)apply_combat_command(*battle, cmd);
        continue;
      }
      if (op == "use_key_item" || op == "key_item" || op == "use_key") {
        if (!in_battle && world) (void)apply_key_item(*world, gs, cmd);
        continue;
      }
      // Allocate / equip / party / options / heal: out of battle only (drop in battle).
      if (!in_battle && gs) {
        const bool swap_op = op == "party_swap" || op == "partyswap" || op == "swap_party" ||
                             op == "roster_swap" || op == "rosterswap";
        if (swap_op && !party_swap_block_reason(*gs, world).empty()) continue;
        const bool ok = apply_write_command(*gs, cmd);
        // Party SWAP updates SaveSlot but FieldWorld caches party_chars_ until sync —
        // without state_edited(), models only catch up on the next room change.
        if (ok && world && swap_op) {
          try { world->state_edited(); } catch (...) {}
        }
      }
    } catch (...) {
    }
  }
  return true;
}

std::vector<std::string> persist_status_names(std::uint8_t status) {
  std::vector<std::string> names;
  if (status & battle::st::kPoison) names.emplace_back("poison");
  if (status & kBurnPersist) names.emplace_back("burn");
  if (status & battle::st::kSprain) names.emplace_back("sprain");
  if (status & battle::st::kFlu) names.emplace_back("flu");
  return names;
}

std::vector<std::string> battle_status_names(std::uint32_t lo, std::uint32_t hi) {
  std::vector<std::string> names;
  if (lo & battle::st::kPoison) names.emplace_back("poison");
  if (lo & kBurnPersist) names.emplace_back("burn");
  if (lo & battle::st::kSprain) names.emplace_back("sprain");
  if (lo & battle::st::kFlu) names.emplace_back("flu");
  if (lo & battle::st::kKO) names.emplace_back("ko");
  if (lo & battle::st::kAfraid) names.emplace_back("afraid");
  if (lo & battle::st::kFatigued) names.emplace_back("fatigued");
  if (lo & battle::st::kAsleep) names.emplace_back("asleep");
  if (lo & battle::st::kDark) names.emplace_back("dark");
  if (lo & battle::st::kCursed) names.emplace_back("cursed");
  if (lo & battle::st::kConfused) names.emplace_back("confused");
  if (lo & battle::st::kDizzy) names.emplace_back("dizzy");
  if (lo & battle::st::kDefeated) names.emplace_back("defeated");
  if (hi & battle::st::kHiRegen) names.emplace_back("regen");
  if (hi & battle::st::kHiAbsorb) names.emplace_back("absorb");
  if (hi & battle::st::kHiImmune) names.emplace_back("immune");
  if (hi & battle::st::kHiDrain) names.emplace_back("drain");
  return names;
}

const char* outcome_name(battle::Outcome outcome) {
  switch (outcome) {
    case battle::Outcome::Ongoing: return "ongoing";
    case battle::Outcome::Victory: return "victory";
    case battle::Outcome::Wiped: return "wiped";
    case battle::Outcome::Fled: return "fled";
    case battle::Outcome::Scripted: return "scripted";
    case battle::Outcome::Stalled: return "stalled";
    case battle::Outcome::Draw: return "draw";
  }
  return "ongoing";
}

std::string side_name(bool versus, int side) {
  if (versus) return side == 0 ? "a" : "b";
  return side == 0 ? "party" : "enemy";
}

int colour_index_from_bits(std::uint8_t bit) {
  const std::uint8_t masked = static_cast<std::uint8_t>(bit & 0xFC);
  if (masked == 0xFC) return 7;
  for (int i = 2; i <= 7; ++i) {
    if (masked & (1u << i)) return data::colour_index_of_bit(static_cast<std::uint8_t>(1u << i));
  }
  return -1;
}

std::string colour_label(int colour_index) {
  if (colour_index == 7) return "multi";
  return data::colour_name(colour_index);
}

std::string ring_colour_label(int ring_idx) {
  if (ring_idx < 0) return "empty";
  // kRingAllColours
  if (ring_idx == 6) return "all";
  return colour_label(ring_idx);
}

struct NameSources {
  import::LangTables* lang_tables = nullptr;
  import::Lang lang = import::Lang::En;
  const data::GameTables* tables = nullptr;
  bool tables_ok = false;
};

std::string resolve_element_name(const NameSources& src, int id) {
  if (id <= 0) return {};
  try {
    if (src.lang_tables) {
      if (const std::string* row = src.lang_tables->sysmes((0x17u << 16) | static_cast<std::uint32_t>(id), src.lang);
          row && !row->empty())
        return crosswalk_features::element_label(id, *row);
    }
  } catch (...) {
  }
  try {
    if (src.tables_ok && src.tables) return src.tables->element_name(id);
  } catch (...) {
  }
  return {};
}

std::string resolve_item_name(const NameSources& src, int id) {
  if (id <= 0) return {};
  try {
    if (src.lang_tables) {
      const std::u32string u32 = src.lang_tables->item_name(id, src.lang);
      if (!u32.empty()) return import::u32_to_utf8(u32);
    }
  } catch (...) {
  }
  try {
    if (src.tables_ok && src.tables) return src.tables->item_name(id);
  } catch (...) {
  }
  return {};
}

int element_colour_bits(const ui::GameState* gs, const data::GameTables* tables, int char_id, int innate_bits, int element_id) {
  if (element_id <= 0) return 0;
  try {
    if (gs && gs->rules && char_id >= 0 && gs->rules->el_fixed(element_id)) return innate_bits & 0xFC;
    if (tables && element_id >= 0 && element_id < static_cast<int>(tables->elements.size()))
      return tables->elements[static_cast<size_t>(element_id)].colour_bit();
    if (gs && gs->rules) return gs->rules->el_colour(element_id);
  } catch (...) {
  }
  return 0;
}

const char* element_kind_label(const data::GameTables* tables, const ui::GameState* gs, int element_id) {
  if (element_id <= 0) return "other";
  try {
    // Techs / character-locked skills (vanilla id >= 0x80, or menu_pg fixed bit).
    if (gs && gs->rules && gs->rules->el_fixed(element_id)) return "tech";
    if (element_id >= 0x80 && !(tables && data::mod_element(tables->elements, element_id))) return "tech";
    if (!tables) return "other";
    switch (data::element_kind(tables->elements, element_id)) {
      case data::ElementKind::Attack: return "attack";
      case data::ElementKind::Summon: return "summon";
      case data::ElementKind::Support: return "support";
      case data::ElementKind::Healing: return "healing";
      case data::ElementKind::Consumable: return "consumable";
      case data::ElementKind::Trap: return "trap";
      case data::ElementKind::Other: break;
    }
    if (gs && gs->rules && gs->rules->el_stack(element_id)) return "consumable";
  } catch (...) {
  }
  return "other";
}

void enrich_grid_cell(const NameSources& src, const ui::GameState* gs, int char_id, int innate_bits,
                      ::oc::crosswalk::GridCellSnap& cell) {
  if (cell.element_id <= 0) {
    cell.colour_index = -1;
    cell.colour = "none";
    cell.kind = "other";
    return;
  }
  cell.base_name = resolve_element_name(src, cell.element_id);
  const int bits = element_colour_bits(gs, src.tables_ok ? src.tables : nullptr, char_id, innate_bits, cell.element_id);
  cell.colour_index = colour_index_from_bits(static_cast<std::uint8_t>(bits));
  cell.colour = colour_label(cell.colour_index);
  cell.kind = element_kind_label(src.tables_ok ? src.tables : nullptr, gs, cell.element_id);

  int level = 0;
  try {
    if (src.tables_ok && src.tables && cell.element_id < static_cast<int>(src.tables->elements.size()))
      level = src.tables->elements[static_cast<size_t>(cell.element_id)].level();
  } catch (...) {
  }

  cell.level_delta = 0;
  cell.name = cell.base_name;
  if (level > 0) {
    const int delta = cell.row - (level - 1);
    if (delta != 0) {
      const int shown = std::min(std::abs(delta), 7) * (delta > 0 ? 1 : -1);
      cell.level_delta = shown;
      std::ostringstream label;
      label << cell.base_name;
      if (shown > 0) label << " +" << shown;
      else label << " -" << -shown;
      cell.name = label.str();
    }
  }
  if (cell.name.empty() && cell.element_id > 0) cell.name = '#' + std::to_string(cell.element_id);
}

std::vector<::oc::crosswalk::GridCellSnap> copy_party_grid(const NameSources& src, const ui::GameState& gs, int char_id,
                                                           int innate_bits) {
  std::vector<::oc::crosswalk::GridCellSnap> cells;
  for (int row = 0; row < ui::GameState::kRows; ++row) {
    for (int col = 0; col < ui::GameState::kCols; ++col) {
      if (!gs.cell_exists(char_id, row, col)) continue;
      const int element_id = gs.cell_element(char_id, row, col);
      const bool available = gs.cell_available(char_id, row, col);
      if (element_id == 0 && !available) continue;
      ::oc::crosswalk::GridCellSnap cell;
      cell.row = row;
      cell.col = col;
      cell.element_id = element_id;
      cell.qty = gs.cell_count(char_id, row, col);
      cell.locked = !available;
      enrich_grid_cell(src, &gs, char_id, innate_bits, cell);
      // Stack qty only for consumable stacks (el_stack / flags0 0x10); cap at battle-available 5.
      const bool stackable = (gs.rules && gs.rules->el_stack(element_id)) || cell.kind == "consumable";
      if (!stackable) cell.qty = 0;
      else cell.qty = std::min(cell.qty, 5);
      cells.push_back(std::move(cell));
    }
  }
  return cells;
}

std::vector<::oc::crosswalk::GridCellSnap> copy_unit_grid(const NameSources& src, const ui::GameState* gs,
                                                          const battle::Unit& unit, const battle::Battle* live = nullptr,
                                                          int unit_index = -1) {
  std::vector<::oc::crosswalk::GridCellSnap> cells;
  const int char_id = unit.pc ? unit.src_id : -1;
  const int innate_bits = unit.innate;
  for (int cell_i = 0; cell_i < data::kGridCells; ++cell_i) {
    const int element_id = static_cast<int>(unit.cells[static_cast<size_t>(cell_i)] & 0x3FFF);
    if (element_id == 0) continue;
    ::oc::crosswalk::GridCellSnap snap;
    snap.row = cell_i / data::kGridCols;
    snap.col = cell_i % data::kGridCols;
    snap.element_id = element_id;
    snap.qty = unit.qty[static_cast<size_t>(cell_i)];
    snap.locked = unit.cell_locked(static_cast<size_t>(cell_i));
    snap.used = unit.used[static_cast<size_t>(cell_i)];
    if (live && unit_index >= 0 && unit.pc) {
      try {
        snap.greyed = live->element_greyed(unit_index, cell_i);
      } catch (...) {
        snap.greyed = false;
      }
    }
    enrich_grid_cell(src, gs, char_id, innate_bits, snap);
    const bool stackable = unit.stack[static_cast<size_t>(cell_i)] || snap.kind == "consumable" ||
                           (gs && gs->rules && gs->rules->el_stack(element_id));
    if (!stackable) snap.qty = 0;
    else {
      // Live battle counter is authoritative; if kit never initialized stacks, fall back to grid+stock ≤5.
      if (snap.qty == 0 && !snap.used && gs && char_id >= 0) {
        const int on_grid = gs->cell_count(char_id, snap.row, snap.col);
        const int stock = gs->element_count(element_id);
        snap.qty = std::min(5, on_grid + stock);
      }
      snap.qty = std::min(snap.qty, 5);
    }
    cells.push_back(std::move(snap));
  }
  return cells;
}

void fill_equipment_names(const NameSources& src, ::oc::crosswalk::EquipmentSnap& eq) {
  eq.weapon_name = resolve_item_name(src, eq.weapon);
  eq.armour_name = resolve_item_name(src, eq.armour);
  for (int i = 0; i < 3; ++i) eq.accessory_names[i] = resolve_item_name(src, eq.accessories[i]);
}

::oc::crosswalk::StatsSnap base_stats_of(const save::SaveChar& ch) {
  ::oc::crosswalk::StatsSnap st;
  st.atk = std::min<int>(ch.atk, 99);
  st.hit = std::min<int>(ch.hit, 99);
  st.mag = std::min<int>(ch.mag, 99);
  st.def = std::min<int>(ch.def, 99);
  st.evd = std::min<int>(ch.evd, 99);
  st.mdef = std::min<int>(ch.mdef, 99);
  return st;
}

std::vector<std::string> profile_lines_for(const NameSources& src, const ui::GameState& gs, int char_id) {
  std::vector<std::string> lines;
  if (!src.lang_tables) return lines;
  const import::TextTable* table = src.lang_tables->table("ome");
  if (!table) return lines;
  const std::string* cell = nullptr;
  try {
    if (gs.own_body(char_id)) cell = table->get(static_cast<std::uint64_t>(char_id), src.lang);
  } catch (...) {
  }
  if (!cell) {
    try {
      const int model = static_cast<int>(gs.slot.chars[static_cast<size_t>(char_id)].model_id) & 0xFF;
      cell = table->get(static_cast<std::uint64_t>(model), src.lang);
    } catch (...) {
    }
  }
  if (!cell) return lines;
  size_t start = 0;
  while (start <= cell->size() && lines.size() < 7) {
    const size_t end = std::min(cell->find('\n', start), cell->size());
    std::string line = cell->substr(start, end - start);
    std::erase(line, '\r');
    lines.push_back(std::move(line));
    start = end + 1;
  }
  while (!lines.empty() && lines.back().empty()) lines.pop_back();
  return lines;
}

const char* item_kind_label(const data::GameTables* tables, int item_id) {
  if (item_id <= 0 || !tables) return "other";
  try {
    if (const data::ItemInfo* info = tables->item(item_id)) {
      switch (info->kind()) {
        case 0: return "weapon";
        case 1: return "armour";
        case 2: return "accessory";
        case 4: return "material";
        default: break;
      }
    }
  } catch (...) {
  }
  if (item_id < ui::GameState::kFirstGearId) return "material";
  return "other";
}

std::string query_string(std::string_view query, std::string_view key) {
  const std::string needle = std::string(key) + '=';
  size_t pos = 0;
  while (pos < query.size()) {
    const size_t amp = query.find('&', pos);
    const std::string_view part = query.substr(pos, amp == std::string_view::npos ? query.size() - pos : amp - pos);
    if (part.size() >= needle.size() && part.substr(0, needle.size()) == needle) {
      return std::string(part.substr(needle.size()));
    }
    if (amp == std::string_view::npos) break;
    pos = amp + 1;
  }
  return {};
}

int query_int(std::string_view query, std::string_view key, int fallback = -1) {
  const std::string raw = query_string(query, key);
  if (raw.empty()) return fallback;
  try {
    return std::stoi(raw);
  } catch (...) {
    return fallback;
  }
}

void png_sink(void* context, void* data, int size) {
  auto* out = static_cast<::oc::crosswalk::AssetResponse*>(context);
  const auto* bytes = static_cast<const std::uint8_t*>(data);
  out->body.insert(out->body.end(), bytes, bytes + size);
}

bool encode_rgba_png(::oc::crosswalk::AssetResponse& out, int w, int h, const std::uint8_t* rgba) {
  out.body.clear();
  if (w <= 0 || h <= 0 || !rgba) return false;
  if (!stbi_write_png_to_func(png_sink, &out, w, h, 4, rgba, w * 4)) {
    out.body.clear();
    return false;
  }
  out.status = 200;
  out.content_type = "image/png";
  out.cache_control = "private, max-age=30";
  return true;
}

bool encode_ps1_png(::oc::crosswalk::AssetResponse& out, const ui::ps1::Rgba& img) {
  if (!img) return false;
  return encode_rgba_png(out, static_cast<int>(img.w), static_cast<int>(img.h), img.px.data());
}

// playtim sandwich → tall strip (left half = top rows, right half = bottom), same UV split as
// MainMenu::Impl::portrait_strip. Returns false when already tall / not a sandwich.
bool unpack_playtim_sandwich(const std::uint8_t* src, int w, int h, std::vector<std::uint8_t>& tall, int& out_w,
                             int& out_h) {
  if (!src || w < 2 || h < 1 || (w & 1) != 0) return false;
  // already a tall strip
  if (h >= w * 2) return false;
  const int hw = w / 2;
  out_w = hw;
  out_h = h * 2;
  tall.assign(static_cast<size_t>(out_w) * static_cast<size_t>(out_h) * 4u, 0);
  for (int y = 0; y < h; ++y) {
    const size_t src_row = static_cast<size_t>(y) * static_cast<size_t>(w) * 4u;
    const size_t top_row = static_cast<size_t>(y) * static_cast<size_t>(out_w) * 4u;
    const size_t bot_row = static_cast<size_t>(h + y) * static_cast<size_t>(out_w) * 4u;
    std::memcpy(tall.data() + top_row, src + src_row, static_cast<size_t>(hw) * 4u);
    std::memcpy(tall.data() + bot_row, src + src_row + static_cast<size_t>(hw) * 4u, static_cast<size_t>(hw) * 4u);
  }
  return true;
}

float orient2d(float ax, float ay, float bx, float by, float cx, float cy) {
  return (bx - ax) * (cy - ay) - (by - ay) * (cx - ax);
}

void fill_triangle(std::vector<std::uint8_t>& px, int w, int h, float x0, float y0, float x1, float y1, float x2, float y2,
                   std::uint8_t r, std::uint8_t g, std::uint8_t b, std::uint8_t a) {
  const float minxf = std::min({x0, x1, x2});
  const float maxxf = std::max({x0, x1, x2});
  const float minyf = std::min({y0, y1, y2});
  const float maxyf = std::max({y0, y1, y2});
  const int x_min = std::max(0, static_cast<int>(std::floor(minxf)));
  const int x_max = std::min(w - 1, static_cast<int>(std::ceil(maxxf)));
  const int y_min = std::max(0, static_cast<int>(std::floor(minyf)));
  const int y_max = std::min(h - 1, static_cast<int>(std::ceil(maxyf)));
  const float area = orient2d(x0, y0, x1, y1, x2, y2);
  if (std::fabs(area) < 1e-6f) return;
  for (int y = y_min; y <= y_max; ++y) {
    for (int x = x_min; x <= x_max; ++x) {
      const float px_x = static_cast<float>(x) + 0.5f;
      const float px_y = static_cast<float>(y) + 0.5f;
      const float w0 = orient2d(x1, y1, x2, y2, px_x, px_y);
      const float w1 = orient2d(x2, y2, x0, y0, px_x, px_y);
      const float w2 = orient2d(x0, y0, x1, y1, px_x, px_y);
      if ((w0 >= 0 && w1 >= 0 && w2 >= 0) || (w0 <= 0 && w1 <= 0 && w2 <= 0)) {
        const size_t i = (static_cast<size_t>(y) * static_cast<size_t>(w) + static_cast<size_t>(x)) * 4;
        px[i] = r;
        px[i + 1] = g;
        px[i + 2] = b;
        px[i + 3] = a;
      }
    }
  }
}

bool raster_colour_icon(::oc::crosswalk::AssetResponse& out, int colour_index, int size = 48) {
  if (colour_index < 0 || colour_index >= oc::kElementIconCount || size < 8) return false;
  std::vector<oc::IconTriangle> tris;
  oc::element_icon(colour_index, static_cast<float>(size) * 0.5f, static_cast<float>(size) * 0.5f, static_cast<float>(size) * 0.9f,
                   static_cast<float>(size), tris, 255);
  std::vector<std::uint8_t> px(static_cast<size_t>(size) * static_cast<size_t>(size) * 4, 0);
  for (const oc::IconTriangle& icon_triangle : tris) {
    const std::uint8_t r = static_cast<std::uint8_t>(icon_triangle.colour & 0xFF);
    const std::uint8_t g = static_cast<std::uint8_t>((icon_triangle.colour >> 8) & 0xFF);
    const std::uint8_t b = static_cast<std::uint8_t>((icon_triangle.colour >> 16) & 0xFF);
    const std::uint8_t a = static_cast<std::uint8_t>((icon_triangle.colour >> 24) & 0xFF);
    fill_triangle(px, size, size, icon_triangle.xy[0], icon_triangle.xy[1], icon_triangle.xy[2], icon_triangle.xy[3], icon_triangle.xy[4], icon_triangle.xy[5], r, g, b, a);
  }
  if (!encode_rgba_png(out, size, size, px.data())) return false;
  // Stable colour/tech/item triangles — allow short browser cache (viewer also blob-caches).
  out.cache_control = "private, max-age=300";
  return true;
}

::oc::crosswalk::AssetResponse json_asset(int status, const std::string& body) {
  ::oc::crosswalk::AssetResponse out;
  out.status = status;
  out.content_type = "application/json; charset=utf-8";
  out.body.assign(body.begin(), body.end());
  out.cache_control = "no-store";
  return out;
}

// Attract / title / credits / logo — not in-game field places. Companion leaves Location blank.
bool is_non_field_stem(const std::string& stem) {
  if (stem.empty()) return true;
  if (stem == "opening" || stem == "title" || stem == "ending") return true;
  if (stem.rfind("dem_", 0) == 0) return true;
  if (stem.rfind("fin_", 0) == 0) return true;
  if (stem.rfind("end_", 0) == 0) return true;
  if (stem.rfind("blk_", 0) == 0) return true;
  return false;
}

// Companion-only titles of rooms that data::area_name leaves unnamed.
const char* companion_area_name(const std::string& stem) {
  struct Entry {
    const char* key;
    const char* name;
  };
  static constexpr Entry kNames[] = {
      {"opn_a01i", "Ancient Fortress"},
      {"opn_a02i", "Ancient Fortress"},
      {"opn_a03i", "Ancient Fortress"},
      {"opn_a04i", "Ancient Fortress"},
      {"opn_a05i", "Ancient Fortress"},
      {"chi_a01d", "Divine Dragon Falls"},
      {"chi_b01d", "Divine Dragon Falls"},
      {"chi_a02d", "Divine Dragon Falls"},
      {"chi_b02d", "Divine Dragon Falls"},
      {"chi_a03d", "Divine Dragon Falls"},
      {"chi_b03d", "Divine Dragon Falls"},
      {"chi_a04d", "Divine Dragon Falls"},
      {"chi_b04d", "Divine Dragon Falls"},
      {"cao_a01f", "Forbidden Island"},
      {"cao_a02f", "Forbidden Island"},
      {"cao_a03f", "Forbidden Island"},
      {"cao_a04f", "Forbidden Island"},
      {"dri_a01f", "Pearly Gates"},
      {"dri_a02i", "Pearly Gates"},
      {"dri_b01f", "Death's Door"},
      {"dri_b02i", "Death's Door"},
      {"bak_a01f", "Temporal Vortex"},
      {"bak_a02f", "Temporal Vortex"},
      {"bak_a03f", "Temporal Vortex"},
      {"bak_a04i", "Temporal Vortex"},
      {"bak_a05f", "Temporal Vortex"},
      {"bak_a06f", "Temporal Vortex"},
      {"bak_a07f", "Temporal Vortex"},
      {"bak_a08f", "Temporal Vortex"},
      {"bak_a09f", "Temporal Vortex"},
      {"bak_a10f", "Temporal Vortex"},
      {"bak_a11f", "Temporal Vortex"},
      {"bak_a12f", "Temporal Vortex"},
      {"bak_a13e", "Temporal Vortex"},
      {"bak_a14e", "Temporal Vortex"},
      {"bak_a15e", "Temporal Vortex"},
      {"bak_a16e", "Temporal Vortex"},
      {"bak_a17e", "Temporal Vortex"},
      {"tok_a01f", "Bend of Time"},
      {"tok_a02f", "Bend of Time"},
      {"kji_b01i", "Burning Orphanage"},
      {"kji_b02i", "Burning Orphanage"},
      {"kji_b03i", "Burning Orphanage"},
      {"kji_b04i", "Burning Orphanage"},
      {"kji_b05i", "Burning Orphanage"},
      {"kji_b07i", "Burning Orphanage"},
      {"kji_b08i", "Burning Orphanage"},
      {"kji_b09e", "Burning Orphanage"},
      {"opn", "Ancient Fortress"},
      {"chi", "Divine Dragon Falls"},
      {"cao", "Forbidden Island"},
      {"bak", "Temporal Vortex"},
      {"tok", "Bend of Time"},
  };
  const std::string prefix = stem.substr(0, 3);
  const char* by_prefix = nullptr;
  for (const Entry& entry : kNames) {
    if (stem == entry.key) return entry.name;
    if (prefix == entry.key) by_prefix = entry.name;
  }
  return by_prefix;
}

// Live place label for the companion Location box — not the savetbl story caption.
// `world_labels_unlocked` = scenario >= 0x34 (Prophet talk; pause World Names row can appear).
// Until then wld_* maps are spoiled as "World Map" (no Home/Another). unlocked=true.
std::string map_display_name(const std::string& room_stem, int room_id, bool world_labels_unlocked) {
  if (is_non_field_stem(room_stem)) return {};
  if (const char* area = data::area_name(room_stem)) return area;
  if (const char* area = companion_area_name(room_stem)) return area;
  if (room_stem.rfind("wld_", 0) == 0) {
    if (!world_labels_unlocked) return "World Map";
    const data::World w = data::world_of(room_stem);
    if (w == data::World::Home) return "Home World";
    if (w == data::World::Another) return "Another World";
    return ui::WorldName::home_map(room_id) ? "Home World" : "Another World";
  }
  if (!room_stem.empty()) return room_stem;
  return {};
}

struct MenuFontAtlas {
  std::vector<std::uint8_t> rgba;
  int width = 0;
  int height = 0;
  int cell_w = 0;
  int cell_h = 0;
  int line_height = 0;
  bool shadow = false;
  std::string build;
  // "spritefont" (CCRDE remaster) or "ps1"
  std::string kind;
  // VFS path when kind=spritefont
  std::string member;
  struct Glyph {
    char32_t cp = 0;
    int x = 0, y = 0, w = 0, h = 0, advance = 0, left = 0, top = 0;
  };
  std::vector<Glyph> glyphs;
};

std::vector<char32_t> menu_font_codepoints() {
  // α/β/γ = consumable / tech / trap pips in CCRDE element names (yin-yang β etc.).
  static constexpr char32_t kExtra[] = {U'★', U'·', U'—', U'…', U'α', U'β', U'γ'};
  std::vector<char32_t> cps;
  for (char32_t cp = 0x20; cp <= 0x7E; ++cp) cps.push_back(cp);
  for (char32_t cp : kExtra) cps.push_back(cp);
  return cps;
}

bool build_menu_font_atlas_from_spritefont(MenuFontAtlas& cached, const vfs::Vfs& vfs, const char* member,
                                          const char* build_label) {
  auto raw = vfs.read(member);
  if (!raw) return false;
  std::string err;
  auto parsed = import::parse_spritefont(std::move(*raw), &err);
  if (!parsed) {
    log::warn("crosswalk font: {}: {}", member, err);
    return false;
  }
  const import::SpriteFont& font = *parsed;
  const std::vector<char32_t> cps = menu_font_codepoints();
  const int pad = 1;

  // Same layout idea as the PS1 atlas / black-text HUD: uniform line boxes. HD spritefonts
  // (TextBatch, pixel_pitch=0) hang each glyph at pen + y_offset from the LINE TOP — not a
  // separate baseline. Only the fill colour is white; no outline_mask neighbour-ring expansion.
  struct TmpGlyph {
    char32_t cp = 0;
    const import::SfGlyph* sg = nullptr;
    int gw = 8, adv = 6;
    float y_offset = 0.0f;
  };
  std::vector<TmpGlyph> prepared;
  prepared.reserve(cps.size());
  int min_yo = 0;
  int max_bottom = 8;
  bool any = false;
  for (char32_t cp : cps) {
    TmpGlyph tmp_glyph;
    tmp_glyph.cp = cp;
    tmp_glyph.sg = font.find_or_default(static_cast<u32>(cp));
    if (tmp_glyph.sg && tmp_glyph.sg->width() > 0 && tmp_glyph.sg->height() > 0) {
      tmp_glyph.gw = std::max(1, tmp_glyph.sg->width()) + pad * 2;
      tmp_glyph.y_offset = tmp_glyph.sg->y_offset;
      // Match TextBatch::Entry.adv: width + x_advance + x_offset.
      tmp_glyph.adv = std::max(1, static_cast<int>(std::lround(static_cast<float>(tmp_glyph.sg->width()) + tmp_glyph.sg->x_advance + tmp_glyph.sg->x_offset)));
      // Skip blanks / zero-ink extras when measuring the line band — space and ★/—/…
      // carry extreme y_offsets that inflate the cell and push letters to the top.
      const bool blankish = cp == U' ' || tmp_glyph.sg->width() <= 2 || tmp_glyph.sg->height() <= 2;
      if (!blankish) {
        const int top = static_cast<int>(std::lround(tmp_glyph.y_offset));
        if (!any || top < min_yo) min_yo = top;
        max_bottom = std::max(max_bottom, top + tmp_glyph.sg->height());
        any = true;
      }
    }
    prepared.push_back(tmp_glyph);
  }

  // Tight uniform line box spanning the actual ink band (relative y_offsets), not the
  // full MakeSpriteFont line_spacing which leaves a huge empty descender and makes
  // capitals look glued to the top of an 18px HUD line.
  const int cell_h = std::max(8, (max_bottom - min_yo) + pad * 2);

  // Shelf-pack left-to-right, wrap at ~1024px. Every glyph cell is cell_h tall (uniform).
  const int atlas_w_limit = 1024;
  int cursor_x = 0, cursor_y = 0, atlas_w = 1, atlas_h = 1;
  std::vector<MenuFontAtlas::Glyph> placed;
  placed.reserve(prepared.size());
  for (const TmpGlyph& tmp_glyph : prepared) {
    if (cursor_x > 0 && cursor_x + tmp_glyph.gw > atlas_w_limit) {
      cursor_x = 0;
      cursor_y += cell_h;
    }
    MenuFontAtlas::Glyph g;
    g.cp = tmp_glyph.cp;
    g.x = cursor_x;
    g.y = cursor_y;
    g.w = tmp_glyph.gw;
    g.h = cell_h;
    g.advance = tmp_glyph.adv;
    // Relative to the tight band: preserve HD TextBatch y_offset relationships.
    const int ink_h = tmp_glyph.sg ? tmp_glyph.sg->height() : 1;
    const int ink_top = tmp_glyph.sg ? static_cast<int>(std::lround(tmp_glyph.y_offset)) - min_yo : 0;
    g.left = pad;
    g.top = std::max(0, std::min(cell_h - ink_h, ink_top + pad));
    placed.push_back(g);
    cursor_x += tmp_glyph.gw;
    atlas_w = std::max(atlas_w, cursor_x);
    atlas_h = std::max(atlas_h, cursor_y + cell_h);
  }

  std::vector<std::uint8_t> rgba(static_cast<size_t>(atlas_w) * static_cast<size_t>(atlas_h) * 4, 0);
  auto put = [&](int x, int y, std::uint8_t r, std::uint8_t g, std::uint8_t b, std::uint8_t a) {
    if (x < 0 || y < 0 || x >= atlas_w || y >= atlas_h || a == 0) return;
    const size_t i = (static_cast<size_t>(y) * static_cast<size_t>(atlas_w) + static_cast<size_t>(x)) * 4;
    if (a >= rgba[i + 3]) {
      rgba[i] = r;
      rgba[i + 1] = g;
      rgba[i + 2] = b;
      rgba[i + 3] = a;
    }
  };

  for (size_t idx = 0; idx < prepared.size(); ++idx) {
    const TmpGlyph& tmp_glyph = prepared[idx];
    const MenuFontAtlas::Glyph& g = placed[idx];
    const import::SfGlyph* sg = tmp_glyph.sg;
    if (!sg || sg->width() <= 0 || sg->height() <= 0) continue;
    const int ox = g.x + g.left;
    const int oy = g.y + g.top;
    // Simple coverage blit: opaque white fill. R8 → A; else R. Optional baked outline from G
    // without R (no synthesised neighbour ring — that shifted vertical metrics).
    for (int gy = 0; gy < sg->height(); ++gy) {
      for (int gx = 0; gx < sg->width(); ++gx) {
        u8 px[4] = {0, 0, 0, 0};
        if (!font.texel(static_cast<u32>(sg->left + gx), static_cast<u32>(sg->top + gy), px)) continue;
        const bool r8ish = px[0] == 255 && px[1] == 255 && px[2] == 255;
        const int fill = r8ish ? static_cast<int>(px[3]) : static_cast<int>(px[0]);
        const int ring = r8ish ? 0 : static_cast<int>(px[1]);
        if (fill >= 32) {
          put(ox + gx, oy + gy, 255, 255, 255, 255);
        } else if (ring >= 32) {
          put(ox + gx, oy + gy, 0, 0, 0, 255);
        }
      }
    }
  }

  cached.glyphs = std::move(placed);
  cached.rgba = std::move(rgba);
  cached.width = atlas_w;
  cached.height = atlas_h;
  cached.cell_w = cell_h;
  cached.cell_h = cell_h;
  cached.line_height = cell_h;
  cached.shadow = true;
  cached.build = build_label ? build_label : "spritefont";
  cached.kind = "spritefont";
  cached.member = member;
  return !cached.rgba.empty();
}

bool build_menu_font_atlas_from_ps1(MenuFontAtlas& cached, const vfs::Vfs& vfs) {
  const auto font = import::load_ps1_menu_font(vfs);
  if (!font) return false;

  const std::vector<char32_t> cps = menu_font_codepoints();
  const int pad = 1;
  const int cell_w = font->cell_w() + pad * 2 + 1;
  const int cell_h = font->cell_h() + pad * 2 + 1;
  const int cols = 16;
  const int rows = static_cast<int>((cps.size() + cols - 1) / cols);
  const int atlas_w = cols * cell_w;
  const int atlas_h = rows * cell_h;
  std::vector<std::uint8_t> rgba(static_cast<size_t>(atlas_w) * static_cast<size_t>(atlas_h) * 4, 0);

  auto put = [&](int x, int y, std::uint8_t r, std::uint8_t g, std::uint8_t b, std::uint8_t a) {
    if (x < 0 || y < 0 || x >= atlas_w || y >= atlas_h || a == 0) return;
    const size_t i = (static_cast<size_t>(y) * static_cast<size_t>(atlas_w) + static_cast<size_t>(x)) * 4;
    if (a >= rgba[i + 3]) {
      rgba[i] = r;
      rgba[i + 1] = g;
      rgba[i + 2] = b;
      rgba[i + 3] = a;
    }
  };

  cached.glyphs.clear();
  cached.glyphs.reserve(cps.size());
  for (size_t idx = 0; idx < cps.size(); ++idx) {
    const char32_t cp = cps[idx];
    const int index = font->index_for(cp);
    const int col = static_cast<int>(idx % cols);
    const int row = static_cast<int>(idx / cols);
    const int ox = col * cell_w;
    const int oy = row * cell_h;
    MenuFontAtlas::Glyph g;
    g.cp = cp;
    g.x = ox;
    g.y = oy;
    g.w = cell_w;
    g.h = cell_h;
    g.advance = index >= 0 ? font->advance(index) : 4;
    g.left = pad;
    g.top = pad;
    if (index >= 0) {
      for (int gy = 0; gy < font->cell_h(); ++gy) {
        for (int gx = 0; gx < font->cell_w(); ++gx) {
          const u8 level = font->level(index, gx, gy);
          if (!level) continue;
          const int px = ox + pad + font->left(index) + gx;
          const int py = oy + pad + font->top(index) + gy;
          put(px, py, 255, 255, 255, 255);
        }
      }
      for (int gy = 0; gy < font->cell_h(); ++gy) {
        for (int gx = 0; gx < font->cell_w(); ++gx) {
          const u8 level = font->level(index, gx, gy);
          if (!level) continue;
          const int px = ox + pad + font->left(index) + gx;
          const int py = oy + pad + font->top(index) + gy;
          auto stroke = [&](int x, int y) {
            if (x < 0 || y < 0 || x >= atlas_w || y >= atlas_h) return;
            const size_t i = (static_cast<size_t>(y) * static_cast<size_t>(atlas_w) + static_cast<size_t>(x)) * 4;
            if (rgba[i + 3] == 0) put(x, y, 0, 0, 0, 255);
          };
          for (int dy = -1; dy <= 1; ++dy)
            for (int dx = -1; dx <= 1; ++dx)
              if (dx || dy) stroke(px + dx, py + dy);
          stroke(px + 1, py + 1);
        }
      }
    }
    cached.glyphs.push_back(g);
  }

  cached.rgba = std::move(rgba);
  cached.width = atlas_w;
  cached.height = atlas_h;
  cached.cell_w = cell_w;
  cached.cell_h = cell_h;
  cached.line_height = font->line_height() + 2;
  cached.shadow = true;
  cached.kind = "ps1";
  cached.member.clear();
  switch (font->build()) {
    case import::Ps1Font::Build::UsaMenu: cached.build = "usaMenu"; break;
    case import::Ps1Font::Build::Usa: cached.build = "usa"; break;
    case import::Ps1Font::Build::Japan: cached.build = "japan"; break;
    case import::Ps1Font::Build::Console: cached.build = "console"; break;
  }
  return !cached.rgba.empty();
}

// Same resolver OpenCross menus use: spritefont archive + art mode (large=HD, small=classic),
// else disc PS1 menu sheet. Cache key tracks live mode so Remaster↔PS1 flips rebuild the atlas.
const MenuFontAtlas* menu_font_atlas(const vfs::Vfs& vfs, bool classic) {
  static MenuFontAtlas cached;
  // -1 = ps1, 0 = HD spritefont, 1 = classic spritefont
  static int cached_mode = -999;
  const bool has_spritefonts = vfs.has_archive("font");
  const int mode = has_spritefonts ? (classic ? 1 : 0) : -1;
  if (cached_mode == mode && !cached.rgba.empty()) return &cached;

  cached = MenuFontAtlas{};
  cached_mode = mode;
  if (has_spritefonts) {
    // kBn = default non-JP menu/status labels (FontSet slot the pause UI uses).
    const std::string member = ui::font::member(ui::font::kBn, classic);
    const char* label = classic ? "small_bn_70" : "large_bn_70";
    if (build_menu_font_atlas_from_spritefont(cached, vfs, member.c_str(), label)) return &cached;
  }
  if (build_menu_font_atlas_from_ps1(cached, vfs)) {
    cached_mode = -1;
    return &cached;
  }
  cached_mode = -999;
  return nullptr;
}

std::string menu_font_meta_json(const MenuFontAtlas& atlas) {
  std::ostringstream out;
  out << '{'
      << "\"source\":\"live\","
      << "\"kind\":\"" << (atlas.kind.empty() ? "ps1" : atlas.kind) << "\","
      << "\"build\":\"" << atlas.build << "\","
      << "\"member\":\"" << atlas.member << "\","
      << "\"atlas\":\"/api/v1/assets/font/atlas\","
      << "\"width\":" << atlas.width << ','
      << "\"height\":" << atlas.height << ','
      << "\"cellW\":" << atlas.cell_w << ','
      << "\"cellH\":" << atlas.cell_h << ','
      << "\"lineHeight\":" << atlas.line_height << ','
      << "\"shadow\":" << (atlas.shadow ? "true" : "false") << ','
      << "\"glyphs\":{";
  bool first = true;
  for (const MenuFontAtlas::Glyph& g : atlas.glyphs) {
    if (!first) out << ',';
    first = false;
    out << '"' << static_cast<unsigned>(g.cp) << "\":{"
        << "\"x\":" << g.x << ",\"y\":" << g.y << ",\"w\":" << g.w << ",\"h\":" << g.h
        << ",\"advance\":" << g.advance << ",\"left\":" << g.left << ",\"top\":" << g.top << '}';
  }
  out << "}}";
  return out.str();
}

// Companion-only H.264 remux for Astral dual handoff. Named <base>.cw.mp4 so resolve_member still
// prefers the engine's Bink2 (top screen + audio). Served from disk under mods/crosswalk-astral/movie/.
std::optional<std::filesystem::path> astral_companion_remux_in_dir(const std::filesystem::path& dir,
                                                                  std::string_view movie_base) {
  if (dir.empty() || movie_base.empty()) return std::nullopt;
  if (!std::all_of(movie_base.begin(), movie_base.end(), [](char ch) { return (ch >= 'a' && ch <= 'z') || (ch >= '0' && ch <= '9') || ch == '_'; }))
    return std::nullopt;
  for (const char* ext : {".cw.mp4", ".cw.mkv", ".mp4", ".mkv"}) {
    const std::filesystem::path candidate = dir / (std::string(movie_base) + ext);
    std::error_code ec;
    if (std::filesystem::is_regular_file(candidate, ec)) return candidate;
  }
  return std::nullopt;
}

std::optional<std::filesystem::path> astral_companion_remux_path(const std::filesystem::path& game_dir,
                                                                std::string_view movie_base) {
  if (movie_base.empty()) return std::nullopt;
  // The mods folder first, then the game and executable folders.
  std::vector<std::filesystem::path> dirs;
  if (!game_dir.empty()) {
    dirs.push_back(game_dir / "mods" / "crosswalk-astral" / "movie");
    dirs.push_back(game_dir / "mods" / "crosswalk-astral");
    dirs.push_back(game_dir / "movie");
    dirs.push_back(game_dir);
  }
  const std::filesystem::path exe = platform::exe_dir();
  if (!exe.empty() && exe != game_dir) {
    dirs.push_back(exe / "mods" / "crosswalk-astral" / "movie");
    dirs.push_back(exe);
  }
  for (const auto& dir : dirs) {
    if (auto hit = astral_companion_remux_in_dir(dir, movie_base)) return hit;
  }
  return std::nullopt;
}

std::optional<::oc::crosswalk::AssetResponse> serve_astral_companion_remux(const std::filesystem::path& remux) {
  std::ifstream in(remux, std::ios::binary);
  if (!in) return std::nullopt;
  ::oc::crosswalk::AssetResponse out;
  out.status = 200;
  const auto ext = remux.extension().string();
  out.content_type = (ext == ".mkv") ? "video/x-matroska" : "video/mp4";
  out.cache_control = "private, max-age=60";
  in.seekg(0, std::ios::end);
  const auto sz = in.tellg();
  if (sz <= 0) return std::nullopt;
  in.seekg(0, std::ios::beg);
  out.body.resize(static_cast<size_t>(sz));
  if (!in.read(reinterpret_cast<char*>(out.body.data()), sz)) return std::nullopt;
  return out;
}

}  // namespace

::oc::crosswalk::AssetResponse App::serve_crosswalk_asset(std::string_view path, std::string_view query) {
  if (!data_ready()) {
    return json_asset(503, "{\"error\":\"no_game_data\",\"hint\":\"local owned CCRDE/OpenCross data not loaded yet\"}");
  }

  try {
    // Dual Screen Astral FMV: loose mp4/mkv when present; else live PNG frame from the top-screen player.
    if (path == "/api/v1/assets/fmv" || path == "/api/v1/assets/movie") {
      std::string id = query_string(query, "id");
      if (id.empty()) id = "astral";
      for (char& chr : id) {
        if (chr >= 'A' && chr <= 'Z') chr = static_cast<char>(chr - 'A' + 'a');
      }
      std::string movie_base = astral_lab_movie;
      if (id != "astral" && id != "astral_amulet" && id != "oppassa" && id != "amulet" && id != "hanyo") movie_base = id;
      if (movie_base.empty()) movie_base = (world_ok && world.disc() < 2) ? "a08hanyo" : "b08hanyo";
      const std::string member = movie::resolve_member(files, movie_base, config.language);
      const bool want_raw = query_int(query, "raw", 0) != 0;
      if (want_raw) {
        // 1) VFS loose .mp4/.mkv movie replacement (if a mod installed one).
        if (!member.empty()) {
          const bool is_video = member.size() > 4 && (member.ends_with(".mp4") || member.ends_with(".mkv"));
          if (is_video) {
            if (auto bytes = files.read(member)) {
              ::oc::crosswalk::AssetResponse out;
              out.status = 200;
              out.content_type = member.ends_with(".mkv") ? "video/x-matroska" : "video/mp4";
              out.cache_control = "private, max-age=60";
              out.body.assign(bytes->begin(), bytes->end());
              return out;
            }
          }
        }
        // 2) Companion-only remux on disk (does not change engine Bink2 decode).
        if (auto remux = astral_companion_remux_path(files.game_dir(), movie_base)) {
          if (auto served = serve_astral_companion_remux(*remux)) return *served;
        }
        // raw=1 is the cinema <video> / blob URL. Never fall through to a PNG frame —
        // a WebView then binds image/png as video src and the bottom stays black.
        return json_asset(404, "{\"error\":\"fmv_raw_missing\",\"hint\":\"install mods/crosswalk-astral/movie/<a|b>08hanyo.cw.mp4 next to the game\"}");
      }
      // Live frame PNG for companion <img>. MUST copy under movie mutex — HTTP workers race update().
      if (movie_open || astral_lab_open) {
        try {
          std::vector<std::uint8_t> rgba;
          u32 fw = 0, fh = 0;
          if (movie_player.copy_frame_rgba(rgba, fw, fh) && fw > 0 && fh > 0 &&
              rgba.size() >= static_cast<size_t>(fw) * static_cast<size_t>(fh) * 4u) {
            ::oc::crosswalk::AssetResponse out;
            if (encode_rgba_png(out, static_cast<int>(fw), static_cast<int>(fh), rgba.data())) {
              out.cache_control = "no-store";
              return out;
            }
          }
        } catch (...) {
          return json_asset(503, "{\"error\":\"fmv_busy\",\"hint\":\"frame copy raced; retry\"}");
        }
      }
      return json_asset(404, "{\"error\":\"fmv_unavailable\",\"hint\":\"play Astral transition so the engine opens the movie\"}");
    }

    if (path == "/api/v1/assets/face" || path == "/api/v1/assets/portrait") {
      const int id = query_int(query, "id", query_int(query, "charId", -1));
      // Character faces stay 0..49. Dialogue-log NPC portraits use the RDE face ids OpenCross already draws (0..91).
      if (id < 0 || id > 91) return json_asset(404, "{\"error\":\"bad_char_id\"}");
      const bool want_portrait = path == "/api/v1/assets/portrait";
      if (want_portrait && id > 49) return json_asset(404, "{\"error\":\"bad_char_id\"}");
      if (!want_portrait && id > 49) {
        const char* art = ui::dialogue_face_art(id);
        if (!art || !art[0]) return json_asset(404, "{\"error\":\"face_missing\"}");
        const std::string face_set =
            platform::art_is_hd(config.art_mode) ? config.portraits : std::string("1999");
        const std::string hd_path = "hd/face/" + face_set + "/" + art + ".png";
        if (auto png = files.read(hd_path)) {
          ::oc::crosswalk::AssetResponse out;
          out.status = 200;
          out.content_type = "image/png";
          out.cache_control = "private, max-age=30";
          out.body = std::move(*png);
          return out;
        }
        std::string stem(art);
        if (stem.size() > 3 && stem[2] == '_') stem = stem.substr(3);
        if (auto raw = files.read_disc(std::string("cdrom/face/") + stem + ".tim")) {
          if (auto tim = import::parse_tim(*raw)) {
            if (auto decoded = import::decode_tim(*tim)) {
              const import::Image rgba = import::to_rgba(*decoded);
              ::oc::crosswalk::AssetResponse out;
              if (encode_rgba_png(out, static_cast<int>(rgba.width), static_cast<int>(rgba.height), rgba.pixels.data())) return out;
            }
          }
        }
        return json_asset(404, "{\"error\":\"face_missing\"}");
      }

      // Same face_set as main menu: HD art → [Game] Portraits (2021/1999); Original → 1999; else PS1 TIM.
      const std::string face_set =
          platform::art_is_hd(config.art_mode) ? config.portraits : std::string("1999");

      // Companion SD (Original art): the disc's own PS1 portrait / face first; the HD 1999 set below only when the disc art is missing.
      if (!platform::art_is_hd(config.art_mode)) {
        const ui::ps1::Rgba ps1_img = want_portrait ? ui::ps1::portrait(files, id) : ui::ps1::face(files, id);
        if (ps1_img) {
          ::oc::crosswalk::AssetResponse out;
          if (want_portrait) {
            std::vector<std::uint8_t> tall;
            int ow = 0, oh = 0;
            if (unpack_playtim_sandwich(ps1_img.px.data(), static_cast<int>(ps1_img.w), static_cast<int>(ps1_img.h), tall, ow, oh) &&
                encode_rgba_png(out, ow, oh, tall.data()))
              return out;
          } else if (encode_ps1_png(out, ps1_img)) {
            return out;
          }
        }
      }
      if (want_portrait) {
        // raw=1 → sandwich as stored (left|right = top|bottom). Default → tall strip
        // matching MainMenu::portrait_strip UV (u 0..0.5 top, 0.5..1 bottom).
        const bool want_raw = query_int(query, "raw", 0) != 0;
        char playtim[96];
        std::snprintf(playtim, sizeof playtim, "hd/menu/playtim/%s/p%02d.png", face_set.c_str(), id);
        if (auto png = files.read(playtim)) {
          ::oc::crosswalk::AssetResponse out;
          if (want_raw) {
            out.status = 200;
            out.content_type = "image/png";
            out.cache_control = "private, max-age=30";
            out.body = std::move(*png);
            return out;
          }
          int iw = 0, ih = 0, ic = 0;
          stbi_uc* px = stbi_load_from_memory(png->data(), static_cast<int>(png->size()), &iw, &ih, &ic, 4);
          if (px) {
            std::vector<std::uint8_t> tall;
            int ow = 0, oh = 0;
            if (unpack_playtim_sandwich(px, iw, ih, tall, ow, oh) && encode_rgba_png(out, ow, oh, tall.data())) {
              stbi_image_free(px);
              return out;
            }
            stbi_image_free(px);
          }
          // Fallback: raw PNG (viewer may still unpack).
          out.status = 200;
          out.content_type = "image/png";
          out.cache_control = "private, max-age=30";
          out.body = std::move(*png);
          return out;
        }
      } else if (const char* stem = ui::ps1::face_name(id)) {
        char hd_path[96];
        std::snprintf(hd_path, sizeof hd_path, "hd/face/%s/%02d_%s.png", face_set.c_str(), id, stem);
        if (auto png = files.read(hd_path)) {
          ::oc::crosswalk::AssetResponse out;
          out.status = 200;
          out.content_type = "image/png";
          out.cache_control = "private, max-age=30";
          out.body = std::move(*png);
          return out;
        }
      }

      const ui::ps1::Rgba img = want_portrait ? ui::ps1::portrait(files, id) : ui::ps1::face(files, id);
      ::oc::crosswalk::AssetResponse out;
      if (!img) return json_asset(404, "{\"error\":\"face_missing\"}");
      if (want_portrait) {
        std::vector<std::uint8_t> tall;
        int ow = 0, oh = 0;
        if (unpack_playtim_sandwich(img.px.data(), static_cast<int>(img.w), static_cast<int>(img.h), tall, ow, oh) &&
            encode_rgba_png(out, ow, oh, tall.data())) {
          return out;
        }
      }
      if (!encode_ps1_png(out, img)) return json_asset(404, "{\"error\":\"face_missing\"}");
      return out;
    }

    if (path == "/api/v1/assets/parchment" || path == "/api/v1/assets/menu-bg") {
      ::oc::crosswalk::AssetResponse out;
      if (!encode_ps1_png(out, ui::ps1::parchment(files))) return json_asset(404, "{\"error\":\"parchment_missing\"}");
      return out;
    }

    // Battle companion backgrounds: the field before the battle, or the battlefield (blur + darken applied at capture).
    if (path == "/api/v1/assets/battle-backdrop" || path == "/api/v1/assets/battle_backdrop" ||
        path == "/api/v1/assets/field-backdrop") {
      const std::vector<std::uint8_t>& png = companion_backdrops_[path == "/api/v1/assets/field-backdrop" ? 0 : 1].png;
      if (!dual_screen_feature_on() || png.empty()) return json_asset(404, "{\"error\":\"battle_backdrop_pending\"}");
      ::oc::crosswalk::AssetResponse out;
      out.status = 200;
      out.content_type = "image/png";
      out.cache_control = "private, max-age=5";
      out.body = png;
      return out;
    }

    // Companion boot/attract: exact in-game title-menu Kid still (soft-focus vest / pendant).
    // Same art TitleScreen + SlotList use: cdrom/menu/title/bg0.tim over bg1.tim (640x448).
    // Do NOT serve char face portraits (hd/face/01_kid) — that is a different asset.
    if (path == "/api/v1/assets/title-kid" || path == "/api/v1/assets/title_kid") {
      auto try_png = [&](const char* member) -> std::optional<::oc::crosswalk::AssetResponse> {
        if (auto png = files.read(member)) {
          ::oc::crosswalk::AssetResponse out;
          out.status = 200;
          out.content_type = "image/png";
          out.cache_control = "private, max-age=30";
          out.body = std::move(*png);
          return out;
        }
        return std::nullopt;
      };
      // Optional HD remasters of the *menu still* only (not face portraits / logo splash).
      for (const char* candidate : {"hd/title/menu-bg.png", "hd/title/bg.png", "hd/title/title-bg.png", "hd/title/kid.png"}) {
        if (auto hit = try_png(candidate)) return *hit;
      }
      // Canonical: PS1 title menu bg0 (640x256) stacked over bg1 (640x192) → 640x448 still.
      auto load_tim_rgba = [&](const char* member) -> std::optional<import::Image> {
        auto raw = files.read(member);
        if (!raw) return std::nullopt;
        auto tim = import::parse_tim(*raw);
        if (!tim) return std::nullopt;
        auto img = import::decode_tim(*tim);
        if (!img) return std::nullopt;
        return import::to_rgba(*img);
      };
      if (auto top = load_tim_rgba("cdrom/menu/title/bg0.tim")) {
        if (auto bot = load_tim_rgba("cdrom/menu/title/bg1.tim")) {
          const u32 w = std::max(top->width, bot->width);
          const u32 h = top->height + bot->height;
          std::vector<std::uint8_t> rgba(static_cast<size_t>(w) * h * 4u, 0);
          auto blit = [&](const import::Image& src, u32 dy) {
            for (u32 y = 0; y < src.height; ++y) {
              const size_t src_row = static_cast<size_t>(y) * src.width * 4u;
              const size_t dst_row = (static_cast<size_t>(dy + y) * w + 0u) * 4u;
              const size_t count = static_cast<size_t>(std::min(w, src.width)) * 4u;
              std::memcpy(rgba.data() + dst_row, src.pixels.data() + src_row, count);
            }
          };
          blit(*top, 0);
          blit(*bot, top->height);
          ::oc::crosswalk::AssetResponse out;
          if (encode_rgba_png(out, static_cast<int>(w), static_cast<int>(h), rgba.data())) return out;
        }
      }
      return json_asset(404, "{\"error\":\"title_kid_missing\",\"hint\":\"need cdrom/menu/title/bg0.tim+bg1.tim\"}");
    }

    if (path == "/api/v1/assets/colour" || path == "/api/v1/assets/innate") {
      const int index = query_int(query, "index", query_int(query, "colour", -1));
      ::oc::crosswalk::AssetResponse out;
      if (!raster_colour_icon(out, index)) return json_asset(404, "{\"error\":\"bad_colour_index\",\"hint\":\"0..5\"}");
      return out;
    }

    // Tech skill / consumable (item) symbols: ElementSymbols triangles keyed by element/tech id from live tables.
    // No separate VFS icon sheets for α/β pips — names carry Greek prefixes in sysmes; icons are procedural colour art.
    if (path == "/api/v1/assets/tech" || path == "/api/v1/assets/item" || path == "/api/v1/assets/consumable" ||
        path == "/api/v1/assets/symbol") {
      const int id = query_int(query, "id", -1);
      if (id <= 0) return json_asset(404, "{\"error\":\"bad_id\"}");
      if (!tables_ok) return json_asset(503, "{\"error\":\"tables_not_ready\"}");

      int colour_index = -1;
      try {
        const ui::GameState* gs = nullptr;
        if (world_ok) gs = &world.game_state();
        else if (flow_ready) gs = &flow.game_state();
        int innate_bits = 0;
        if (gs && gs->slot.is_character(0)) innate_bits = gs->innate(0);
        const int bits = element_colour_bits(gs, &tables, -1, innate_bits, id);
        colour_index = colour_index_from_bits(static_cast<std::uint8_t>(bits));
        // Tech fixed-to-innate: prefer record colour bit when available (caller can pass charId).
        const int char_id = query_int(query, "charId", query_int(query, "char", -1));
        if (char_id >= 0 && gs && gs->slot.is_character(char_id)) {
          const int ch_bits = element_colour_bits(gs, &tables, char_id, gs->innate(char_id), id);
          colour_index = colour_index_from_bits(static_cast<std::uint8_t>(ch_bits));
        }
      } catch (...) {
        colour_index = -1;
      }
      if (colour_index < 0 || colour_index > 5) {
        // Fall back to raw table colour for techs that resolve as multi/none without a character.
        try {
          if (id < static_cast<int>(tables.elements.size())) {
            colour_index = colour_index_from_bits(static_cast<std::uint8_t>(tables.elements[static_cast<size_t>(id)].colour_bit()));
          }
        } catch (...) {
        }
      }
      ::oc::crosswalk::AssetResponse out;
      if (!raster_colour_icon(out, colour_index))
        return json_asset(404, "{\"error\":\"symbol_colour_missing\",\"hint\":\"element/tech id has no colour 0..5\"}");
      return out;
    }

    if (path == "/api/v1/assets/plate") {
      const int index = query_int(query, "index", -1);
      // Same tile ids as MainMenu::plate_tex / colour_index 0..5 → menutim_14_<tile>_01.
      // green white black red yellow blue
      static constexpr int kPlateType[6] = {9, 12, 10, 11, 13, 8};
      if (index < 0 || index > 5) return json_asset(404, "{\"error\":\"bad_plate_index\"}");
      ::oc::crosswalk::AssetResponse out;
      // Prefer live HD menutim plate (textured grey bar + crystalline corners); fall back to PS1 compose.
      char hd_path[64];
      std::snprintf(hd_path, sizeof hd_path, "hd/menu/menutim/menutim_14_%02d_01.png", kPlateType[index]);
      if (auto png = files.read(hd_path)) {
        out.status = 200;
        out.content_type = "image/png";
        out.body = std::move(*png);
        out.cache_control = "private, max-age=60";
        return out;
      }
      if (!encode_ps1_png(out, ui::ps1::plate(files, kPlateType[index], 1)))
        return json_asset(404, "{\"error\":\"plate_missing\"}");
      return out;
    }

    if (path == "/api/v1/assets/keyitem") {
      const int id = query_int(query, "id", -1);
      if (id < 1) return json_asset(404, "{\"error\":\"bad_keyitem_id\"}");
      auto try_png = [&](const char* hd_path) -> std::optional<::oc::crosswalk::AssetResponse> {
        if (auto png = files.read(hd_path)) {
          ::oc::crosswalk::AssetResponse out;
          out.status = 200;
          out.content_type = "image/png";
          out.body = std::move(*png);
          out.cache_control = "private, max-age=60";
          return out;
        }
        return std::nullopt;
      };
      if (tables_ok) {
        try {
          const std::string stem = data::table_rows().name_of("keyitem", static_cast<size_t>(id));
          if (!stem.empty()) {
            char hd_path[256];
            std::snprintf(hd_path, sizeof hd_path, "hd/menu/keyitem/%s.png", stem.c_str());
            if (auto out = try_png(hd_path)) return *out;
          }
        } catch (...) {
        }
        if (id < static_cast<int>(tables.key_item_names.size())) {
          const std::string& nm = tables.key_item_names[static_cast<size_t>(id)];
          if (!nm.empty() && nm != "?") {
            char hd_path[256];
            std::snprintf(hd_path, sizeof hd_path, "hd/menu/keyitem/%s.png", nm.c_str());
            if (auto out = try_png(hd_path)) return *out;
          }
        }
      }
      char hd_path2[64];
      std::snprintf(hd_path2, sizeof hd_path2, "hd/menu/keyitem/%d.png", id);
      if (auto out = try_png(hd_path2)) return *out;
      // PS1 TIM fallback for ids that have disc art but no HD stem.
      try {
        if (auto rgba = ui::ps1::keyitem(files, id); rgba.w > 0 && rgba.h > 0) {
          ::oc::crosswalk::AssetResponse out;
          if (encode_ps1_png(out, rgba)) return out;
        }
      } catch (...) {
      }
      return json_asset(404, "{\"error\":\"keyitem_missing\"}");
    }
    // Customize window-frame skin preview (hd/window/wNN.png). id = skin byte 0..14 (same mapping as MainMenu::skin_preview).
    // assembled=1 (default): composite a real window (not the raw spritesheet). assembled=0 returns the sheet.
    if (path == "/api/v1/assets/window-frame" || path == "/api/v1/assets/window") {
      const int skin_byte = query_int(query, "id", query_int(query, "skin", 0));
      if (skin_byte < 0 || skin_byte > 14) return json_asset(404, "{\"error\":\"bad_skin\"}");
      const int idx = skin_byte == 0 ? 3 : skin_byte <= 3 ? skin_byte - 1 : skin_byte;
      static constexpr int kNn[16] = {1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11, 12, 13, 14, 15, 17};
      const int nn = kNn[idx <= 15 ? idx : 15];
      char hd_path[64];
      std::snprintf(hd_path, sizeof hd_path, "hd/window/w%02d.png", nn);
      auto png = files.read(hd_path);
      if (!png) return json_asset(404, "{\"error\":\"window_frame_missing\"}");
      const bool assembled = query_int(query, "assembled", 1) != 0;
      if (!assembled) {
        ::oc::crosswalk::AssetResponse out;
        out.status = 200;
        out.content_type = "image/png";
        out.body = std::move(*png);
        out.cache_control = "private, max-age=60";
        return out;
      }
      int iw = 0, ih = 0, ic = 0;
      stbi_uc* px = stbi_load_from_memory(png->data(), static_cast<int>(png->size()), &iw, &ih, &ic, 4);
      if (!px || iw <= 0 || ih <= 0) {
        if (px) stbi_image_free(px);
        return json_asset(500, "{\"error\":\"window_frame_decode\"}");
      }
      // Composite a ~160x96 PS1-style window from the sheet (same pieces as in-game Customize preview).
      constexpr int kOutW = 320, kOutH = 192;
      std::vector<std::uint8_t> canvas(static_cast<size_t>(kOutW * kOutH * 4), 0);
      const auto quads = ui::build_skin_rect(kOutW * 0.5f, kOutH * 0.5f, 80, 48, 2.0f, true);
      auto sample = [&](float u, float v, std::uint8_t* dst) {
        const int x = std::clamp(static_cast<int>(u * static_cast<float>(iw)), 0, iw - 1);
        const int y = std::clamp(static_cast<int>(v * static_cast<float>(ih)), 0, ih - 1);
        const std::uint8_t* source = px + (static_cast<size_t>(y * iw + x) * 4);
        dst[0] = source[0];
        dst[1] = source[1];
        dst[2] = source[2];
        dst[3] = source[3];
      };
      for (const ui::WinQuad& win_quad : quads) {
        const int x0 = std::max(0, static_cast<int>(std::floor(win_quad.x)));
        const int y0 = std::max(0, static_cast<int>(std::floor(win_quad.y)));
        const int x1 = std::min(kOutW, static_cast<int>(std::ceil(win_quad.x + win_quad.w)));
        const int y1 = std::min(kOutH, static_cast<int>(std::ceil(win_quad.y + win_quad.h)));
        if (win_quad.w <= 0.0f || win_quad.h <= 0.0f) continue;
        for (int y = y0; y < y1; ++y) {
          for (int x = x0; x < x1; ++x) {
            const float fu = ((static_cast<float>(x) + 0.5f - win_quad.x) / win_quad.w) * win_quad.du + win_quad.u0;
            const float fv = ((static_cast<float>(y) + 0.5f - win_quad.y) / win_quad.h) * win_quad.dv + win_quad.v0;
            std::uint8_t px4[4];
            sample(fu, fv, px4);
            if (px4[3] == 0) continue;
            std::uint8_t* target_px = canvas.data() + static_cast<size_t>((y * kOutW + x) * 4);
            const float a = px4[3] / 255.0f;
            target_px[0] = static_cast<std::uint8_t>(px4[0] * a + target_px[0] * (1.0f - a));
            target_px[1] = static_cast<std::uint8_t>(px4[1] * a + target_px[1] * (1.0f - a));
            target_px[2] = static_cast<std::uint8_t>(px4[2] * a + target_px[2] * (1.0f - a));
            target_px[3] = static_cast<std::uint8_t>(std::min(255.0f, target_px[3] + px4[3] * (1.0f - target_px[3] / 255.0f)));
          }
        }
      }
      stbi_image_free(px);
      ::oc::crosswalk::AssetResponse out;
      if (encode_rgba_png(out, kOutW, kOutH, canvas.data())) {
        out.cache_control = "private, max-age=60";
        return out;
      }
      return json_asset(500, "{\"error\":\"window_frame_encode\"}");
    }
    // Status-ailment marks for field party cards (menutim_41.png, 4 rows: poison/burn/sprain/flu).
    if (path == "/api/v1/assets/status-mark" || path == "/api/v1/assets/status_mark") {
      const int mark = query_int(query, "id", query_int(query, "mark", -1));
      if (mark < 0 || mark > 3) return json_asset(404, "{\"error\":\"bad_status_mark\",\"hint\":\"0..3\"}");
      if (auto png = files.read("hd/menu/menutim/menutim_41.png")) {
        int iw = 0, ih = 0, ic = 0;
        stbi_uc* px = stbi_load_from_memory(png->data(), static_cast<int>(png->size()), &iw, &ih, &ic, 4);
        if (px && iw > 0 && ih >= 4) {
          const int row_h = ih / 4;
          std::vector<std::uint8_t> crop(static_cast<size_t>(iw * row_h * 4));
          for (int y = 0; y < row_h; ++y) {
            const std::uint8_t* src = px + ((mark * row_h + y) * iw) * 4;
            std::memcpy(crop.data() + static_cast<size_t>(y * iw * 4), src, static_cast<size_t>(iw * 4));
          }
          stbi_image_free(px);
          ::oc::crosswalk::AssetResponse out;
          if (encode_rgba_png(out, iw, row_h, crop.data())) {
            out.cache_control = "private, max-age=60";
            return out;
          }
        } else if (px) {
          stbi_image_free(px);
        }
      }
      return json_asset(404, "{\"error\":\"status_mark_missing\"}");
    }

    // RDE feature / cheat glyphs (ui/exticon_<lang>.png, 256², 64px cells).
    // id=auto|boost|noenc|slow|fast — crops one cell for companion cheat stack.
    if (path == "/api/v1/assets/feature-icon") {
      const std::string id = query_string(query, "id");
      int col = -1, row = -1;
      if (id == "auto" || id == "auto_battle") col = 1, row = 0;
      else if (id == "boost" || id == "battle_boost") col = 2, row = 0;
      else if (id == "noenc" || id == "no_encounters" || id == "encounters") col = 0, row = 0;
      else if (id == "slow") col = 1, row = 2;
      else if (id == "fast") col = 0, row = 2;
      if (col < 0) return json_asset(404, "{\"error\":\"bad_feature_icon\"}");
      const char* paths[] = {"ui/exticon_en.png", "ui/exticon.png"};
      for (const char* candidate : paths) {
        if (auto png = files.read(candidate)) {
          int iw = 0, ih = 0, ic = 0;
          stbi_uc* px = stbi_load_from_memory(png->data(), static_cast<int>(png->size()), &iw, &ih, &ic, 4);
          if (!px || iw < 4 || ih < 4) {
            if (px) stbi_image_free(px);
            continue;
          }
          const int cell = iw / 4;
          if (cell <= 0 || (col + 1) * cell > iw || (row + 1) * cell > ih) {
            stbi_image_free(px);
            continue;
          }
          std::vector<std::uint8_t> crop(static_cast<size_t>(cell * cell * 4));
          for (int y = 0; y < cell; ++y) {
            const std::uint8_t* src = px + ((row * cell + y) * iw + col * cell) * 4;
            std::memcpy(crop.data() + static_cast<size_t>(y * cell * 4), src, static_cast<size_t>(cell * 4));
          }
          stbi_image_free(px);
          ::oc::crosswalk::AssetResponse out;
          if (encode_rgba_png(out, cell, cell, crop.data())) {
            out.cache_control = "private, max-age=60";
            return out;
          }
        }
      }
      return json_asset(404, "{\"error\":\"feature_icon_missing\"}");
    }
    // Header notch icons (EquipIcon sheet). cell=3 → Elements (Status ELEM pane caption).
    if (path == "/api/v1/assets/equip-icon") {
      ::oc::crosswalk::AssetResponse out;
      if (auto png = files.read("hd/menu/menutim/EquipIcon.png")) {
        out.status = 200;
        out.content_type = "image/png";
        out.body = std::move(*png);
        out.cache_control = "private, max-age=60";
        return out;
      }
      return json_asset(404, "{\"error\":\"equip_icon_missing\"}");
    }

    // Element-grid minimap tiles (MainMenu::grid_minimap): hd/menu/menuelem/menuelem_<n>.png
    // file 1 = empty; colour index 0..5 → 3,6,4,5,7,2; multi → 8.
    if (path == "/api/v1/assets/menuelem") {
      const int file = query_int(query, "file", -1);
      if (file < 1 || file > 8) return json_asset(404, "{\"error\":\"bad_menuelem_file\",\"hint\":\"1..8\"}");
      char hd_path[64];
      std::snprintf(hd_path, sizeof hd_path, "hd/menu/menuelem/menuelem_%d.png", file);
      ::oc::crosswalk::AssetResponse out;
      if (auto png = files.read(hd_path)) {
        out.status = 200;
        out.content_type = "image/png";
        out.body = std::move(*png);
        out.cache_control = "private, max-age=60";
        return out;
      }
      return json_asset(404, "{\"error\":\"menuelem_missing\"}");
    }

    if (path == "/api/v1/assets/font" || path == "/api/v1/assets/font/meta") {
      const bool classic = !platform::art_is_hd(config.art_mode);
      const MenuFontAtlas* atlas = menu_font_atlas(files, classic);
      if (!atlas) return json_asset(404, "{\"error\":\"font_missing\",\"hint\":\"menu font not in local CCRDE/OpenCross data\"}");
      ::oc::crosswalk::AssetResponse out = json_asset(200, menu_font_meta_json(*atlas));
      out.cache_control = "private, max-age=30";
      return out;
    }

    if (path == "/api/v1/assets/font/atlas") {
      const bool classic = !platform::art_is_hd(config.art_mode);
      const MenuFontAtlas* atlas = menu_font_atlas(files, classic);
      if (!atlas) return json_asset(404, "{\"error\":\"font_missing\"}");
      ::oc::crosswalk::AssetResponse out;
      if (!encode_rgba_png(out, atlas->width, atlas->height, atlas->rgba.data()))
        return json_asset(500, "{\"error\":\"font_atlas_encode_failed\"}");
      out.cache_control = "private, max-age=30";
      return out;
    }

    // Equip compare preview: GameState::stats_with + waa_spec (JSON). 404 otherwise.
    if (path == "/api/v1/assets/equip-preview" || path == "/api/v1/assets/equip_preview") {
      const int char_id = query_int(query, "charId", query_int(query, "id", -1));
      const int eslot = query_int(query, "slot", 0);
      const int item = query_int(query, "itemId", query_int(query, "item", 0));
      if (char_id < 0 || char_id > 63 || eslot < 0 || eslot > 4)
        return json_asset(404, "{\"error\":\"bad_equip_preview_args\"}");
      ui::GameState* gs = nullptr;
      if (world_ok) gs = &world.game_state();
      else if (flow_ready) gs = &flow.game_state();
      if (!gs || !gs->slot.is_character(char_id))
        return json_asset(404, "{\"error\":\"character_unavailable\"}");
      const ui::Stats cur = gs->stats(char_id);
      const ui::Stats pre = gs->stats_with(char_id, eslot, item);
      std::string desc;
      try {
        if (const import::TextTable* rows = name_tables.table("waa_spec")) {
          for (int ln = 0; ln < 3; ++ln) {
            if (const std::string* line = rows->get(static_cast<std::uint64_t>(item * 3 + ln), lang)) {
              if (line->empty()) continue;
              if (!desc.empty()) desc.push_back(' ');
              desc += *line;
            }
          }
        }
      } catch (...) {
      }
      std::ostringstream body;
      body << '{'
           << "\"charId\":" << char_id << ','
           << "\"slot\":" << eslot << ','
           << "\"itemId\":" << item << ','
           << "\"cur\":{\"atk\":" << cur.atk << ",\"def\":" << cur.def << ",\"hit\":" << cur.hit
           << ",\"evd\":" << cur.evd << ",\"mag\":" << cur.mag << ",\"mdef\":" << cur.mdef << "},"
           << "\"pre\":{\"atk\":" << pre.atk << ",\"def\":" << pre.def << ",\"hit\":" << pre.hit
           << ",\"evd\":" << pre.evd << ",\"mag\":" << pre.mag << ",\"mdef\":" << pre.mdef << "},"
           << "\"desc\":\"" << ::oc::crosswalk::json_escape(desc) << "\""
           << '}';
      ::oc::crosswalk::AssetResponse out = json_asset(200, body.str());
      out.cache_control = "no-store";
      return out;
    }

    // Element info (name / level / reach / target / description) straight from the game's own tables, so the companion never
    // guesses by id. Same sources as MainMenu::element_box: sysmes 0x1A rows id*3+{1,2}, ElemRec raw[4] / raw[0x12]. 404 otherwise.
    if (path == "/api/v1/assets/element-info" || path == "/api/v1/assets/element_info") {
      const int id = query_int(query, "id", 0);
      if (id <= 0 || id > 255) return json_asset(404, "{\"error\":\"bad_element_id\"}");
      ui::GameState* gs = nullptr;
      if (world_ok) gs = &world.game_state();
      else if (flow_ready) gs = &flow.game_state();
      if (!gs || !gs->rules || !gs->rules->elem(id)) return json_asset(404, "{\"error\":\"element_unavailable\"}");
      const data::ElemRec* rec = gs->rules->elem(id);
      NameSources info_src;
      info_src.lang_tables = &name_tables;
      info_src.lang = lang;
      std::string desc, row0;
      try {
        for (int ln = 0; ln < 3; ++ln) {
          const std::string* line = name_tables.sysmes((0x1Au << 16) | static_cast<std::uint32_t>(id * 3 + ln), lang);
          if (!line) continue;
          std::string text = *line;
          while (!text.empty() && (text.back() == ' ' || text.back() == '\n' || text.back() == '\r')) text.pop_back();
          size_t i = 0;
          while (i < text.size() && (text[i] == ' ' || text[i] == '\n' || text[i] == '\r')) ++i;
          text.erase(0, i);
          if (ln == 0) row0 = text;
          else if (!text.empty()) {
            if (!desc.empty()) desc.push_back(' ');
            desc += text;
          }
        }
      } catch (...) {
      }
      const std::uint8_t flags = rec->raw[4];
      const bool self = (flags & 0x04) != 0;
      const ui::shop::TargetWord word = ui::shop::element_target_word(flags);
      const char* side = self ? "self" : word.side == ui::shop::TargetSide::Enemy ? "enemy" : word.side == ui::shop::TargetSide::Ally ? "ally" : "both";
      std::string target;
      if (self) target = "Self";
      else {
        static const char* const kEn[2][3] = {{"Single Enemy", "Single Ally", "Single Ally/Enemy"}, {"All Enemies", "All Allies", "All Enemies/Allies"}};
        target = kEn[word.all ? 1 : 0][static_cast<int>(word.side)];
      }
      const bool consumable = gs->rules->el_stack(id);
      if (consumable) {
        const size_t open = row0.rfind('(');
        if (open != std::string::npos && !row0.empty() && row0.back() == ')') target += " " + row0.substr(open);
      }
      std::ostringstream body;
      body << '{'
           << "\"id\":" << id << ','
           << "\"name\":\"" << ::oc::crosswalk::json_escape(resolve_element_name(info_src, id)) << "\","
           << "\"level\":" << gs->rules->el_level(id) << ','
           << "\"reach\":" << (rec->raw[0x12] & 0xF) << ','
           << "\"windowByte\":" << static_cast<int>(rec->raw[0x12]) << ','
           << "\"side\":\"" << side << "\","
           << "\"all\":" << (word.all ? "true" : "false") << ','
           << "\"consumable\":" << (consumable ? "true" : "false") << ','
           << "\"target\":\"" << ::oc::crosswalk::json_escape(target) << "\","
           << "\"desc\":\"" << ::oc::crosswalk::json_escape(desc) << "\""
           << '}';
      ::oc::crosswalk::AssetResponse out = json_asset(200, body.str());
      out.cache_control = "private, max-age=60";
      return out;
    }
    // Status model still: one offscreen StatusModelView PNG (char + equipped weapon + live art mode).
    // Game thread bakes; this worker waits briefly on the session RAM cache (404 otherwise).
    if (path == "/api/v1/assets/enemy" || path == "/api/v1/assets/enemy-model" || path == "/api/v1/assets/enemy_model") {
      const int monster = query_int(query, "id", query_int(query, "monster", -1));
      if (monster < 0) return json_asset(404, "{\"error\":\"bad_monster_id\"}");
      if (!tables_ok || static_cast<size_t>(monster) >= tables.enemies.size())
        return json_asset(404, "{\"error\":\"enemy_unavailable\"}");

      const data::StatRec& rec = tables.enemies[static_cast<size_t>(monster)];
      bool met = true;
      try {
        met = collection.enemy_met(monster) || collection.enemy_defeated(monster);
      } catch (...) {
        // show colour model when collection unknown
        met = true;
      }
      const bool silhouette = query_int(query, "silhouette", met ? 0 : 1) != 0;
      const bool hd = platform::art_is_hd(config.art_mode);
      int weapon_part = -1;
      int weapon_item = 0;
      if (rec.weapon() != 0 && rec.weapon_model() != 0) {
        weapon_item = static_cast<int>(rec.weapon());
        if (const data::GearRec* gear = tables.gear_rec(rec.weapon())) weapon_part = gear->tier() & 0x7F;
        else weapon_part = 0;
      }
      const std::string key = std::to_string(monster) + ":" + std::to_string(rec.model()) + ":" +
                              std::to_string(weapon_part) + ":" + (hd ? "hd" : "ps1") + ":" +
                              (silhouette ? "sil" : "col");

      {
        std::unique_lock lock(cw_enemy_still_.mu);
        if (auto it = cw_enemy_still_.png.find(key); it != cw_enemy_still_.png.end() && !it->second.empty()) {
          ::oc::crosswalk::AssetResponse out;
          out.status = 200;
          out.content_type = "image/png";
          out.cache_control = "private, max-age=5";
          out.body = it->second;
          return out;
        }
        CrosswalkEnemyStill::Pending pend;
        pend.monster = monster;
        pend.model = static_cast<int>(rec.model());
        pend.weapon_part = weapon_part;
        pend.weapon_item = weapon_item;
        pend.silhouette = silhouette;
        pend.hd = hd;
        pend.key = key;
        cw_enemy_still_.bake_failed = false;
        cw_enemy_still_.pending = pend;
        cw_enemy_still_.cv.wait_for(lock, std::chrono::milliseconds(1800), [&] {
          auto it = cw_enemy_still_.png.find(key);
          return (it != cw_enemy_still_.png.end() && !it->second.empty()) || cw_enemy_still_.bake_failed;
        });
        if (auto it = cw_enemy_still_.png.find(key); it != cw_enemy_still_.png.end() && !it->second.empty()) {
          ::oc::crosswalk::AssetResponse out;
          out.status = 200;
          out.content_type = "image/png";
          out.cache_control = "private, max-age=5";
          out.body = it->second;
          return out;
        }
      }
      return json_asset(404, "{\"error\":\"enemy_model_unavailable\"}");
    }

    if (path == "/api/v1/assets/status-model" || path == "/api/v1/assets/status_model") {
      const int char_id = query_int(query, "charId", query_int(query, "id", -1));
      if (char_id < 0 || char_id > 63) return json_asset(404, "{\"error\":\"bad_char_id\"}");

      ui::GameState* gs = nullptr;
      if (world_ok) gs = &world.game_state();
      else if (flow_ready) gs = &flow.game_state();
      if (!gs || !gs->slot.is_character(char_id))
        return json_asset(404, "{\"error\":\"character_unavailable\"}");

      const save::SaveChar& ch = gs->slot.chars[static_cast<size_t>(char_id)];
      const bool hd = platform::art_is_hd(config.art_mode);
      const int body = data::character_body(ch.model_id, [&](int var) { return gs->slot.var(var); });
      const int model = data::menu_form(char_id, body, game::kLastMenuModel);
      const int weapon_item = gs->equipped(char_id, 0);
      int weapon_part = -1;
      if (weapon_item > 0 && tables_ok) {
        if (const data::GearRec* gear = tables.gear_rec(weapon_item)) weapon_part = gear->tier() & 0xF;
      }
      const int weapon_model = data::menu_form(char_id, body);
      std::string own_model;
      if (gs->own_body(char_id)) {
        const std::string& name = data::table_rows().name_of("char", static_cast<size_t>(char_id));
        if (!name.empty() && files.added("cdrom/menu/player/" + name + ".ome")) own_model = name;
      }
      const bool hurt = ch.cur_hp < ch.max_hp / 8 || (ch.status & 0x39) != 0;
      // "fb4" = full-body framing revision (bust crop retired; size tuned to ref).
      const std::string key = std::to_string(char_id) + ":" + std::to_string(weapon_item) + ":" + (hd ? "hd" : "ps1") +
                              ":" + std::to_string(model) + ":" + own_model + ":" + std::to_string(ch.status) + ":" +
                              std::to_string(ch.cur_hp) + ":fb4";

      {
        std::unique_lock lock(cw_model_still_.mu);
        if (auto it = cw_model_still_.png.find(key); it != cw_model_still_.png.end() && !it->second.empty()) {
          ::oc::crosswalk::AssetResponse out;
          out.status = 200;
          out.content_type = "image/png";
          out.cache_control = "private, max-age=5";
          out.body = it->second;
          return out;
        }
        CrosswalkModelStill::Pending pend;
        pend.char_id = char_id;
        pend.model = model;
        pend.weapon_item = weapon_item;
        pend.weapon_model = weapon_model;
        pend.weapon_part = weapon_part;
        pend.status = ch.status;
        pend.hd = hd;
        pend.hurt = hurt;
        pend.own_model = own_model;
        pend.key = key;
        cw_model_still_.bake_failed = false;
        cw_model_still_.pending = pend;
        cw_model_still_.cv.wait_for(lock, std::chrono::milliseconds(1800), [&] {
          auto it = cw_model_still_.png.find(key);
          return (it != cw_model_still_.png.end() && !it->second.empty()) || cw_model_still_.bake_failed;
        });
        if (auto it = cw_model_still_.png.find(key); it != cw_model_still_.png.end() && !it->second.empty()) {
          ::oc::crosswalk::AssetResponse out;
          out.status = 200;
          out.content_type = "image/png";
          out.cache_control = "private, max-age=5";
          out.body = it->second;
          return out;
        }
      }
      return json_asset(404, "{\"error\":\"status_model_unavailable\"}");
    }

    if (path == "/api/v1/assets/info") {
      return json_asset(200,
                        "{\"server\":\"crosswalk\",\"assets\":\"live\",\"source\":\"local owned CCRDE/OpenCross data via "
                        "VFS\",\"paths\":[\"/api/v1/assets/face?id=\",\"/api/v1/assets/portrait?id=\",\"/api/v1/assets/"
                        "parchment\",\"/api/v1/assets/colour?index=\",\"/api/v1/assets/plate?index=\",\"/api/v1/assets/"
                        "tech?id=\",\"/api/v1/assets/item?id=\",\"/api/v1/assets/consumable?id=\",\"/api/v1/assets/"
                        "symbol?id=\",\"/api/v1/assets/status-model?charId=\",\"/api/v1/assets/enemy?id=\",\"/api/v1/"
                        "assets/font\",\"/api/v1/assets/"
                        "font/atlas\"],\"note\":\"Portraits/faces "
                        "and the menu font atlas follow the live OpenCross art mode (HD large_bn_70 / classic "
                        "small_bn_70 / disc PS1 menu sheet) and face_set — never committed. Assets stream on "
                        "demand; nothing is copied into the companion repo or Project store.\"}");
    }
  } catch (const std::exception& ex) {
    return json_asset(500, std::string("{\"error\":\"asset_exception\",\"detail\":\"") + ex.what() + "\"}");
  } catch (...) {
    return json_asset(500, "{\"error\":\"asset_exception\"}");
  }

  return json_asset(404, "{\"error\":\"unknown_asset\"}");
}

namespace {

void box_blur_darken_rgba(std::vector<std::uint8_t>& px, u32 w, u32 h) {
  if (px.size() < static_cast<size_t>(w) * h * 4u || w < 2 || h < 2) return;
  // ~20% darken.
  for (size_t i = 0; i + 3 < px.size(); i += 4) {
    px[i] = static_cast<std::uint8_t>(px[i] * 204 / 255);
    px[i + 1] = static_cast<std::uint8_t>(px[i + 1] * 204 / 255);
    px[i + 2] = static_cast<std::uint8_t>(px[i + 2] * 204 / 255);
    px[i + 3] = 255;
  }
  // Separable box blur with a sliding window; the radius follows the capture size.
  const int kR = std::max(3, static_cast<int>(std::lround(10.0f * static_cast<float>(h) / 960.0f)));
  std::vector<std::uint8_t> tmp(px.size());
  const auto pass = [&](const std::vector<std::uint8_t>& in, std::vector<std::uint8_t>& out, bool horizontal) {
    const int lines = static_cast<int>(horizontal ? h : w);
    const int length = static_cast<int>(horizontal ? w : h);
    for (int line = 0; line < lines; ++line) {
      const auto at = [&](int i) {
        const int val = std::clamp(i, 0, length - 1);
        return (horizontal ? static_cast<size_t>(line) * w + static_cast<size_t>(val)
                           : static_cast<size_t>(val) * w + static_cast<size_t>(line)) * 4u;
      };
      int sum[3] = {0, 0, 0};
      for (int delta = -kR; delta <= kR; ++delta) {
        const size_t src = at(delta);
        for (int channel = 0; channel < 3; ++channel) sum[channel] += in[src + static_cast<size_t>(channel)];
      }
      const int count = 2 * kR + 1;
      for (int i = 0; i < length; ++i) {
        const size_t offset = at(i);
        for (int channel = 0; channel < 3; ++channel) out[offset + static_cast<size_t>(channel)] = static_cast<std::uint8_t>(sum[channel] / count);
        out[offset + 3] = 255;
        const size_t add = at(i + kR + 1), remove = at(i - kR);
        for (int channel = 0; channel < 3; ++channel)
          sum[channel] += static_cast<int>(in[add + static_cast<size_t>(channel)]) - static_cast<int>(in[remove + static_cast<size_t>(channel)]);
      }
    }
  };
  pass(px, tmp, true);
  pass(tmp, px, false);
}

}  // namespace

void App::process_companion_backdrop(int which, u64 serial, std::vector<u8>&& rgba, u32 width, u32 height, render::Rect crop) {
  CompanionBackdrop& bd = companion_backdrops_[which];
  bd.reading = false;
  if (!dual_screen_feature_on() || serial != companion_backdrop_serial_) return;
  if (rgba.size() < static_cast<size_t>(width) * height * 4u || rgba.empty()) return;
  try {
    bd.job_battle = serial;
    bd.job = std::async(std::launch::async, [pixels = std::move(rgba), width, height, crop]() mutable {
      std::vector<std::uint8_t> out;
      try {
        u32 w = crop.w, h = crop.h;
        if (crop.x != 0 || crop.y != 0 || w != width || h != height) {
          std::vector<std::uint8_t> cropped(static_cast<size_t>(w) * h * 4u);
          for (u32 y = 0; y < h; ++y)
            std::memcpy(cropped.data() + static_cast<size_t>(y) * w * 4u,
                        pixels.data() + (static_cast<size_t>(y + static_cast<u32>(crop.y)) * width + static_cast<size_t>(crop.x)) * 4u,
                        static_cast<size_t>(w) * 4u);
          pixels.swap(cropped);
        }
        box_blur_darken_rgba(pixels, w, h);
        ::oc::crosswalk::AssetResponse enc;
        if (encode_rgba_png(enc, static_cast<int>(w), static_cast<int>(h), pixels.data())) out = std::move(enc.body);
      } catch (...) {
        out.clear();
      }
      return out;
    });
  } catch (...) {
    log::warn("crosswalk: could not process companion backdrop");
  }
}

// Before the normal scene is drawn: each background goes into its own offscreen target, so the displayed frame never changes.
void App::tick_battle_backdrop_capture(const SceneFrame& sf) {
  if (!crosswalk_ok) return;
  if (!dual_screen_feature_on()) {
    if (companion_backdrop_active_) {
      ++companion_backdrop_serial_;
      companion_backdrop_active_ = false;
    }
    for (CompanionBackdrop& bd : companion_backdrops_) {
      if (!bd.png.empty()) bd.png.clear();
      if (bd.target.valid()) bd.target.destroy();
      if (bd.job.valid() && bd.job.wait_for(std::chrono::seconds(0)) == std::future_status::ready) bd.job = {};
    }
    return;
  }
  if (!battle_ready || controlled) return;

  for (int i = 0; i < 2; ++i) {
    CompanionBackdrop& bd = companion_backdrops_[i];
    if (bd.job.valid() && bd.job.wait_for(std::chrono::seconds(0)) == std::future_status::ready) {
      try {
        std::vector<std::uint8_t> png = bd.job.get();
        if (bd.job_battle == companion_backdrop_serial_ && companion_backdrop_active_ && !png.empty()) {
          bd.png = std::move(png);
          ++bd.gen;
          log::info("crosswalk: companion {} backdrop captured gen {} ({} bytes)", i == 0 ? "field" : "battlefield", bd.gen,
                    bd.png.size());
        }
      } catch (...) {
        log::warn("crosswalk: companion backdrop processing failed");
      }
    }
  }

  if (!(battle_ok || battle_in_field)) {
    if (companion_backdrop_active_) {
      companion_backdrop_active_ = false;
      ++companion_backdrop_serial_;
    }
    return;
  }
  if (!battle.battle()) return;
  if (!companion_backdrop_active_ || companion_backdrop_battle_ != battle_starts) {
    companion_backdrop_active_ = true;
    companion_backdrop_battle_ = battle_starts;
    ++companion_backdrop_serial_;
    for (CompanionBackdrop& bd : companion_backdrops_) {
      bd.captured = false;
      bd.png.clear();
    }
  }

  const u32 fw = sf.frame.extent.width, fh = sf.frame.extent.height;
  if (fw < 2 || fh < 2) return;
  // The companion shows a blurred image: a reduced target keeps the readback small.
  const float scale = std::min(1.0f, std::min(1280.0f / static_cast<float>(fw), 960.0f / static_cast<float>(fh)));
  const u32 tw = std::max(2u, static_cast<u32>(std::lround(static_cast<float>(fw) * scale)));
  const u32 th = std::max(2u, static_cast<u32>(std::lround(static_cast<float>(fh) * scale)));

  for (int i = 0; i < 2; ++i) {
    CompanionBackdrop& bd = companion_backdrops_[i];
    if (bd.captured || bd.reading) continue;
    // the previous battle's image is still being encoded
    if (bd.job.valid()) continue;
    if (i == 0) {
      if (!battle_in_field || !world_ok || !world.view().loaded()) {
        bd.captured = true;
        continue;
      }
    } else {
      if (!battle.companion_snapshot_ready() || sf.results_up) continue;
    }
    bd.captured = true;
    if (!bd.target.valid() || bd.target.width() != tw || bd.target.height() != th) {
      bd.target.destroy();
      if (!bd.target.create(ctx, tw, th, false, false)) {
        log::warn("crosswalk: companion backdrop target could not be created");
        continue;
      }
    }
    const auto started = std::chrono::steady_clock::now();
    SceneFrame shot = sf;
    shot.pw = static_cast<float>(tw);
    shot.ph = static_cast<float>(th);
    const float black[4] = {0.0f, 0.0f, 0.0f, 1.0f};
    if (i == 0) {
      world.prepare_shadows(sf.frame, step.alpha);
      ctx.begin_target(bd.target, sf.frame, shot.pf, black);
      draw_field_slab(shot, shot.pf, shot.pw, shot.ph, true);
    } else {
      ctx.begin_target(bd.target, sf.frame, shot.pf, black);
      battle.draw_companion_snapshot(shot.pf);
    }
    ctx.end_target(bd.target);

    const render::Letterbox lb = game::BattleView::picture(static_cast<float>(tw), static_cast<float>(th));
    const int x0 = std::clamp(static_cast<int>(std::lround(lb.left())), 0, static_cast<int>(tw));
    const int y0 = std::clamp(static_cast<int>(std::lround(lb.oy)), 0, static_cast<int>(th));
    const int x1 = std::clamp(static_cast<int>(std::lround(lb.left() + lb.width())), 0, static_cast<int>(tw));
    const int y1 = std::clamp(static_cast<int>(std::lround(lb.oy + game::BattleView::kBufferRows * lb.scale_y)), 0, static_cast<int>(th));
    render::Rect crop{x0, y0, static_cast<u32>(std::max(0, x1 - x0)), static_cast<u32>(std::max(0, y1 - y0))};
    if (crop.w < 2 || crop.h < 2) crop = {0, 0, tw, th};

    const u64 serial = companion_backdrop_serial_;
    bd.reading = true;
    ctx.request_async_capture(bd.target, [this, i, serial, crop](std::vector<u8>&& rgba, u32 width, u32 height) {
      process_companion_backdrop(i, serial, std::move(rgba), width, height, crop);
    });
    const double ms = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - started).count();
    log::info("crosswalk: companion {} backdrop recorded offscreen {}x{} in {:.2f} ms", i == 0 ? "field" : "battlefield", tw, th, ms);
  }
}

void App::bake_crosswalk_enemy_model_still(const render::Frame& frame) {
  if (!crosswalk_ok || !frame.ctx) return;
  if (ctx.has_capture_request()) return;

  CrosswalkEnemyStill::Pending pend;
  {
    std::lock_guard lock(cw_enemy_still_.mu);
    if (!cw_enemy_still_.pending) return;
    pend = *cw_enemy_still_.pending;
  }

  constexpr u32 kStill = 512;
  if (!cw_enemy_still_.target_ok || cw_enemy_still_.target.width() != kStill) {
    cw_enemy_still_.target.destroy();
    cw_enemy_still_.target_ok = cw_enemy_still_.target.create(ctx, kStill, kStill, false, false);
    if (!cw_enemy_still_.target_ok) {
      std::lock_guard lock(cw_enemy_still_.mu);
      cw_enemy_still_.bake_failed = true;
      cw_enemy_still_.pending.reset();
      cw_enemy_still_.cv.notify_all();
      return;
    }
  }

  ui::EnemyModelSlot slot;
  slot.monster = pend.monster;
  slot.model = pend.model;
  slot.weapon_part = pend.weapon_part;
  slot.weapon_item = pend.weapon_item;
  slot.silhouette = pend.silhouette;
  slot.hd = pend.hd;
  // a few stand-by ticks for a slight turn
  slot.dt = 1.0f / 30.0f;
  // Fit bestiary-style box into the square still (PS1 px → window via unit_*).
  const float scale = static_cast<float>(kStill) / 320.0f;
  slot.unit_x = scale;
  slot.unit_y = scale;
  slot.origin_x = 0;
  slot.origin_y = 0;
  slot.box_x = 44;
  slot.box_y = 24;
  slot.box_w = 232;
  slot.box_h = 300;

  const float clear[4] = {0.08f, 0.05f, 0.03f, 1.0f};
  render::Frame sub;
  // Advance stand-by ticks, clearing between draws so earlier poses do not smear into a hall of mirrors.
  for (int i = 0; i < 12; ++i) {
    ctx.begin_target(cw_enemy_still_.target, frame, sub, clear);
    slot.dt = 1.0f / 30.0f;
    enemy_models.draw(sub, static_cast<float>(kStill), static_cast<float>(kStill), slot);
    ctx.end_target(cw_enemy_still_.target);
  }

  const std::string key = pend.key;
  ctx.set_capture_source(&cw_enemy_still_.target);
  ctx.request_capture([this, key](std::vector<u8>&& rgba, u32 w, u32 h) {
    const int cw = static_cast<int>(w), ch = static_cast<int>(h);
    const u8* png_src = rgba.data();
    ::oc::crosswalk::AssetResponse enc;
    const bool ok = encode_rgba_png(enc, cw, ch, png_src) && !enc.body.empty();
    {
      std::lock_guard lock(cw_enemy_still_.mu);
      if (ok) {
        cw_enemy_still_.png[key] = std::move(enc.body);
        if (cw_enemy_still_.png.size() > 24) cw_enemy_still_.png.erase(cw_enemy_still_.png.begin());
        cw_enemy_still_.bake_failed = false;
      } else {
        cw_enemy_still_.bake_failed = true;
      }
      if (cw_enemy_still_.pending && cw_enemy_still_.pending->key == key) cw_enemy_still_.pending.reset();
      cw_enemy_still_.cv.notify_all();
    }
  });
}

void App::bake_crosswalk_status_model_still(const render::Frame& frame) {
  if (!crosswalk_ok || !frame.ctx) return;
  // do not steal battle/screenshot captures
  if (ctx.has_capture_request()) return;

  CrosswalkModelStill::Pending pend;
  {
    std::lock_guard lock(cw_model_still_.mu);
    if (!cw_model_still_.pending) return;
    pend = *cw_model_still_.pending;
  }

  constexpr u32 kStill = 512;
  if (!cw_model_still_.target_ok || cw_model_still_.target.width() != kStill) {
    cw_model_still_.target.destroy();
    cw_model_still_.target_ok = cw_model_still_.target.create(ctx, kStill, kStill, false, false);
    if (!cw_model_still_.target_ok) {
      std::lock_guard lock(cw_model_still_.mu);
      cw_model_still_.bake_failed = true;
      cw_model_still_.pending.reset();
      cw_model_still_.cv.notify_all();
      return;
    }
  }

  ui::MenuModelSlot slot;
  slot.char_id = pend.char_id;
  slot.model = pend.model;
  slot.own_model = pend.own_model;
  slot.weapon_model = pend.weapon_model;
  slot.weapon_part = pend.weapon_part;
  slot.weapon_item = pend.weapon_item;
  slot.status = pend.status;
  slot.hd = pend.hd;
  slot.pose = pend.hurt ? 3 : 0;
  slot.session = cw_model_still_.session;
  // a few auto-turn ticks so the still is slightly angled
  slot.tick = 8;
  slot.dt = 0;
  // Full-body framing with padding (Status full-body ref) — not bust crop, not tiny silhouette.
  slot.camera.distance = 2400;
  slot.camera.yaw = 6 * 8;
  slot.camera_prev = slot.camera;
  {
    const float scale = static_cast<float>(kStill) / 400.0f;
    slot.unit_x = scale;
    slot.unit_y = scale;
    slot.origin_x = static_cast<float>(kStill) * 0.50f - scale * 320.0f;
    slot.origin_y = static_cast<float>(kStill) * 0.56f - scale * 240.0f;
  }

  const float clear[4] = {0.08f, 0.05f, 0.03f, 1.0f};
  render::Frame sub;
  ctx.begin_target(cw_model_still_.target, frame, sub, clear);
  crosswalk_status_model.draw(sub, static_cast<float>(kStill), static_cast<float>(kStill), slot);
  ctx.end_target(cw_model_still_.target);

  const std::string key = pend.key;
  ctx.set_capture_source(&cw_model_still_.target);
  ctx.request_capture([this, key](std::vector<u8>&& rgba, u32 w, u32 h) {
    // Keep the full square so feet and weapon stay in frame.
    const int cw = static_cast<int>(w), ch = static_cast<int>(h);
    const u8* png_src = rgba.data();
    ::oc::crosswalk::AssetResponse enc;
    const bool ok = encode_rgba_png(enc, cw, ch, png_src) && !enc.body.empty();
    {
      std::lock_guard lock(cw_model_still_.mu);
      if (ok) {
        cw_model_still_.png[key] = std::move(enc.body);
        // Soft cap: drop oldest-ish extras if the map grows (session-only).
        if (cw_model_still_.png.size() > 24) cw_model_still_.png.erase(cw_model_still_.png.begin());
        cw_model_still_.bake_failed = false;
      } else {
        cw_model_still_.bake_failed = true;
      }
      if (cw_model_still_.pending && cw_model_still_.pending->key == key) cw_model_still_.pending.reset();
      cw_model_still_.cv.notify_all();
    }
  });
}

void App::init_crosswalk() {
  crosswalk_ok = false;
  crosswalk_seq = 0;
  crosswalk_last_publish = std::chrono::steady_clock::time_point{};
  // A --config run (a route) listens only when its ini asks for it.
  if (!own_ini && !config.crosswalk_enabled) return;
  // Dual Screen Companion: keep a quiet loopback listener even when [CrossWalk] Enabled defaults off,
  // so a new install can reach the companion power button. Top-screen dual behaviour stays gated.
  try {
    crosswalk_server = std::make_unique<::oc::crosswalk::Server>();
    crosswalk_server->set_enabled_flag(true);
    crosswalk_server->set_asset_handler([this](std::string_view path, std::string_view query) {
      return serve_crosswalk_asset(path, query);
    });
    ::oc::crosswalk::CompanionSnapshot boot;
    boot.engine_version = OC_VERSION_STRING;
    boot.engine_commit = platform::exe_build_id();
    boot.health = ::oc::crosswalk::Health::Ok;
    boot.mode = "booting";
    boot.language = config.language;
    boot.element_symbols = config.element_symbols;
    boot.capabilities = {"snapshot.mode", "snapshot.health", "events.sse", "assets.live"};
    boot.dual_screen_companion = dual_screen_feature_on();
    boot.sequence = 0;
    crosswalk_server->publish(boot);
    if (!crosswalk_server->start(config.crosswalk_port)) {
      log::warn("crosswalk: failed to bind 127.0.0.1:{}; game continues without companion", config.crosswalk_port);
      crosswalk_server.reset();
      return;
    }
    crosswalk_ok = true;
    if (config.crosswalk_enabled)
      log::info("crosswalk: ready on {} (live assets on /api/v1/assets/*)", crosswalk_server->bind_string());
    else
      log::info("crosswalk: quiet listener on {} ([CrossWalk] Enabled=off; Dual Screen power can still reach)",
                crosswalk_server->bind_string());
  } catch (const std::exception& ex) {
    log::warn("crosswalk: init failed ({}); game continues", ex.what());
    crosswalk_server.reset();
    crosswalk_ok = false;
  } catch (...) {
    log::warn("crosswalk: init failed; game continues");
    crosswalk_server.reset();
    crosswalk_ok = false;
  }
}

void App::shutdown_crosswalk() {
  try {
    if (crosswalk_server) crosswalk_server->stop();
  } catch (...) {
  }
  crosswalk_server.reset();
  crosswalk_ok = false;
}

bool App::dual_screen_feature_on() const { return features.enabled(features::kDualScreenCompanion); }
bool App::dual_screen_astral_on() const { return features.value(features::kDualScreenCompanion, "DualScreenAstralFmv") != 0; }

// A feature the companion changed takes effect now.
void App::crosswalk_refresh(int id) {
#ifdef OC_FEATURE_LIVE_REFRESH
  refresh_feature(id);
#else
  const std::vector<features::ModInput> inputs = with_mods() ? mods.feature_inputs() : std::vector<features::ModInput>{};
  const features::Resolved now = features::resolve(inputs, config.features);
  features.values[id] = now.values.at(id);
  features.sources[id] = now.sources.at(id);
#endif
}

// The world Opassa Beach shows, when World Indicator on Opassa Beach is in this build.
std::optional<bool> App::crosswalk_opassa_home() {
#ifdef OC_FEATURE_OPASSA_WORLD_NAME
  if (!world_ok) return std::nullopt;
  const bool home = opassa_home();
  if (crosswalk_features::on_opassa(world.map_id())) return home;
#endif
  return std::nullopt;
}

void App::crosswalk_power(bool on) {
  store_feature(config, "DualScreenCompanion.Enabled", on ? 1 : 0);
  if (on && !config.dual_screen_handshake) {
    config.dual_screen_handshake = true;
    store_feature(config, "DualScreenCompanion.DualScreenAstralFmv", 1);
  }
  crosswalk_refresh(features::kDualScreenCompanion);
  save_config();
}

// CrossWalk off: only the handshake and the power button are read, and the companion is told that the feature is off.
void App::crosswalk_standby(std::chrono::steady_clock::time_point now, bool due) {
  if (astral_lab_open || astral_lab_pending) end_astral_lab();
  astral_end_live();
  for (const ::oc::crosswalk::ElementCommand& cmd : crosswalk_server->take_commands()) {
    if (lower_ascii(cmd.op) != "dual_screen_power") continue;
    if (cmd.value == "0" || cmd.value == "off" || cmd.value == "false" || cmd.value == "power_off") continue;
    crosswalk_power(true);
    crosswalk_standby_ = false;
    crosswalk_last_publish = {};
    return;
  }
  if (crosswalk_standby_ && (!due || !companion_connected())) return;
  crosswalk_standby_ = true;
  crosswalk_last_publish = now;
  ::oc::crosswalk::CompanionSnapshot snap;
  snap.protocol_version = ::oc::crosswalk::kProtocolVersion;
  snap.engine_version = OC_VERSION_STRING;
  snap.engine_commit = platform::exe_build_id();
  snap.sequence = ++crosswalk_seq;
  snap.health = ::oc::crosswalk::Health::Ok;
  snap.mode = "standby";
  snap.language = config.language;
  snap.capabilities = {"snapshot.mode", "snapshot.health", "events.sse"};
  snap.dual_screen_companion = false;
  snap.dual_screen_astral_fmv = false;
  snap.dual_screen_handshake = config.dual_screen_handshake;
  snap.companion_connected = companion_connected();
  snap.dual_screen_active = false;
  crosswalk_server->publish(std::move(snap));
}
bool App::companion_connected() const { return crosswalk_ok && crosswalk_server && crosswalk_server->companion_connected(); }
bool App::dual_screen_active() const { return dual_screen_feature_on() && companion_connected(); }
bool App::dual_astral_active() const { return dual_screen_active() && dual_screen_astral_on(); }

void App::update_crosswalk(int /*ticks*/) {
  if (!crosswalk_ok || !crosswalk_server) return;
  try {
    const auto now = std::chrono::steady_clock::now();
    const int interval = std::max(50, config.crosswalk_interval_ms);
    const bool due = crosswalk_last_publish.time_since_epoch().count() == 0 ||
                     now - crosswalk_last_publish >= std::chrono::milliseconds(interval);
    if (!dual_screen_feature_on()) {
      crosswalk_standby(now, due);
      return;
    }
    crosswalk_standby_ = false;

    const bool results_up = results_ok && results.active();
    const game::FlowState flow_state = flow_ready ? flow.state() : game::FlowState::Title;
    const bool field_vis = field_visible();
    const bool title_logo_ready = flow_ready ? flow.title_logo_ready() : true;
    const bool scene_mode = flow_ready ? flow.scene_mode() : false;
    const bool in_title_room = world_ok && world.room_name() == game::kTitleRoom;
    const ui::TitleScreen::Phase title_ui_phase =
        flow_ready ? flow.title().phase() : ui::TitleScreen::Phase::Prompt;
    std::string mode =
        mode_for(*this, world_ok, flow_ready, battle_in_field, battle_ok, movie_open, game_screen_up(), ui.options_open,
                 results_up, flow_state, field_vis);
    std::string title_phase =
        title_phase_for(world_ok, flow_ready, battle_in_field, battle_ok, movie_open, game_screen_up(), ui.options_open,
                        results_up, flow_state, field_vis, title_logo_ready, scene_mode, in_title_room, title_ui_phase,
                        movie_open ? movie_player.member() : std::string());
    // Astral dual-FMV lab: keep companion Field chrome (not CrossWalk logo boot over mode=movie).
    if (astral_session_on()) {
      title_phase = "field";
      if (mode == "movie") mode = "field";
    }

    const bool in_battle = battle_in_field || battle_ok;
    ui::GameState* gs_mut = nullptr;
    if (world_ok) gs_mut = &world.game_state();
    else if (flow_ready) gs_mut = &flow.game_state();
    // Drain before the publish throttle so allocate writes apply on the next tick, not next interval.
    const platform::ArtMode art_before = config.art_mode;
    const std::string bgm_before = config.bgm_source;
    const float master_before = config.master;
    const float music_before = config.music;
    const float sfx_before = config.sfx;
    const auto extra_before = crosswalk_features::extra_volumes(config);
    const int voice_before = config.voice_volume;
    const auto features_before = config.features;
    const int boosts_before = crosswalk_features::stat_boosts(config);
    const auto kept_settings = [&] {
      return std::make_tuple(config.master, config.music, config.sfx, config.voice_volume, config.element_symbols, config.art_mode,
                             config.bgm_source, config.party_hp_bars, config.cheats.enemy_hp_mode, crosswalk_features::extra_volumes(config));
    };
    const auto kept_before = kept_settings();
    const bool wrote = drain_element_commands(
        *crosswalk_server, config, features, gs_mut, world_ok ? &world : nullptr, in_battle ? &battle : nullptr, in_battle,
        [this]() {
          if (!dialogue_log_open && dialogue_log_allowed()) {
            dialogue_log_open = true;
            dialogue_log_held = 0;
            if (dialogue_log_view_ok) dialogue_log_view.open();
          }
        },
        [this]() { close_dialogue_log(); },
        [this](int id) {
          if (ui_sfx) ui_sfx(id);
        },
        [this]() {
          // Companion floppy: QuickSave mod + Field only (never battle / Results / FMV).
#ifdef OC_FEATURE_QUICK_SAVE
          if (!crosswalk_features::enabled(features, "QuickSave")) return;
          const bool over_battle =
              (battle_ok || battle_in_field) && !battle.transition_active() && !versus_running;
          const bool over_results = results_ok && results.active();
          if (over_battle || over_results || movie_open) return;
          perform_quick_save();
#endif
        },
        [this](const ::oc::crosswalk::ElementCommand& cmd) {
          if (cmd.op == "astral_config") astral_lab_configure(cmd);
          else astral_lab_play(cmd);
        },
        [this]() { astral_lab_pause(); },
        [this]() { astral_lab_stop(); },
        [this](bool on) { crosswalk_power(on); });
    if (wrote && (config.features != features_before || crosswalk_features::stat_boosts(config) != boosts_before)) {
      for (const features::Feature& feature : features::table()) {
        if (!feature.player || feature.settings.empty() || !feature.section || !*feature.section) continue;
        const std::string prefix = std::string(feature.section) + ".";
        const auto own = [&](const auto& list) {
          std::vector<std::pair<std::string, std::string>> out;
          for (const auto& entry : list)
            if (entry.first.starts_with(prefix)) out.push_back(entry);
          return out;
        };
        if (own(config.features) != own(features_before)) crosswalk_refresh(feature.id);
      }
      save_config();
    } else if (wrote && kept_settings() != kept_before) {
      save_config();
    }
    if (!dual_screen_feature_on()) {
      crosswalk_standby(now, true);
      return;
    }
    if (movie_open) astral_begin_live_if_hanyo();
    if ((astral_lab_open || astral_lab_pending) && !companion_connected()) end_astral_lab();
    // Companion HD/SD cheat: apply art + BGM live (same path as Options toggle).
    if (wrote && (config.art_mode != art_before || config.bgm_source != bgm_before)) {
      try {
        mp_ui.drop_faces();
        apply_art_mode();
        const bool remastered = config.bgm_source != "original";
        const bool battle_owns = battle_ready && battle.set_bgm_remastered(remastered);
        if (world_ok) world.set_bgm_remastered(remastered, !battle_owns);
        const std::string portraits =
            platform::art_is_hd(config.art_mode) ? config.portraits : std::string("1999");
        if (world_ok) world.set_portrait_set(portraits);
        if (menu_ok) menu.set_portrait_set(portraits);
        if (results_ok) results.set_portrait_set(portraits);
      } catch (...) {
      }
    }
    // Companion music/SFX sliders: apply bus gains live (rumble intensity is read each frame).
    if (wrote && (config.master != master_before || config.music != music_before || config.sfx != sfx_before ||
                  crosswalk_features::extra_volumes(config) != extra_before ||
                  config.voice_volume != voice_before)) {
      try {
        apply_audio_config();
      } catch (...) {
      }
    }
    // The randomizer follows companion feature toggles live.
    if (wrote) {
      try {
        const game::randomizer::Settings settings = game::randomizer::settings_from(features);
        if (!(settings == randomizer_settings)) {
          randomizer_settings = settings;
          randomizer_plan.reset();
          log::info("randomizer: {}, seed {}, spread {}", settings.enabled() ? "on" : "off", settings.seed, settings.spread);
          if (settings.enabled() && data_ready()) scan_service.start(files);
        }
      } catch (...) {
      }
    }

    static thread_local std::string last_mode;
    static thread_local std::string last_title_phase;
    static thread_local int last_room = -999;
    int room_id = -1;
    if (world_ok) room_id = world.vm().var(script::var::kMapId);
    // Battle: the command-menu cursor, target and list changes go out at once (33 ms floor) instead of waiting for the next interval tick, and the
    // interval itself drops to 100 ms while a fight is on, so the companion follows the in-game cursor.
    static thread_local std::size_t last_menu_sig = 0;
    std::size_t menu_sig = 0;
    if (in_battle) {
      try {
        const game::BattleView::CompanionMenu cm = battle.companion_menu();
        auto mix = [&](std::size_t v) { menu_sig = menu_sig * 1315423911u + v + 0x9e3779b9u; };
        mix(std::hash<std::string>{}(cm.state));
        mix(static_cast<std::size_t>(cm.pc + 2));
        mix(static_cast<std::size_t>(cm.cursor + 2));
        mix(static_cast<std::size_t>(cm.target + 2));
        mix(static_cast<std::size_t>(cm.swap_cursor + 2));
        mix(cm.rows.size());
        mix(cm.swap.size());
        mix(std::hash<std::string>{}(cm.pending));
      } catch (...) {
      }
    }
    const auto since_publish = now - crosswalk_last_publish;
    const bool menu_moved = in_battle && menu_sig != last_menu_sig && since_publish >= std::chrono::milliseconds(33);
    const bool battle_due = in_battle && since_publish >= std::chrono::milliseconds(std::min(interval, 100));
    // The companion's half of an Astral movie stops and starts with the top screen's, so a pause or resume goes out at once.
    const bool astral_held = astral_lab_paused || (movie_open && ((pause_ok && pause_screen.active()) || guide.open()));
    static thread_local bool last_astral_held = false, last_astral_on = false;
    const bool astral_on = astral_session_on();
    static thread_local std::optional<bool> last_opassa_home;
    const std::optional<bool> beach_home = crosswalk_opassa_home();
    const bool astral_moved = astral_on != last_astral_on || (astral_on && astral_held != last_astral_held) || beach_home != last_opassa_home;
    const bool material =
        mode != last_mode || title_phase != last_title_phase || room_id != last_room || wrote || menu_moved || astral_moved;
    if (!due && !material && !battle_due) return;
    last_astral_held = astral_held;
    last_astral_on = astral_on;
    last_opassa_home = beach_home;
    last_menu_sig = menu_sig;
    last_mode = mode;
    last_title_phase = title_phase;
    last_room = room_id;
    crosswalk_last_publish = now;
    ++crosswalk_seq;

    ::oc::crosswalk::CompanionSnapshot snap;
    snap.protocol_version = ::oc::crosswalk::kProtocolVersion;
    snap.engine_version = OC_VERSION_STRING;
    snap.engine_commit = platform::exe_build_id();
    snap.sequence = crosswalk_seq;
    snap.health = ::oc::crosswalk::Health::Ok;
    snap.mode = mode;
    snap.title_phase = title_phase;
    if (movie_open) {
      try {
        snap.movie_name = movie_player.member();
        snap.movie_seconds = movie_player.clock();
      } catch (...) {
      }
    }
    // Astral FMV: publish while session active (pending, playing, or paused).
    if (astral_session_on()) {
      ::oc::crosswalk::CompanionSnapshot::AstralLabSnap lab;
      lab.active = true;
      lab.playing = movie_open && !astral_held;
      lab.paused = astral_held;
      lab.pending = astral_lab_pending;
      lab.lab = astral_lab_open || astral_lab_pending;
      lab.live = astral_live_dual;
      lab.fade_both = astral_lab_fade_both;
      lab.dual_screen = astral_lab_dual_screen;
      lab.blank_top = astral_lab_blank_top();
      lab.offset_hundredths = astral_lab_offset_hundredths;
      lab.transition_ms = astral_lab_transition_ms;
      lab.fade_ms = astral_lab_fade_ms;
      lab.handoff_sec = astral_lab_handoff_sec;
      lab.seconds = movie_open ? movie_player.clock() : 0.0;
      lab.screen = lab.blank_top ? "bottom" : "top";
      lab.movie = astral_lab_movie;
      lab.fmv_url = "/api/v1/assets/fmv?id=astral";
      try {
        const std::string member = movie::resolve_member(files, astral_lab_movie, config.language);
        if (member.size() > 4 && (member.ends_with(".mp4") || member.ends_with(".mkv"))) {
          lab.video_url = "/api/v1/assets/fmv?id=astral&raw=1";
        } else if (astral_companion_remux_path(files.game_dir(), astral_lab_movie)) {
          // Companion H.264 remux present; engine stays on Bink2.
          lab.video_url = "/api/v1/assets/fmv?id=astral&raw=1";
        }
      } catch (...) {
      }
      snap.astral_lab = std::move(lab);
    }
    snap.language = config.language;
    snap.element_symbols = config.element_symbols;
    snap.capabilities = {"snapshot.mode", "snapshot.health", "events.sse", "assets.live"};
    // Advertise writeback capabilities by mode.
    if (gs_mut && !in_battle) {
      append_cap(snap, "commands.element");
      append_cap(snap, "commands.equip");
      append_cap(snap, "commands.party");
      append_cap(snap, "commands.options");
      append_cap(snap, "commands.use");
      if (world_ok) append_cap(snap, "commands.key_item");
    }
    // Cheats + dialogue log are always available while CrossWalk is up.
    append_cap(snap, "commands.cheats");
    append_cap(snap, "commands.log");
    append_cap(snap, "commands.sfx");
    append_cap(snap, "commands.save");
    append_cap(snap, "commands.movie");
    if (in_battle && battle.battle()) append_cap(snap, "commands.combat");

    // Live cheat mirrors for companion RDE buttons.
    snap.cheat_no_encounters = config.cheats.no_encounters;
    snap.cheat_battle_boost = config.cheats.battle_boost;
    snap.cheat_auto_battle = config.cheats.auto_battle;
    snap.cheat_god_mode = config.cheats.god_mode;
    snap.cheat_max_stamina = config.cheats.max_stamina;
    snap.cheat_free_elements = config.cheats.free_elements;
    snap.cheat_no_clip = config.cheats.no_clip;
    snap.cheat_always_hit = config.cheats.always_hit;
    snap.cheat_fast_mode = config.fast_mode;
    snap.cheat_slow_mode = config.slow_mode;
    snap.cheat_stat_boosts = crosswalk_features::stat_boosts(config);
    snap.player_hp_bars = config.party_hp_bars;
    {
      const auto mode = static_cast<size_t>(config.cheats.enemy_hp_mode);
      snap.enemy_hp_mode = mode < std::size(platform::kEnemyHpModeNames) ? platform::kEnemyHpModeNames[mode] : "off";
    }
    snap.audio_master = config.master;
    snap.audio_music = config.music;
    snap.audio_sfx = config.sfx;
    snap.audio_voice = std::clamp(config.voice_volume, 0, 100);
    crosswalk_features::publish_extra_volumes(config, snap);
    snap.quick_save_enabled = crosswalk_features::enabled(features, "QuickSave");
    for (const features::Feature& feature : features::table()) {
      if (!feature.player || feature.settings.empty() || !feature.section || !*feature.section) continue;
      bool on = features.enabled(feature.id);
      if (feature.id == features::kRandomizer) {
        on = features.value(features::kRandomizer, "Items") != 0 || features.value(features::kRandomizer, "Elements") != 0 ||
             features.value(features::kRandomizer, "Enemies") != 0 || features.value(features::kRandomizer, "StartGear") != 0 ||
             features.value(features::kRandomizer, "StartElements") != 0;
      }
      snap.features.push_back(crosswalk_features::snapshot(feature, features, config, on));
    }
    snap.start_paused = pause_ok && pause_screen.active();
    if (*snap.start_paused) {
      float rgb[3] = {1.0f, 0.47f, 0.47f};
      pause_screen.tint_sample(rgb);
      snap.pause_tint_r = rgb[0];
      snap.pause_tint_g = rgb[1];
      snap.pause_tint_b = rgb[2];
    }
    snap.art_mode = config.art_mode == platform::ArtMode::Modded ? "modded"
                    : config.art_mode == platform::ArtMode::Original ? "original" : "hd";
    snap.bgm_source = config.bgm_source.empty() ? "remastered" : config.bgm_source;
    {
      const int battle_ui = features.value(features::kDualScreenCompanion, "BattleUi");
      snap.battle_ui = battle_ui == 1 ? "top" : battle_ui == 2 ? "bottom" : "both";
    }
    snap.dual_screen_companion = dual_screen_feature_on();
    snap.dual_screen_astral_fmv = dual_screen_astral_on();
    snap.dual_screen_handshake = config.dual_screen_handshake;
    snap.companion_connected = companion_connected();
    snap.dual_screen_active = dual_screen_active();
    // Companion LOG: newest-last, capped for JSON size (empty otherwise).
    try {
      snap.dialogue_log.clear();
      const auto& entries = dialogue_log.entries();
      constexpr size_t kLogCap = 48;
      const size_t begin = entries.size() > kLogCap ? entries.size() - kLogCap : 0;
      for (size_t i = begin; i < entries.size(); ++i) {
        const save::DialogueEntry& src = entries[i];
        ::oc::crosswalk::CompanionSnapshot::DialogueLineSnap row;
        if (src.kind == save::DialogueEntry::Kind::Divider) {
          row.kind = "divider";
          row.area = src.area;
          row.play_seconds = static_cast<int>(src.play_seconds);
        } else {
          row.kind = "line";
          row.face = src.face;
          row.speaker = src.speaker;
          row.text = src.text;
          if (!src.choice.empty()) {
            if (!row.text.empty()) row.text.push_back('\n');
            row.text += "> ";
            row.text += src.choice;
          }
        }
        snap.dialogue_log.push_back(std::move(row));
      }
    } catch (...) {
    }
    if (world_ok) {
      snap.sim_ticks = static_cast<std::uint64_t>(world.tick_count());
      crosswalk_features::publish_passcodes(world, snap);
    }

    const ui::GameState* gs = gs_mut;

    NameSources names_src;
    names_src.lang_tables = &name_tables;
    names_src.lang = lang;
    names_src.tables = tables_ok ? &tables : nullptr;
    names_src.tables_ok = tables_ok;

    if (gs && tables_ok) {
      try {
        ::oc::crosswalk::LocationSnap loc;
        loc.room_id = world_ok ? world.vm().var(script::var::kMapId) : -1;
        loc.prev_room_id = world_ok ? world.vm().var(script::var::kPrevMapId) : -1;
        loc.room_stem = world_ok ? world.room_name() : std::string();
        // The live SCENARIO: the slot's copy only follows it when the state is captured.
        loc.scenario = world_ok ? static_cast<int>(world.vm().var(script::var::kScenario)) : static_cast<int>(gs->slot.progression());
        // Prophet / Melchior (Viper Manor): scenario 0x34 unlocks pause World Names + companion emblem.
        // Unknown progression (-1) counts as unlocked.
        const bool world_unlocked = loc.scenario < 0 || loc.scenario >= 0x34;
        loc.world_labels_unlocked = world_unlocked;
        {
          const data::World w = data::world_of(loc.room_stem);
          if (beach_home) loc.home_world = *beach_home;
          else if (w == data::World::Home) loc.home_world = true;
          else if (w == data::World::Another) loc.home_world = false;
          else if (loc.room_stem.rfind("wld_", 0) == 0) loc.home_world = ui::WorldName::home_map(loc.room_id);
        }
        std::string second;
        // Save caption (story progression) — keep for telemetry; UI Location uses map_name.
        loc.location_name = gs->location_name(name_tables, lang, &second);
        loc.location_name2 = second;
        loc.map_name = map_display_name(loc.room_stem, loc.room_id, world_unlocked);
        // Remember field locations so battle (esp. Debug Battle) can keep showing the last area name.
        // Never sticky attract/title/credits stems — those stay blank on the companion bar.
        const bool in_battle_now = battle_ok || battle_in_field;
        if (!in_battle_now && !loc.room_stem.empty() && !is_non_field_stem(loc.room_stem) &&
            (!loc.map_name.empty() || !loc.location_name.empty())) {
          last_field_location_ = loc;
          last_field_location_ok_ = true;
        }
        if (in_battle_now && last_field_location_ok_ &&
            (loc.room_stem.empty() || loc.map_name.empty())) {
          loc = last_field_location_;
        }
        snap.location = loc;
        append_cap(snap, "snapshot.location");
      } catch (...) {
      }

      try {
        const data::CharNames names = char_names();
        bool has_equipment = false;
        bool has_grids = false;
        int slot = 0;
        for (const int char_id : gs->party()) {
          if (char_id < 0) continue;
          if (char_id >= static_cast<int>(gs->slot.chars.size())) continue;
          ::oc::crosswalk::PartyMemberSnap member;
          member.slot = slot++;
          member.char_id = char_id;
          const save::SaveChar& ch = gs->slot.chars[static_cast<size_t>(char_id)];
          member.hp = ch.cur_hp;
          member.max_hp = ch.max_hp;
          const std::u32string uname =
              data::character_name(char_id, ch.model_id & 0xFF, data::NameContext::Menu, false, names);
          member.name = import::u32_to_utf8(uname);
          member.model_id = static_cast<int>(ch.model_id);
          member.status_persist = persist_status_names(ch.status);

          int innate_bits = 0;
          try {
            member.base_stats = base_stats_of(ch);
            const ui::Stats st = gs->stats(char_id);
            ::oc::crosswalk::StatsSnap stats;
            stats.atk = st.atk;
            stats.def = st.def;
            stats.hit = st.hit;
            stats.evd = st.evd;
            stats.mag = st.mag;
            stats.mdef = st.mdef;
            member.stats = stats;
            member.stamina_recovery = gs->stamina_recovery(char_id);
            innate_bits = gs->innate(char_id);
            member.innate_colour = innate_bits;
            const int cidx = colour_index_from_bits(static_cast<std::uint8_t>(innate_bits));
            member.innate_colour_index = cidx;
            member.innate_colour_name = colour_label(cidx);
          } catch (...) {
          }

          try {
            ::oc::crosswalk::EquipmentSnap eq;
            eq.weapon = gs->equipped(char_id, 0);
            eq.armour = gs->equipped(char_id, 1);
            eq.accessories[0] = gs->equipped(char_id, 2);
            eq.accessories[1] = gs->equipped(char_id, 3);
            eq.accessories[2] = gs->equipped(char_id, 4);
            fill_equipment_names(names_src, eq);
            member.equipment = std::move(eq);
            has_equipment = true;
          } catch (...) {
          }

          try {
            member.grid = copy_party_grid(names_src, *gs, char_id, innate_bits);
            if (!member.grid.empty()) has_grids = true;
          } catch (...) {
          }

          try {
            member.profile = profile_lines_for(names_src, *gs, char_id);
          } catch (...) {
          }

          snap.party_members.push_back(std::move(member));
          if (slot >= 3) break;
        }

        snap.ng_plus = gs->slot.new_game_plus();

        // Inactive recruits for SWAP (available, not in the active trio).
        try {
          std::vector<int> active = gs->party();
          for (int row = 0; row < gs->roster_rows(); ++row) {
            const int cid = gs->roster_at(row);
            if (cid < 0 || !gs->available(cid)) continue;
            if (std::find(active.begin(), active.end(), cid) != active.end()) continue;
            if (cid >= static_cast<int>(gs->slot.chars.size())) continue;
            const save::SaveChar& ch = gs->slot.chars[static_cast<size_t>(cid)];
            ::oc::crosswalk::RosterMemberSnap rm;
            rm.char_id = cid;
            const std::u32string uname =
                data::character_name(cid, ch.model_id & 0xFF, data::NameContext::Menu, false, names);
            rm.name = import::u32_to_utf8(uname);
            rm.hp = ch.cur_hp;
            rm.max_hp = ch.max_hp;
            rm.base_stats = base_stats_of(ch);
            rm.model_id = static_cast<int>(ch.model_id);
            rm.status_persist = persist_status_names(ch.status);
            int innate_bits = 0;
            try {
              const ui::Stats st = gs->stats(cid);
              ::oc::crosswalk::StatsSnap stats;
              stats.atk = st.atk;
              stats.def = st.def;
              stats.hit = st.hit;
              stats.evd = st.evd;
              stats.mag = st.mag;
              stats.mdef = st.mdef;
              rm.stats = stats;
              rm.stamina_recovery = gs->stamina_recovery(cid);
              innate_bits = gs->innate(cid);
              rm.innate_colour = innate_bits;
              const int cidx = colour_index_from_bits(static_cast<std::uint8_t>(innate_bits));
              rm.innate_colour_index = cidx;
              rm.innate_colour_name = colour_label(cidx);
            } catch (...) {
            }
            try {
              ::oc::crosswalk::EquipmentSnap eq;
              eq.weapon = gs->equipped(cid, 0);
              eq.armour = gs->equipped(cid, 1);
              eq.accessories[0] = gs->equipped(cid, 2);
              eq.accessories[1] = gs->equipped(cid, 3);
              eq.accessories[2] = gs->equipped(cid, 4);
              fill_equipment_names(names_src, eq);
              rm.equipment = std::move(eq);
            } catch (...) {
            }
            try {
              rm.grid = copy_party_grid(names_src, *gs, cid, innate_bits);
            } catch (...) {
            }
            try {
              rm.profile = profile_lines_for(names_src, *gs, cid);
            } catch (...) {
            }
            snap.roster.push_back(std::move(rm));
          }
        } catch (...) {
        }

        // Element bag for ELEM inventory pane.
        try {
          for (const save::ItemStack& stack : gs->slot.elements) {
            if (stack.id <= 0 || stack.qty <= 0) continue;
            ::oc::crosswalk::StockItemSnap row;
            row.id = stack.id;
            row.qty = stack.qty;
            row.name = resolve_element_name(names_src, stack.id);
            if (row.name.empty()) row.name = '#' + std::to_string(stack.id);
            const int bits = element_colour_bits(gs, names_src.tables_ok ? names_src.tables : nullptr, -1, 0, stack.id);
            row.colour_index = colour_index_from_bits(static_cast<std::uint8_t>(bits));
            row.colour = colour_label(row.colour_index);
            row.kind = element_kind_label(names_src.tables_ok ? names_src.tables : nullptr, gs, stack.id);
            // Companion window_ok / desc need nativeLevel + windowByte (ElemRec raw[6]/raw[0x12]).
            try {
              if (gs->rules) {
                if (const data::ElemRec* rec = gs->rules->elem(stack.id)) {
                  row.native_level = static_cast<int>(rec->level());
                  row.window_byte = static_cast<int>(rec->raw[0x12]);
                }
              } else if (names_src.tables_ok && names_src.tables &&
                         stack.id < static_cast<int>(names_src.tables->elements.size())) {
                const data::ElemRec& rec = names_src.tables->elements[static_cast<size_t>(stack.id)];
                row.native_level = static_cast<int>(rec.level());
                row.window_byte = static_cast<int>(rec.raw[0x12]);
              }
            } catch (...) {
            }
            snap.element_stock.push_back(std::move(row));
          }
        } catch (...) {
        }

        // Gear bag for EQUIP replacements.
        try {
          for (const save::ItemStack& stack : gs->slot.items) {
            if (stack.id <= 0 || stack.qty <= 0) continue;
            ::oc::crosswalk::StockItemSnap row;
            row.id = stack.id;
            row.qty = stack.qty;
            row.name = resolve_item_name(names_src, stack.id);
            if (row.name.empty()) row.name = '#' + std::to_string(stack.id);
            row.kind = item_kind_label(names_src.tables_ok ? names_src.tables : nullptr, stack.id);
            row.colour_index = -1;
            row.colour = "none";
            try {
              if (names_src.tables_ok && names_src.tables) {
                if (const data::ItemInfo* info = names_src.tables->item(stack.id)) {
                  row.equip_lo = static_cast<int>(info->equip_lo);
                  row.equip_hi = static_cast<int>(info->equip_hi);
                }
                if (const data::GearRec* gear = names_src.tables->gear_rec(stack.id)) {
                  row.power = static_cast<int>(gear->power());
                  row.mag = static_cast<int>(gear->mag());
                  row.acc = static_cast<int>(gear->acc());
                  row.flags = static_cast<int>(gear->flags());
                }
              }
            } catch (...) {
            }
            try {
              if (const import::TextTable* rows = name_tables.table("waa_spec")) {
                std::string desc;
                for (int ln = 0; ln < 3; ++ln) {
                  if (const std::string* line = rows->get(static_cast<std::uint64_t>(stack.id * 3 + ln), lang)) {
                    std::string str = *line;
                    while (!str.empty() && (str.back() == ' ' || str.back() == '\n' || str.back() == '\r')) str.pop_back();
                    size_t i = 0;
                    while (i < str.size() && (str[i] == ' ' || str[i] == '\n' || str[i] == '\r')) ++i;
                    if (i) str.erase(0, i);
                    if (str.empty()) continue;
                    if (!desc.empty()) desc.push_back(' ');
                    desc += str;
                  }
                }
                row.desc = std::move(desc);
              }
            } catch (...) {
            }
            snap.item_stock.push_back(std::move(row));
          }
        } catch (...) {
        }

        // Party Swap gates + reserve roster (OpenCross feature kPartySwap).
        try {
          snap.party_swap_enabled = features.enabled(features::kPartySwap);
          snap.has_tele_porter = gs->has_key_item(1);
          const int reserve = features.enabled(features::kPartySwap) ? features.value(features::kPartySwap, "Reserve") : 0;
          snap.party_swap_reserve = reserve;
          snap.party_swap_blocked = party_swap_block_reason(*gs, world_ok ? &world : nullptr);
          snap.reserve_char_ids.clear();
          if (reserve > 0) {
            for (const int cid : gs->reserve(reserve)) {
              if (cid >= 0) snap.reserve_char_ids.push_back(cid);
            }
          }
        } catch (...) {
        }

        snap.gold = static_cast<int>(gs->slot.gold());
        snap.play_seconds = static_cast<int>(gs->slot.playtime_frames() / 60u);
        snap.stars = static_cast<int>(gs->slot.stars_current());
        snap.stars_total = static_cast<int>(gs->slot.stars_total());
        try {
          snap.key_items = gs->key_items();
          snap.key_item_details.clear();
          for (int kid : snap.key_items) {
            ::oc::crosswalk::StockItemSnap row;
            row.id = kid;
            row.qty = 1;
            if (kid >= 0 && kid < static_cast<int>(tables.key_item_names.size()))
              row.name = tables.key_item_names[static_cast<size_t>(kid)];
            if (row.name.empty()) row.name = '#' + std::to_string(kid);
            row.kind = "key";
            try {
              if (const import::TextTable* rows = name_tables.table("keyitem")) {
                for (int ln = 0; ln < 3; ++ln) {
                  if (const std::string* line = rows->get(static_cast<std::uint64_t>(kid * 3 + ln), lang)) {
                    if (line->empty()) continue;
                    if (!row.desc.empty()) row.desc.push_back(' ');
                    row.desc += *line;
                  }
                }
              }
            } catch (...) {
            }
            snap.key_item_details.push_back(std::move(row));
          }
        } catch (...) {
        }
        try {
          snap.options = static_cast<int>(gs->options());
          snap.window_skin = static_cast<int>(gs->skin);
          snap.window_frames = static_cast<int>(gs->slot.frames & 0x7FFF);
        } catch (...) {
        }
        // Field key-item display order (1-based ids) from field.prg permutation of codes 0..63.
        try {
          snap.key_item_order.clear();
          static std::vector<int> cached_order;
          if (!cached_order.empty()) snap.key_item_order = cached_order;
          else if (auto prg = files.read("cdrom/prog/field.prg")) {
            constexpr int kSlots = 64;
            for (const size_t offset : {size_t{0x3E128}, size_t{0x3E9C8}}) {
              if (prg->size() < offset + static_cast<size_t>(kSlots)) continue;
              std::array<bool, kSlots> seen{};
              bool ok = true;
              for (int i = 0; i < kSlots; ++i) {
                const std::uint8_t code = (*prg)[offset + static_cast<size_t>(i)];
                if (code >= kSlots || seen[code]) {
                  ok = false;
                  break;
                }
                seen[code] = true;
              }
              if (!ok) continue;
              snap.key_item_order.reserve(static_cast<size_t>(kSlots));
              for (int i = 0; i < kSlots; ++i)
                snap.key_item_order.push_back(static_cast<int>((*prg)[offset + static_cast<size_t>(i)]) + 1);
              cached_order = snap.key_item_order;
              break;
            }
          }
        } catch (...) {
        }
        if (!snap.party_members.empty()) append_cap(snap, "snapshot.party");
        if (has_equipment) append_cap(snap, "snapshot.equipment");
        if (has_grids) append_cap(snap, "snapshot.grids");
        if (!snap.roster.empty()) append_cap(snap, "snapshot.roster");
        if (!snap.element_stock.empty()) append_cap(snap, "snapshot.elementStock");
        if (!snap.item_stock.empty()) append_cap(snap, "snapshot.itemStock");
      } catch (...) {
      }
    }

    if ((battle_in_field || battle_ok) && battle_ready) {
      try {
        if (const battle::Battle* b = battle.battle()) {
          ::oc::crosswalk::BattleSnap battle_snap;
          battle_snap.scene_id = b->scene();
          battle_snap.outcome = outcome_name(b->outcome());
          battle_snap.versus = b->versus();
          battle_snap.turn_side = side_name(b->versus(), b->turn_side());
          battle_snap.acting_side = side_name(b->versus(), b->acting_side());
          battle_snap.active_index = battle.companion_active_pc();
          try {
            const game::BattleView::CompanionCast cc = battle.companion_cast();
            if (cc.active) {
              battle_snap.cast_fx = cc.fx;
              battle_snap.cast_name = cc.name;
              battle_snap.cast_colour = cc.colour_index;
              battle_snap.cast_element_id = cc.element_id;
              battle_snap.cast_enemy = cc.enemy;
            }
          } catch (...) {
          }
          battle_snap.growth.stars = b->growth().star;
          battle_snap.growth.progress = b->growth().progress;
          battle_snap.growth.counter = b->growth().counter;
          {
            const auto mode = static_cast<size_t>(config.cheats.enemy_hp_mode);
            if (mode < std::size(platform::kEnemyHpModeNames))
              battle_snap.enemy_hp_mode = platform::kEnemyHpModeNames[mode];
            else
              battle_snap.enemy_hp_mode = "off";
            battle_snap.enemy_hp_numbers = config.cheats.enemy_hp_numbers;
          }
          const int enemy_hp_mode_i = static_cast<int>(config.cheats.enemy_hp_mode);

          bool has_live_grids = false;
          for (int i = 0; i < battle::kUnits; ++i) {
            const battle::Unit& unit = b->unit(i);
            if (!unit.present) continue;
            ::oc::crosswalk::BattleUnitSnap us;
            us.index = i;
            us.present = true;
            us.pc = unit.pc;
            us.src_id = unit.src_id;
            us.name = unit.name;
            us.hp = unit.hp;
            us.max_hp = unit.max_hp;
            us.stats.atk = unit.atk;
            us.stats.def = unit.def;
            us.stats.hit = unit.hit;
            us.stats.evd = unit.evd;
            us.stats.mag = unit.mag;
            us.stats.mdef = unit.mdef;
            us.stamina = unit.stamina;
            us.gauge = unit.gauge;
            us.gauge_max = unit.gauge_max;
            us.countdown = unit.countdown;
            us.status = battle_status_names(unit.lo, unit.hi);
            us.innate = unit.innate;
            us.innate_colour_index = colour_index_from_bits(unit.innate);
            us.innate_colour_name = colour_label(us.innate_colour_index);
            us.guard = unit.guard;
            if (unit.form >= 0) us.form = unit.form;
            if (unit.pc && i < battle::kPcSlots) {
              try {
                us.grid = copy_unit_grid(names_src, gs, unit, b, i);
                if (!us.grid.empty()) has_live_grids = true;
              } catch (...) {
              }
            }
            if (!unit.pc) {
              try {
                us.previously_defeated = collection.enemy_defeated(unit.src_id);
                us.bestiary_defeated = us.previously_defeated;
                us.bestiary_met = collection.enemy_met(unit.src_id) || us.previously_defeated;
              } catch (...) {
                us.previously_defeated = false;
                us.bestiary_defeated = false;
                us.bestiary_met = false;
              }
              us.hp_shown = game::bhud::enemy_hp_shown(enemy_hp_mode_i, true, b->versus(), us.previously_defeated);
            } else {
              us.hp_shown = true;
            }
            try {
              us.home_x = battle.companion_unit_home_x(i);
            } catch (...) {
              us.home_x = 0.0f;
            }
            us.letter = static_cast<int>(unit.letter);
            // Match battle HUD: gender >> 14 → 1 male, 2 female (rolled at spawn when record has none).
            us.sex = static_cast<int>((unit.gender >> 14) & 0x3);
            try {
              us.hidden = !unit.pc && battle.companion_unit_hidden(i);
            } catch (...) {
              us.hidden = false;
            }
            try {
              us.hp_float_visible = battle.companion_hp_float_visible(i);
            } catch (...) {
              us.hp_float_visible = false;
            }
            // In-game bestiary card fields (no wiki Strategy).
            if (!unit.pc && tables_ok && unit.src_id >= 0 &&
                static_cast<size_t>(unit.src_id) < tables.enemies.size()) {
              try {
                const data::StatRec& rec = tables.enemies[static_cast<size_t>(unit.src_id)];
                us.bestiary_max_hp = static_cast<int>(rec.max_hp());
                us.bestiary_gold = static_cast<int>(rec.gold());
                if (us.bestiary_defeated) {
                  us.bestiary_stats.atk = rec.atk();
                  us.bestiary_stats.def = rec.def();
                  us.bestiary_stats.hit = rec.hit();
                  us.bestiary_stats.evd = rec.evd();
                  us.bestiary_stats.mag = rec.mag();
                  us.bestiary_stats.mdef = rec.mdef();
                  us.bestiary_stats_known = true;
                }
                // Doppelgang: A6 bit7 = Cannot copy; else pool bit → Copied / Can copy.
                if (rec.raw[0xA6] & 0x80) {
                  us.doppelgang = -1;
                } else if (us.bestiary_met) {
                  int copied = 1;
                  try {
                    if (gs) {
                      const int slot = rec.raw[0x2B];
                      if ((gs->slot.var(0x3E0 + 2 * (slot >> 4)) >> (slot & 15)) & 1) copied = 2;
                    }
                  } catch (...) {
                  }
                  us.doppelgang = copied;
                } else {
                  us.doppelgang = 0;
                }
                // Weak status bits (English labels for companion).
                if (us.bestiary_defeated) {
                  static constexpr struct {
                    std::uint32_t bit;
                    const char* en;
                  } kWeak[] = {{0x1, "Poison"},     {0x8, "Burns"},      {0x10, "Sprain"},   {0x20, "Flu"},
                               {0x100, "Afraid"},   {0x2000, "Fatigued"}, {0x4000, "Asleep"}, {0x20000, "Dark"},
                               {0x40000, "Curse"},  {0x100000, "Confused"}, {0x2000000, "Dizzy"},
                               {0x20000000, "Frozen"}};
                  const std::uint32_t mask = rec.rd32(0x04);
                  std::string weak;
                  for (const auto& each : kWeak) {
                    if (mask & each.bit) {
                      if (!weak.empty()) weak += ", ";
                      weak += each.en;
                    }
                  }
                  us.weak_status = weak.empty() ? "-" : std::move(weak);
                  us.weak_status_known = true;
                }
                // Drop / rare drop / steal / rare steal (slots 0..3).
                const size_t drop_index = static_cast<size_t>(rec.drop_row() & 0x3FFF);
                const data::DropRow* drops =
                    drop_index < tables.drops.size() ? &tables.drops[drop_index] : nullptr;
                auto loot_name = [&](std::uint16_t word) -> std::string {
                  if (!word) return {};
                  if (word & 0x8000) return resolve_element_name(names_src, static_cast<int>(word & 0x7FFF));
                  return resolve_item_name(names_src, static_cast<int>(word));
                };
                auto fill_loot = [&](int slot, std::string& out, bool& known) {
                  const std::uint16_t word = drops ? drops->slot[static_cast<size_t>(slot)] : 0;
                  bool looted = false;
                  try {
                    looted = collection.enemy_loot(unit.src_id, slot);
                  } catch (...) {
                  }
                  if (looted && word) {
                    out = loot_name(word);
                    known = true;
                  } else if (us.bestiary_defeated && !word) {
                    out = "-";
                    known = true;
                  } else {
                    out.clear();
                    known = false;
                  }
                };
                fill_loot(0, us.drop, us.drop_known);
                fill_loot(1, us.rare_drop, us.rare_drop_known);
                fill_loot(2, us.steal, us.steal_known);
                fill_loot(3, us.rare_steal, us.rare_steal_known);
                // Locations: only places where this record has been encountered. Without any, the current fight's place.
                us.locations.clear();
                us.locations_known = false;
                if (us.bestiary_met) {
                  try {
                    us.locations = collection.enemy_places(unit.src_id);
                  } catch (...) {
                    us.locations.clear();
                  }
                  if (last_field_location_ok_) {
                    std::string here = last_field_location_.map_name;
                    if (here.empty()) here = last_field_location_.location_name;
                    if (!here.empty()) {
                      bool seen = false;
                      for (const std::string& known : us.locations)
                        if (known == here) seen = true;
                      if (!seen) us.locations.push_back(here);
                    }
                  }
                  us.locations_known = true;
                }
              } catch (...) {
              }
            }
            battle_snap.units.push_back(std::move(us));
          }

          battle_snap.party_grids_live.resize(static_cast<size_t>(battle::kPcSlots));
          for (int i = 0; i < battle::kPcSlots; ++i) {
            const battle::Unit& unit = b->unit(i);
            if (!unit.present || !unit.pc) continue;
            try {
              battle_snap.party_grids_live[static_cast<size_t>(i)] = copy_unit_grid(names_src, gs, unit, b, i);
              if (!battle_snap.party_grids_live[static_cast<size_t>(i)].empty()) has_live_grids = true;
            } catch (...) {
            }
          }

          ::oc::crosswalk::FieldEffectSnap field;
          const auto& ring = b->ring();
          const bool cast_busy = battle.companion_cast().active;
          static u64 held_ring_battle = ~u64{0};
          if (held_ring_battle != battle_starts) held_ring_valid_ = false;
          held_ring_battle = battle_starts;
          if (!cast_busy) {
            for (int i = 0; i < 3; ++i) held_ring_[static_cast<size_t>(i)] = ring[static_cast<size_t>(i)];
            held_ring_valid_ = true;
          }
          for (int i = 0; i < 3; ++i) {
            field.ring[i] = (cast_busy && held_ring_valid_) ? held_ring_[static_cast<size_t>(i)] : ring[static_cast<size_t>(i)];
            field.ring_names[i] = ring_colour_label(field.ring[i]);
          }
          field.colour_row_shown = b->colour_row_shown();
          field.summon_stars_left = b->star_counter(0);
          field.power_mod = b->field_state() & 3;

          // Stable URL: bump gen only when capture bytes change (never per-publish sequence → no BG blink).
          if (dual_screen_feature_on() && companion_backdrop_battle_ == battle_starts) {
            const std::string query = "?scene=" + std::to_string(battle_snap.scene_id) + "&v=";
            if (!companion_backdrops_[1].png.empty())
              battle_snap.backdrop_url = "/api/v1/assets/battle-backdrop" + query + std::to_string(companion_backdrops_[1].gen);
            if (!companion_backdrops_[0].png.empty())
              battle_snap.field_backdrop_url = "/api/v1/assets/field-backdrop" + query + std::to_string(companion_backdrops_[0].gen);
          }

          try {
            const game::BattleView::CompanionMenu cm = battle.companion_menu();
            // Publish when a menu is open, or when the HIT% pick meter still has bars.
            if (cm.state != "none" || !cm.hit_meter_picks.empty()) {
              ::oc::crosswalk::BattleMenuSnap ms;
              ms.state = cm.state;
              ms.pc = cm.pc;
              ms.cursor = cm.cursor;
              ms.rows = cm.rows;
              ms.row_dim = cm.row_dim;
              ms.target_mode = cm.target_mode;
              ms.target = cm.target;
              ms.targets = cm.targets;
              ms.pending = cm.pending;
              ms.pending_cell = cm.pending_cell;
              for (int k = 0; k < 3; ++k) {
                ms.hit_pct[k] = cm.hit_pct[k];
                ms.hit_dim[k] = cm.hit_dim[k];
                ms.hit_yellow[k] = cm.hit_yellow[k];
              }
              ms.hit_rows = cm.hit_rows;
              ms.hit_element_dim = cm.hit_element_dim;
              ms.hit_swap_dim = cm.hit_swap_dim;
              ms.hit_meter_picks = cm.hit_meter_picks;
              ms.hit_meter_done = cm.hit_meter_done;
              ms.cell_modes = cm.cell_modes;
              ms.swap_cursor = cm.swap_cursor;
              for (const game::BattleView::CompanionSwapEntry& companion_swap : cm.swap) {
                ::oc::crosswalk::BattleMenuSwapSnap battle_menu_swap;
                battle_menu_swap.char_id = companion_swap.char_id;
                battle_menu_swap.name = companion_swap.name;
                battle_menu_swap.hp = companion_swap.hp;
                battle_menu_swap.max_hp = companion_swap.max_hp;
                battle_menu_swap.colour_index = companion_swap.colour_index;
                ms.swap.push_back(std::move(battle_menu_swap));
              }
              battle_snap.menu = std::move(ms);
            }
          } catch (...) {
          }
          snap.battle = std::move(battle_snap);
          snap.field_effect = field;
          append_cap(snap, "snapshot.battle");
          append_cap(snap, "snapshot.fieldEffect");
          if (has_live_grids) append_cap(snap, "snapshot.grids");

          // Standalone [Debug] Battle often leaves GameState::party() as placeholder Serge×3
          // while live units are BattleParty (e.g. Serge/Kid/Sprigg). Prefer battle PC identities.
          std::vector<const ::oc::crosswalk::BattleUnitSnap*> pcs;
          for (const ::oc::crosswalk::BattleUnitSnap& u : snap.battle->units) {
            if (u.pc && u.present) pcs.push_back(&u);
          }
          bool party_degenerate = snap.party_members.empty();
          if (!party_degenerate && snap.party_members.size() > 1) {
            party_degenerate = true;
            const int id0 = snap.party_members.front().char_id;
            for (const ::oc::crosswalk::PartyMemberSnap& party_member : snap.party_members) {
              if (party_member.char_id != id0) {
                party_degenerate = false;
                break;
              }
            }
          }
          if (party_degenerate && !pcs.empty()) {
            snap.party_members.clear();
            int slot = 0;
            for (const ::oc::crosswalk::BattleUnitSnap* u : pcs) {
              ::oc::crosswalk::PartyMemberSnap member;
              member.slot = slot++;
              member.char_id = u->src_id;
              member.name = u->name;
              member.hp = u->hp;
              member.max_hp = u->max_hp;
              member.stats = u->stats;
              member.innate_colour = u->innate;
              member.innate_colour_index = u->innate_colour_index;
              member.innate_colour_name = u->innate_colour_name;
              member.grid = u->grid;
              member.status_persist = u->status;
              snap.party_members.push_back(std::move(member));
              if (slot >= 3) break;
            }
            append_cap(snap, "snapshot.party");
            if (!pcs.front()->grid.empty()) append_cap(snap, "snapshot.grids");
          }
        }
      } catch (...) {
      }
    }

    // Post-battle Results companion (PowerUp / Spoils / Boost). Omit the payload if anything throws.
    if (results_up) {
      try {
        ::oc::crosswalk::ResultsSnap rs;
        const auto phase = results.phase();
        switch (phase) {
          case game::BattleResults::Phase::PowerUp:
          case game::BattleResults::Phase::FadeIn:
            rs.screen = "powerup";
            rs.phase = phase == game::BattleResults::Phase::FadeIn ? "fadeIn" : "powerup";
            break;
          case game::BattleResults::Phase::Heal:
            rs.screen = "boost";
            rs.phase = "heal";
            break;
          case game::BattleResults::Phase::Healed:
            rs.screen = "boost";
            rs.phase = "healed";
            break;
          case game::BattleResults::Phase::Spoils:
            rs.screen = "spoils";
            rs.phase = "spoils";
            break;
          case game::BattleResults::Phase::Exit:
            rs.screen = "exit";
            rs.phase = "exit";
            break;
          default:
            rs.screen = "other";
            rs.phase = "other";
            break;
        }
        rs.gold = results.companion_gold();
        rs.star_up = results.companion_star_up();
        rs.star_page = results.companion_star_page();
        rs.star = results.companion_star();
        rs.counter = results.companion_counter();
        rs.cur = results.companion_cur();
        rs.heal_cursor = results.companion_heal_cursor();
        rs.gain_list = results.companion_gain_list();
        rs.header_url = rs.screen == "spoils" ? "assets/results/spoils-header.png?v=2"
                        : (rs.screen == "boost" ? "assets/results/heal-header.png?v=2"
                                                : "assets/results/powerup-header.png?v=2");
        auto fill_member = [](const game::BattleResults::CompanionRow& src) {
          ::oc::crosswalk::ResultsMemberSnap results_member;
          results_member.slot = src.slot;
          results_member.char_id = src.char_id;
          results_member.name = src.name;
          results_member.present = src.present;
          results_member.active = src.active;
          results_member.ko = src.ko;
          results_member.has_gain = src.has_gain;
          results_member.hp = src.hp;
          results_member.max_hp = src.max_hp;
          for (int i = 0; i < 7; ++i) {
            results_member.stats[i] = src.stat[static_cast<size_t>(i)];
            results_member.gains[i] = src.gain[static_cast<size_t>(i)];
          }
          return results_member;
        };
        for (const auto& row : results.companion_rows()) {
          if (!row.present) continue;
          rs.active.push_back(fill_member(row));
        }
        for (const auto& row : results.companion_bench_rows()) {
          if (!row.present || !row.has_gain) continue;
          if (gs && !gs->available(row.char_id)) continue;
          rs.inactive.push_back(fill_member(row));
        }
        for (const auto& drop : results.companion_drops()) {
          ::oc::crosswalk::ResultsDropSnap results_drop;
          results_drop.element = drop.element;
          results_drop.id = drop.id;
          results_drop.colour_index = drop.colour;
          results_drop.colour = colour_label(drop.colour);
          results_drop.name = drop.name;
          results_drop.kind = drop.element ? "element"
                   : drop.kind == 4 ? "material"
                   : drop.kind == 0 ? "weapon"
                   : drop.kind == 1 ? "armour"
                   : drop.kind == 2 ? "accessory"
                                    : "item";
          rs.drops.push_back(std::move(results_drop));
        }
        auto fill_heal = [&](const game::BattleResults::CompanionHealer& h) {
          ::oc::crosswalk::ResultsHealSnap out;
          out.id = h.id;
          out.count = h.count;
          out.name = resolve_element_name(names_src, h.id);
          try {
            if (tables_ok && static_cast<size_t>(h.id) < tables.elements.size()) {
              out.colour_index =
                  colour_index_from_bits(static_cast<std::uint8_t>(tables.elements[static_cast<size_t>(h.id)].colour_bit()));
              out.colour = colour_label(out.colour_index);
            }
          } catch (...) {
          }
          return out;
        };
        for (const auto& h : results.companion_healers()) rs.healers.push_back(fill_heal(h));
        for (const auto& h : results.companion_used()) rs.used.push_back(fill_heal(h));
        snap.results = std::move(rs);
        append_cap(snap, "snapshot.results");
      } catch (...) {
      }
    }

    crosswalk_server->publish(std::move(snap));
  } catch (const std::exception& ex) {
    log::warn("crosswalk: publish failed once ({}); continuing", ex.what());
  } catch (...) {
    log::warn("crosswalk: publish failed once; continuing");
  }
}

namespace {

// Opassa Beach Astral Amulet world-cross FMV (D4 #8,#520): a08hanyo disc1 / b08hanyo disc2.
// Not b28end (true ending) and not opening/title.
bool astral_alias_key(std::string_view key) {
  // Companion cheat key is often "astral_fmv" (commands.cheats path) — treat as Opassa hanyo alias.
  return key.empty() || key == "astral" || key == "astral_fmv" || key == "astralfmv" || key == "astral_amulet" ||
         key == "astralamulet" || key == "oppassa" || key == "oppassa_astral" || key == "amulet" || key == "hanyo" ||
         key == "world_cross" || key == "worldcross";
}

std::string astral_movie_name(std::string_view id, int disc) {
  std::string key(id);
  for (char& ch : key) {
    if (ch >= 'A' && ch <= 'Z') ch = static_cast<char>(ch - 'A' + 'a');
  }
  if (astral_alias_key(key) || key == "b28end" || key == "ending" || key == "true_ending")
    return disc >= 2 ? "b08hanyo" : "a08hanyo";
  if (!std::all_of(key.begin(), key.end(), [](char ch) { return (ch >= 'a' && ch <= 'z') || (ch >= '0' && ch <= '9') || ch == '_'; }))
    return disc >= 2 ? "b08hanyo" : "a08hanyo";
  return key;
}

std::string astral_twin_stem(std::string_view name) {
  if (name == "a08hanyo") return "b08hanyo";
  if (name == "b08hanyo") return "a08hanyo";
  return {};
}

std::string astral_hanyo_stem(std::string_view name) {
  std::string key(name);
  for (char& ch : key) {
    if (ch >= 'A' && ch <= 'Z') ch = static_cast<char>(ch - 'A' + 'a');
  }
  if (key.find("a08hanyo") != std::string::npos) return "a08hanyo";
  if (key.find("b08hanyo") != std::string::npos) return "b08hanyo";
  return {};
}

}  // namespace

bool App::astral_session_on() const { return astral_lab_open || astral_lab_pending || astral_live_dual; }

bool App::astral_lab_blank_top() const {
  if (!dual_astral_active()) return false;
  if (!astral_lab_dual_screen || !movie_open) return false;
  if (astral_lab_pending) return false;
  if (!astral_lab_open && !astral_live_dual) return false;
  const double cut = std::max(0.0, astral_lab_handoff_sec - 0.01);
  return movie_player.clock() >= cut;
}

void App::astral_lab_configure(const ::oc::crosswalk::ElementCommand& cmd) {
  if (cmd.has_offset_hundredths) astral_lab_offset_hundredths = cmd.offset_hundredths;
  if (cmd.has_fade_ms) astral_lab_fade_ms = std::clamp(cmd.fade_ms, 0, 10000);
  if (cmd.has_handoff_sec) {
    astral_lab_handoff_sec = std::clamp(cmd.handoff_sec, 0.5, 30.0);
  } else if (cmd.has_transition_ms && cmd.transition_ms >= 1000) {
    astral_lab_handoff_sec = std::clamp(static_cast<double>(cmd.transition_ms) / 1000.0, 0.5, 30.0);
  }
  if (cmd.has_transition_ms) {
    astral_lab_transition_ms = (cmd.transition_ms >= 1000) ? 0 : std::clamp(cmd.transition_ms, 0, 500);
  }
  astral_lab_fade_both = cmd.fade_both;
  astral_lab_dual_screen = cmd.dual_screen && dual_astral_active();
  log::info("crosswalk: astral config handoff_sec={:.2f} dual={}", astral_lab_handoff_sec, astral_lab_dual_screen ? 1 : 0);
}

void App::astral_lab_play(const ::oc::crosswalk::ElementCommand& cmd) {
  if (!dual_screen_active()) return;
  astral_lab_configure(cmd);

  // Live field hanyo owns the decoder; do not steal it for a lab preview mid-story.
  if (astral_live_dual && movie_open) {
    log::info("crosswalk: astral lab play ignored (live hanyo running)");
    return;
  }

  const int disc = world_ok ? world.disc() : 2;
  if (!cmd.name.empty()) astral_lab_movie = astral_movie_name(cmd.name, disc);
  else astral_lab_movie = astral_movie_name("astral", disc);

  // Restart / fresh play: stop any current lab or theatre movie first.
  if (cmd.restart || astral_lab_open || theatre_open || movie_open) {
    if (theatre_open) end_theatre();
    else if (astral_lab_open) end_astral_lab();
    else if (movie_open) {
      movie_player.close();
      movie_open = false;
      astral_end_live();
    }
  }

  astral_lab_paused = false;
  astral_lab_open = true;
  // Start promptly. Optional tiny lead-in only; do not use handoffSec / large transitionMs as start delay.
  const int delay_ms = std::max(0, astral_lab_transition_ms);
  astral_lab_start_at = std::chrono::steady_clock::now() + std::chrono::milliseconds(delay_ms);
  astral_lab_pending = true;
  log::info("crosswalk: astral lab play movie={} handoff_sec={:.2f} dual={} lead_ms={} fade_ms={}", astral_lab_movie,
            astral_lab_handoff_sec, astral_lab_dual_screen ? 1 : 0, delay_ms, astral_lab_fade_ms);
}

void App::astral_begin_live_if_hanyo() {
  if (astral_lab_open || astral_lab_pending || !movie_open) return;
  std::string stem = astral_hanyo_stem(movie_player.member());
  if (stem.empty()) return;
  if (!dual_astral_active()) {
    // Stock top-screen FMV until the Dual Screen Companion feature, Astral FMV, and a companion are all on.
    astral_end_live();
    return;
  }
  if (astral_live_dual && astral_lab_movie == stem) return;
  astral_live_dual = true;
  astral_lab_dual_screen = true;
  astral_lab_movie = stem;
  log::info("crosswalk: live astral hanyo {} handoff_sec={:.2f} dual=1", astral_lab_movie, astral_lab_handoff_sec);
}

void App::astral_end_live() {
  if (!astral_live_dual) return;
  astral_live_dual = false;
  log::info("crosswalk: live astral hanyo ended");
}

void App::astral_lab_pause() {
  // field movie skip/pause stays with the game
  if (astral_live_dual) return;
  if (!astral_lab_open && !astral_lab_pending) return;
  astral_lab_paused = !astral_lab_paused;
  if (movie_open) movie_player.set_paused(astral_lab_paused);
  log::info("crosswalk: astral lab {}", astral_lab_paused ? "paused" : "resumed");
}

void App::astral_lab_stop() {
  // never abort story Opassa FMV from companion stop_fmv
  if (astral_live_dual) return;
  if (!astral_lab_open && !astral_lab_pending) return;
  end_astral_lab();
}

void App::astral_lab_tick() {
  if (!astral_lab_pending || astral_lab_paused) return;
  if (std::chrono::steady_clock::now() < astral_lab_start_at) return;
  astral_lab_pending = false;

  try {
    game::FieldWorld::MovieRequest request;
    request.index = -1;
    request.fade = astral_lab_fade_both;
    request.name = astral_lab_movie;
    const int disc = world_ok ? world.disc() : 2;
    if (!open_movie(request, disc)) {
      const std::string twin = astral_twin_stem(astral_lab_movie);
      bool ok = false;
      if (!twin.empty()) {
        request.name = twin;
        ok = open_movie(request, disc >= 2 ? 1 : 2) || open_movie(request, disc);
        if (ok) astral_lab_movie = twin;
      }
      if (!ok) {
        log::warn("crosswalk: astral lab could not open movie '{}' (stopped)", astral_lab_movie);
        end_astral_lab();
        return;
      }
    }
    // Theatre-like: field stays still; do not route through FieldWorld::play_movie.
    theatre_open = false;
    astral_lab_open = true;
    extras_music = true;
    mixer.stop();
    if (astral_lab_paused) movie_player.set_paused(true);
    log::info("crosswalk: astral lab top FMV started ({}) handoff={:.2f}s dual={}", movie_player.member(), astral_lab_handoff_sec,
              astral_lab_dual_screen ? 1 : 0);
  } catch (...) {
    log::warn("crosswalk: astral lab tick failed (stopped)");
    try {
      end_astral_lab();
    } catch (...) {
      astral_lab_open = false;
      astral_lab_pending = false;
      movie_open = false;
    }
  }
}

void App::end_astral_lab() {
  const bool fade = astral_lab_fade_both;
  astral_lab_pending = false;
  astral_lab_paused = false;
  try {
    if (movie_open) {
      // Map lab fade_ms onto held fade when closing (approx 60 Hz frames).
      movie_fade = fade;
      movie_player.close(true, fade);
      movie_open = false;
    }
  } catch (...) {
    movie_open = false;
  }
  astral_lab_open = false;
  try {
    ctx.set_clear_color(0.08f, 0.09f, 0.14f);
  } catch (...) {
  }
  try {
    give_music_back();
  } catch (...) {
  }
  log::info("crosswalk: astral lab stopped");
}

}  // namespace oc::app
