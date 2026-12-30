#pragma once
// FieldWorld: the field game mode. Owns the room (RoomView), the entity table (one Ent per script entity: actor, motion,
// flags), the player, the field script VM, the dialogue box, the camera state machine, fades and the room-change flow.
// It implements script::FieldHost, i.e. every world effect a room script can ask for.
//
// Frame use (app/app_run.cpp, app/app_draw.cpp):
//   update(input, ticks)                        once per frame, ticks = 60 Hz steps to simulate (may be 0)
//   draw_background(...)  [SpriteBatch pass]    background layers + floor shadows
//   draw_actors(...)      [3D pass]             skinned models
//   draw_overlay(...)     [SpriteBatch resume]  dialogue window + fade
//
// Entity -> model rules:
//   SETUP_NPC n  -> room model n (.bin subfile 11 + n, texture = the .ctd TIM named by its header), own s4 animations.
//   SETUP_PC ref -> party slot (0xFF leader, 0xFE, 0xFD) -> character -> fieldobj/player/<folder> (+ the model byte's pack, model_pack()).
//   SET_ANIMATION n -> s4 clip n (n < 0x80) or ex clip n - 0x80.
#include <array>
#include <functional>
#include <future>
#include <map>
#include <memory>
#include <optional>
#include <set>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "audio/mixer.h"
#include "audio/sfx.h"
#include "assets/battle_stage.h"
#include "assets/room_effects.h"
#include "game/actor.h"
#include "game/button_panel.h"
#include "game/disc_index.h"
#include "game/mod_rooms.h"
#include "game/mod_vars.h"
#include "game/effects/emitter_system.h"
#include "game/effects/gpu_effects.h"
#include "game/effects/room_meshes.h"
#include "game/effects/sequence_player.h"
#include "game/field_battle_handoff.h"
#include "game/field_camera.h"
#include "game/field_model_source.h"
#include "game/field_input.h"
#include "game/field_watchdog.h"
#include "game/menu_rig.h"
#include "game/remote_parties.h"
#include "game/room_lighting.h"
#include "game/room_view.h"
#include "render/render_target.h"
#include "render/shadow_pipeline.h"
#include "import/ps1_text.h"
#include "import/room_cards.h"
#include "import/room_fixes.h"
#include "import/text.h"
#include "net/presence.h"
#include "platform/window.h"
#include "script/field_host.h"
#include "script/field_vm.h"
#include "ui/dialogue_box.h"
#include "ui/menu/game_state.h"

namespace oc::import {
class Ps1Font;
}

namespace oc::game {

// A script-started movement of one entity (walk / follow / move / tween / jump).
struct Motion {
  bool active = false;
  script::MotionKind kind = script::MotionKind::Walk;
  // target (world units); target_y: ty is meaningful
  float tx = 0, ty = 0, tz = 0;
  bool target_y = false;
  // follow kinds
  int target_ent = -1;
  // remaining ticks for timed kinds (0 = until arrival)
  int frames = 0;
  // tween / jump
  int total = 0, elapsed = 0;
  // start of a tween / jump
  float sx = 0, sy = 0, sz = 0;
  // jump height (unused by JUMP_MOVE, which uses the ballistic step)
  float arc = 0;
  // JUMP_MOVE vertical velocity per tick (+2 per tick = gravity)
  float vy = 0;
  // JUMP_MOVE horizontal step per tick (distance / (frames + 1))
  float step_x = 0, step_z = 0;
  int heading = 0;
  // facing the start form left (bearing to the target, or unchanged when gated): the wait form re-asserts it
  int facing = 0;
  // the shown facing at the start (42 / 43 copy it to Ent::curve_h[slot])
  int curve_h = 0;
  // script slot that started it: index of the curved heading
  int slot = 0;
  // script id held by that record at the start (the motion is orphaned once the record is released)
  int rec_id = -1;
  // this tick another record of the entity ran instead (preempted): no step, no walk clip
  bool paused = false;
  // plays the walk / run clip while it lasts
  bool walking = false;
  // follower AI: run clip
  bool running = false;
  int stuck = 0;
  // position written directly (no wall collision, the walk triangle left as it is): formation walks of the party
  bool direct = false;
  // a direct walk that ends seated on the walk-mesh floor (84 / DF); the 86 regroup ends at its target height instead
  bool seat = true;
  // formation walks (84 / DF): facing written on arrival, -1 = none
  int final_facing = -1;
  // script slot of the formation op's caller: its flag gates that facing
  int gate_slot = 0;
};

struct Ent {
  Actor actor;
  // room model index, -1 none
  int model = -1;
  // party character (party entities)
  int char_id = -1;
  // party slot 0..2 if SETUP_PC bound it
  int pc_slot = -1;
  // a script (or the spawn) positioned it
  bool placed = false;
  // bind_party_entity set kInactive because its party slot is empty (cleared when the slot is filled again)
  bool slot_inactive = false;
  // SETUP_DIALOG_WINDOW (62) x, y, cols, lines, flags: kept per entity
  std::array<int, 5> win{};
  // ran UPDATE_CHARACTER (0A / 0B) this tick: only then does the party-follow logic move a follower
  bool updating = false;
  // the follow rules took this member this tick: the terrain push leaves it alone
  bool followed = false;
  // the trail entry a walk to a push tile aims at, then the entry its replay writes next
  int trail_index = 0;
  // SET_POSITION_XYZ: the height is script-controlled, not snapped to the walk mesh
  bool y_free = false;
  Motion motion;
  // A0 wander: window timer
  int sway_timer = 0;
  // this window walks (set) or stands (clear)
  bool sway_bit = false;
  // the preferred turn direction of the walk, re-picked with a 1/256 chance per tick
  bool sway_dir = false;
  // the heading A0 asked to walk this tick (-1 = no step); the movement phase takes the step after every script has run
  int wander_heading = -1;
  // ENTITY_RGB (A1); 128 = neutral, drawn as a colour multiplier
  std::array<u8, 3> rgb{128, 128, 128};
  int attach_to = -1;
  // attach point of the parent's model (D6 U)
  int attach_point = 0;
  // FE 46: x, y, z offset in the parent joint's space
  std::array<s16, 3> attach_off{};
  // FE 47: rotation angles relative to the parent joint
  std::array<s16, 3> attach_rot{};
  // FE 03: axis (4 / 8 / 0x10 = x / y / z) of the reflected copy, 0 = none
  int mirror_axis = 0;
  // FE 03: plane * 2 (copy axis = plane2 - pos)
  int mirror_plane2 = 0;
  // AC: whole model semi-transparent with ABR n - 1, -1 = off
  int model_abr = -1;
  // FE 45: drawn with the white CLUT
  bool flash = false;
  // FE 45: U (white CLUT row 0xF5 + U)
  int flash_row = 0;
  // party entities: the character's model byte the actor shows
  int char_model = -1;
  // SET_DIALOG_FACE portrait id of this entity (-1 none)
  int face = -1;
  // short description for the debug view
  std::string note;
  // flat light colour, eased per tick (room_lighting.h)
  ActorLight light;
  // The actor's colour multiplier (light and ENTITY_RGB) at the start of the tick; the draw blends from it to the current one.
  std::array<float, 3> tint_prev{1.0f, 1.0f, 1.0f};
  bool light_init = false;
  // route check: ticks a party follower stood off the walkable mesh
  int off_mesh_ticks = 0;
  // FE 06 pushable: velocity handed over by the player's hit, applied on the next no-hit tick
  bool pend = false;
  float pend_x = 0, pend_z = 0;
  // ticks the controlled entity has pressed against this solid (FE 25 lets it through after 0x40)
  int press_ticks = 0;
  // ticks spent in water (ripple cadence)
  u16 wake_count = 0;
  // shadow strength: starts at 0x40, eases toward (R+G+B)/6, 0 on water / stairs
  int shadow_grey = 0x40;
  // shadow_grey at the start of the tick; the drawn shadow blends from it (FieldWorld::drawn_shadow_grey).
  int shadow_grey_prev = 0x40;
  // [Enhancements] Lighting: this frame's tile of the shadow mask, -1 = the blob, and the units it spans either way of the actor.
  int shadow_tile = -1;
  float shadow_half = 0;
  // Its floor's rise per unit of x and z, eased: walk-mesh triangles change slope at a step, which the tile's span would show as a jump.
  float shadow_slope_x = 0, shadow_slope_z = 0;
  // The curved-walk heading of each script slot (FE 2D). 42 / 43 start it at the shown facing; 44 / 45 / 46 keep the
  // slot's last value. Internal angles; 0x800 = the engine's 0.
  std::array<int, 8> curve_h{0x800, 0x800, 0x800, 0x800, 0x800, 0x800, 0x800, 0x800};
  // debug: foot events (model var 1) seen, for the route log
  int foot_events = 0;
  // debug: clip name last logged for this entity
  std::string last_clip;
};

// [Debug] test hooks.
struct FieldDebug {
  // walk the player to a talkable NPC
  bool auto_walk = false;
  // press the action key at this tick
  int action_tick = 200;
  // entity to walk to (-1 = nearest NPC with an ON_ACTION script)
  int target = -1;
  // press confirm every N ticks while a dialogue is open (0 = never)
  int auto_confirm = 0;
  // put the player next to the target instead of walking
  bool teleport = false;
  // open this dialogue message at tick 30 (-1 = off)
  int show_message = -1;
  // ... with lines 0..show_choice as the choice (-1 = plain)
  int show_choice = -1;
  // ... starting at this line (E1 first line)
  int show_choice_first = 0;
  // ... with this portrait id forced (-1 = none)
  int show_face = -1;
  // ... with these window flags (the dialog op's flag byte; 0x800 / 0x1000 put the portrait right / left)
  int show_flags = 0;
};

class FieldWorld final : public script::FieldHost {
 public:
  FieldWorld();
  ~FieldWorld() override;
  FieldWorld(const FieldWorld&) = delete;
  FieldWorld& operator=(const FieldWorld&) = delete;

  bool init(const vfs::Vfs& files, render::GpuContext& ctx, render::SpriteBatch& sprites, render::MeshPipeline& meshes,
            import::Lang lang);
  void shutdown();

  // Loads a room by file stem and runs its INIT scripts. `param` = ROOM_PARAM (selects the entrance record).
  bool load_room(std::string_view name, int param = 0);
  // Starts preparing the room a load_room is about to enter (script room id, the disc it is on) on a worker thread, while the screen
  // fades out; a room on the other disc is not prepared. drop_room_prefetch waits for it and throws it away.
  void prefetch_room(int room_id, int disc);
  void drop_room_prefetch() { view_.drop_prefetch(); }
  // Starts loading the field models of a save's party on worker threads (the load fade-out), so the first room after a load has them.
  void prefetch_party_models(const save::SaveSlot& slot);
  const std::string& room_name() const { return view_.room_name(); }
  // Multiplayer: the local party for the presence messages, and the remote parties drawn in this room (never entities: no scripts, no
  // collision, no game state). remote_labels() is valid after the last draw.
  net::LocalPresence local_presence() const;
  void set_remote_parties(std::vector<net::RemoteParty> parties, const net::RemoteDrawOptions& options);
  std::vector<net::RemoteLabel> remote_labels() const;
  // The local leader's label point (pid and text empty), valid after the last draw; none while labels are off or the leader is not on show.
  std::optional<net::RemoteLabel> local_label() const { return local_label_; }
  const std::vector<std::string>& room_list() const { return view_.rooms(); }

  // force: re-read the art even if `hd` is unchanged (HD <-> Modded, mod list edits)
  void set_art_mode(bool hd, bool force = false);
  void set_language(import::Lang lang);
  // Audio: the BGM mixer and the SFX sink (both optional, not owned). Song ids go through audio/bgm_table.h.
  void set_audio(audio::Mixer* mixer, audio::Sfx* sfx);
  // [Features] SavePointsHeal: the save point script (FE 72) restores every recruited character to full HP.
  void set_save_point_heal(bool on) { save_point_heal_ = on; }
  // [Features] EnhancedSavePoints: the menu a save point script opens was just requested (once).
  bool take_save_point_touch() { return std::exchange(save_point_touch_, false); }
  // The green heal counters over the party, placed by the last draw.
  struct HealLabel {
    float x = 0, y = 0;
    int amount = 0, age = 0;
  };
  static constexpr int kHealPopTicks = 100;
  const std::vector<HealLabel>& heal_labels() const { return heal_labels_; }
  void advance_heal_pops(int ticks);
  // [Audio] BgmSource: remastered = RDE .sab streams; original = the PS1 AKAO sequence (musicNNN + its bank) on our sequencer.
  // Flow rule: New Game / Continue end the title music (the title room's song must not carry into the next room) and forget the
  // music a battle start pushed and the music resume's places.
  void stop_music() {
    if (mixer_) {
      mixer_->stop();
      mixer_->drop_pushed_music();
    }
    pending_song_ = -1;
    song_change_ = {};
    last_song_ = -1;
  }
  // The room's current song from its start, after the mixer was stopped outside the scripts (the title prompt's music fade).
  void restart_song() {
    if (last_song_ >= 0) start_song(last_song_, bgm_volume_, 0.0, false);
  }
  // The room's song again after the host played music of its own over it (the Extras jukebox and theatre): a song that loops starts as a
  // resumable song (from where it was cut under the music resume, else from its start); otherwise the music stays stopped.
  void resume_room_song();
  // The field's sounds around a menu screen that replaces the field (fade out as it opens, the C6 slots back as it closes).
  void fade_screen_sounds(bool opening);
  void set_bgm_remastered(bool on, bool restart = true);
  bool bgm_remastered() const { return bgm_remastered_; }
  // set: "2021" / "1999"
  void set_portrait_set(const std::string& set) {
    portrait_set_ = set;
    dialogue_.set_portrait_set(set);
    for (auto& window : extra_win_)
      if (window.box) window.box->set_portrait_set(set);
    for (auto& window : mod_ui_win_)
      if (window.box) window.box->set_portrait_set(set);
  }
  void set_debug(const FieldDebug& debug) { debug_ = debug; }
  // Seeds every field RNG (NPC idling, the room's effect emitters / sequences). 0 keeps the built-in constants.
  void set_seed(u32 seed);

  // ---- game state -------------------------------------------------------------------------------------------------------
  // The in-memory state (party, roster, stats / HP, inventory, gold, key items, flags) is the single source of truth: this world
  // reads and writes it, it never keeps its own copy. Defaults to a private fresh state until the host passes the shared one.
  void set_game_state(ui::GameState* gs);
  ui::GameState& game_state() { return *gs_; }
  // Typed character names (UTF-32) for the dialogue name placeholders; the map must outlive the world.
  void set_custom_names(const std::map<int, std::u32string>* names);
  // Where a script-given custom name goes (FE 7E); the host stores it with the typed names.
  void set_name_store(std::function<void(int, std::u32string)> store) { name_store_ = std::move(store); }
  // Decodes a game-font name record (save::SaveChar::name) to text, for the save header's preview name.
  void set_record_decoder(std::function<std::u32string(ByteSpan)> decode) { record_decoder_ = std::move(decode); }
  void install_name_hooks();
  // Writes the world into the state before a save: global script variables 0x000..0x3FF into the head block, the room id, the
  // leader's position, the slot entities and scroll (0x300..0x332) and the party ids.
  void capture_state();
  // Continue: copies the saved variables back into the VM. Call before load_room() (room-local variables stay zero); the entry
  // variables the room load sets (ROOM_PARAM, MAP_ID) win over the saved ones.
  void restore_vars();
  // The Dopplegang pool: 16 u16 = global variables 0x3E0..0x3FE (battle script vars 0x60..0x7F).
  std::array<u16, 16> dopple_mask() const;
  // Sets the VM variables and the head block together (a battle's end).
  void set_dopple_mask(const std::array<u16, 16>& mask);
  // Global variables 0x3D0..0x3DE (battle script vars 0x00..0x0E: Pip's colour points at 0x3D4..0x3DE); set the same way.
  std::array<u16, 8> battle_saved_vars() const;
  void set_battle_saved_vars(const std::array<u16, 8>& vars);
  // Resets the transient world (variables, queued requests) for a new game; keeps the state object.
  void reset_for_new_game();
  // The field's tick count and the status block's generator as a fresh start has them (party idling is seeded from the tick count),
  // so a run restarted in the same process plays exactly as it did from boot.
  void reset_clock() {
    tick_count_ = 0;
    fstat_ = {};
  }
  // The script reset the game to its boot state (FE 2F) since the last call: true once.
  bool take_game_reset() {
    const bool reset = game_reset_;
    game_reset_ = false;
    return reset;
  }
  // ---- discs: the file index in use. The disc is data-driven: FE 65 and the DiscCheck at every
  // map transition set it from variable 0x42 (= disc - 1); a loaded save takes it from its variable 0x42 too.
  int disc() const { return disc_; }
  // Every change of the disc goes through here and calls the host's disc hook (the data source follows the disc in the drive).
  void set_disc(int disc);
  void set_on_disc_change(std::function<void(int)> cb) { on_disc_change_ = std::move(cb); }
  // The rooms mods add and each mod's ids for them (game/mod_rooms.h; owned by the caller, null = none). A listed room with no .bin is
  // logged. Mod rooms run under their internal ids (map_id(), the dialogue text, jumps); scripts see their owner's ids.
  void set_mod_rooms(const ModRooms* rooms);
  // The variables mods add and each mod's handles for them (game/mod_vars.h; owned by the caller, null = none): the VM gets one slot per
  // name, a script's handle resolves in the [Variables] of the mod that owns the running room, and a save keeps the values by name.
  void set_mod_vars(const ModVars* vars);
  const ModVars* mod_vars() const { return mod_vars_; }
  // A room id from the running room's script -> the engine's id (a mod room's internal id; unchanged when the owner lists none).
  int script_room(int id) const;
  // The engine's id -> the id the running room's script uses for it (ModRooms::to_script).
  int script_room_id(int id) const;
  // A script item id from data::kScriptElementBase -> the element it names: the element ids of a mod's script are its own (the
  // [Elements] of the mod that owns the running room, data::TableRows::element_for); nothing when it names none.
  std::optional<int> script_element(int item_id) const;
  // A script item id from data::kScriptItemBase (below kScriptElementBase) -> the item it names, by the mod's own item ids ([Items] of
  // the running room's owner); nothing when it names none.
  std::optional<int> script_item(int item_id) const;
  // A script item id that names gear or a material (below 0x200 as it is, or script_item) -> the item; nothing for any other id.
  std::optional<int> script_gear(int item_id) const;
  // A script item id 0x400 + n -> key item n: the game's 1..63 as they are, past 64 by the mod's own key item ids ([KeyItems] of the
  // running room's owner); nothing for any other id. script_key_item_id is the reverse (the id a script of the room knows; 0 = none).
  std::optional<int> script_key_item(int item_id) const;
  int script_key_item_id(int key_item) const;
  // script_character / script_character_id (script::FieldHost) for the const paths (text widths).
  int character_of_script(int id) const;
  int script_id_of_character(int id) const;
  // A text's character id (a name code, {playwork(n)}, a speaker): in a room a mod owns the owner's own ids (character_of_script), in
  // the game's rooms the id itself, as the game reads it.
  int text_character(int id) const;
  // A shop row a script names (FE 5E element shop, FE 68 blacksmith, FE 67 trading post; the row in variable 0x4A) -> the row it means:
  // a mod's own shop ids ([ElementShops] / [Smiths] / [TradingPosts] of the running room's owner); nothing when it names none.
  std::optional<int> script_shop(script::MenuKind kind, int row) const;
  const ModRooms* mod_rooms() const { return mod_rooms_; }
  // The stem of the current room when it is a mod room, "" otherwise (saved by name: mod room ids are each mod's own).
  std::string mod_room() const { return mod_rooms_ ? mod_rooms_->stem(map_id_) : std::string(); }
  // Room file stem of a script room id on the current disc; "" when that disc's record is not a map file; the lang.dat table
  // only when the index has no record for the id.
  std::string room_stem_for_id(int room_id) const;
  // A debug start or warp into a room only the other disc's index names switches to that disc (and variable 0x42 with it).
  void select_disc_for_room(std::string_view stem);
  // The room id and entrance of the loaded room's MAP_JUMP_DC with literal operands, in code reachable from its scripts: the title
  // room's New Game jump (#22 #0 as shipped; a mod's opening.bin can name another room). False when there is none, or several disagree.
  bool script_map_jump(int& room_id, int& param) const;
  const DiscIndex& disc_index() const { return discs_; }
  // The save gate of the main menu (FE 72 save points and the menu key): variable 0x3C == 1.
  bool can_save() const { return vm_.var(0x3C) == 1; }
  // FE 18 / FE 7F set global flag bit 12: the main menu does not open from the pad (opening, ending, gal_b06i's bed scene...).
  // Not while the pad lock or the wait after a menu screen runs.
  bool menu_key_allowed() const { return !(vm_.global_flags() & (1u << 12)) && input_.lock == 0 && input_.menu_wait == 0; }
  // A menu screen (main menu, shop, name entry, party screen: 4 field frames, then the menu button waits 24 ticks) or the key-item
  // list (8 field frames) has closed: the field reads the pad as released for that many field frames (2 ticks each).
  void lock_input(int field_frames, int menu_wait_ticks = 0) {
    input_.lock = field_frames * 2;
    input_.menu_wait = menu_wait_ticks;
  }
  bool input_locked() const { return input_.lock > 0; }
  // The pad lock or the menu-button wait is still running.
  bool input_settling() const { return input_.lock > 0 || input_.menu_wait > 0; }

  // ---- scripted menus / shops / movies handed to the host (App::advance) -----------------------------------------------------------
  struct MenuRequest {
    script::MenuKind kind = script::MenuKind::MainMenu;
    int arg = 0;
    // A Tele-Porter's party screen where the room does not allow it (party swap's TelePorterAnywhere): the members the room's scripts
    // count on stay (script::unchecked_characters).
    bool hold_room_members = false;
  };
  bool menu_pending() const { return menu_state_ == MenuState::Requested; }
  MenuRequest take_menu() {
    menu_state_ = MenuState::Open;
    return menu_req_;
  }
  // The host closed the menu / shop / save screen: the blocked script resumes; var 0x4C = result (1 = saved).
  void menu_closed(int result = 0);
  // ---- Grand Slam (FE 75 opens the monster picker, the FE 61 after it waits for it; ui::MonsterPicker) -------------------------------------
  // The session's round table (3 list positions per round, 0xFF = none) and the pool slots of the last picks (the party of a
  // monster-party battle, -1 = none).
  std::array<u8, 9>& grand_slam_table() { return grand_slam_table_; }
  const std::array<int, 3>& monster_party() const { return monster_party_; }
  void set_monster_party(const std::array<int, 3>& picks) { monster_party_ = picks; }
  // While the picker is up the room shows only background group 1 (the picker's frames; group 0 hidden) at scroll (0, 0); closing
  // shows group 0 again, hides group 1 and restores the scroll.
  void set_picker_backdrop(bool on);
  // The room's background layers alone (the picker's backdrop), between SpriteBatch begin() and end().
  void draw_room(render::SpriteBatch& sprites, float vw, float vh);
  struct MovieRequest {
    int index = 0;
    // The last frame fades out over the resumed field (flag 8); otherwise it is held opaque for a few frames.
    bool fade = false;
    // movie.dat member base name ("" = nothing to play)
    std::string name;
  };
  // Host tap on the named-object ops (9B 9C B6 E7 D3 D7): called first; true = handled by the host (the title scene's global title.prd
  // sequences "tit0".."tit3" that the room has no .prd entry for).
  // Host hook: a key item (1..64) was newly obtained through give_item.
  void set_on_key_item(std::function<void(int)> cb) { on_key_item_ = std::move(cb); }
  // Host hook: a dialogue window shows face `id` (a dialogue face id) as its portrait.
  void set_on_face(std::function<void(int)> cb) { on_face_ = std::move(cb); }
  // Host hooks for achievements: a script gave item `id` (give_item) / set a variable bit.
  void set_on_item_given(std::function<void(int)> cb) { on_item_given_ = std::move(cb); }
  void set_on_var_bit_set(std::function<void(u32)> cb) { on_var_bit_set_ = std::move(cb); }
  // Host hooks for the randomizer: the room's script code after it is read, before INIT runs (`room` = the stem); the fresh game FE 3F
  // has just built (not a New Game+).
  void set_script_patch(std::function<void(std::string_view room, Bytes& code)> cb) { script_patch_ = std::move(cb); }
  void set_on_new_game(std::function<void(save::SaveSlot&)> cb) { on_new_game_ = std::move(cb); }
  // Field key-item list. Tele-Porter (1), Relief Charm (61) and Smith Spirit (63) are usable only
  // while script vars 0x46 and 0x3C are both 1 (the Tele-Porter always with set_tele_porter_anywhere); every other owned item always is.
  bool key_item_usable(int item) const;
  // Party swap's TelePorterAnywhere: the Tele-Porter is usable wherever the key-item list opens.
  void set_tele_porter_anywhere(bool on) { tele_porter_anywhere_ = on; }
  // With it: a global variable (byte offset below 0x400) as it was when the running room loaded, before its INIT.
  int entry_var(int var) const {
    const size_t at = static_cast<size_t>(var) / 2;
    return var >= 0 && at < entry_vars_.size() ? entry_vars_[at] : 0;
  }
  // A key item chosen in the list: var 0x2A USED_KEY_ITEM = 0x400 + n (a mod's key item: its script id, script_key_item_id); Tele-Porter -> party screen (as FE 5B), Smith Spirit -> smith
  // (as FE 68 with shop var 0x4A), any other item is shown to the entities in talk range (ON slot 4 of those that accept an item).
  void use_key_item(int item);
  // A disabled item confirmed in the list: var 0x2A = 0x400 + n all the same; the list stays open and nothing is shown or opened.
  void refuse_key_item(int item);
  void set_effect_tap(std::function<bool(script::NamedOp, std::string_view)> tap) { effect_tap_ = std::move(tap); }
  bool movie_pending() const { return movie_state_ == MovieState::Requested; }
  // The host starts the requested movie: the room sequence named after it ("mo1" / "mo2" by the disc, then 'a' + the movie number:
  // controller rumble timed to the movie) starts with it and is stopped when it ends; movie_tick runs the room's sequences one 60 Hz
  // tick while the movie plays.
  MovieRequest take_movie();
  void movie_tick();
  void movie_finished();
  bool movie_active() const { return movie_state_ != MovieState::None; }

  // ---- room effects (.prd emitters / sequences) -------------------------------------------------
  // [3D pass, after draw_actors] depth-tested particle quads of the room's emitters. Draws nothing for rooms without any.
  void draw_effects(const render::Frame& frame, float vw, float vh, float alpha);
  size_t effect_quads() const { return last_quads_; }
  // false = simulate the emitters but never upload / draw them (sweeps)
  void set_effects_gpu(bool on) { effects_gpu_ = on; }
  // The shared state was edited behind the world's back (menu, shop): re-read the party and rebind the party entities.
  void state_edited() {
    sync_party();
    refresh_party_models();
  }
  const effects::EmitterSystem* emitters() const { return emitters_.get(); }

  void update(const platform::Input& in, int ticks);
  void draw_background(render::SpriteBatch& sprites, float vw, float vh, float alpha);
  // [after draw_actors + draw_effects] the semi-transparent layers filed nearer than at least one actor (the Hydra Marshes water layer,
  // a curtain an actor walks behind): they blend over the models and effects behind them, as in the PS1's ordering table. Draws nothing in rooms without such a layer.
  void draw_background_late(render::SpriteBatch& sprites, float vw, float vh, float alpha);
  // `wet`: WetOnly = only the submerged faces of actors standing in water (draw BEFORE draw_background), DryOnly = everything else
  // (after it); MeshPipeline::DrawParams::WetFaces.
  void draw_actors(render::MeshPipeline& meshes, const render::Frame& frame, float alpha,
                   render::MeshPipeline::DrawParams::WetFaces wet = render::MeshPipeline::DrawParams::WetFaces::DryOnly);
  // `windows` = false leaves the status icons and the dialogue / extra windows to draw_windows() (the PS1-resolution pass, [Video] Ps1ResUi).
  void draw_overlay(render::SpriteBatch& sprites, float vw, float vh, float alpha, bool windows = true);
  // The mod UI of the room's scripts (script::ModUi): its rects, lines and cursor, drawn by draw_windows under the dialogue windows (its
  // text elements are message windows, sync_mod_ui_windows).
  void draw_mod_ui(render::SpriteBatch& sprites, float vw, float vh, const render::CanvasFit* fit);
  // Party status icons + the dialogue and extra windows. `ps1` = into the PS1-resolution target (vw x vh = (320 + 2e) x 240 pixels, 1 layer
  // column = 1 pixel, canvas unit = 1/4 pixel); otherwise the window's letterbox / render::canvas_fit.
  void draw_windows(render::SpriteBatch& sprites, float vw, float vh, bool ps1 = false);
  // Ps1ResUi: after the window pass - transition veil, room fade, captured frame (draw_overlay(windows = false) leaves them out).
  void draw_overlay_tail(render::SpriteBatch& sprites, float vw, float vh, float alpha);
  void draw_veil_transition(render::SpriteBatch& sprites, float vw, float vh);
  void draw_veil_fade(render::SpriteBatch& sprites, float vw, float vh, float alpha);
  // A shown mod UI (its rects, lines and text windows) also needs the overlay pass.
  bool overlay_needed() const { return any_window_open() || vm_.mod_ui().shown || fade_ > 0.001f || tint_active() || capture_shown() || seq_dim_shown() || drawn_prev_shown() || handoff_.in_intro_or_hold() ||
                                       status_icons_shown() || (view_.layer_mask() & sprite_groups()) != 0; }

  // ---- 8F / 90 screen ripple (render/render_target.h build_screen_warp) ---------------------------------------------
  // On while the ripple is set; `ot` = the grid's ordering-table index (>= 7): content filed deeper (slot > ot) is warped, the rest is
  // drawn over the warped picture.
  struct WaveView {
    bool on = false;
    int ot = 7;
    render::ScreenWarpParams warp;
  };
  // `alpha` = the draw fraction between the last two ticks: the ramped values and the phases are blended from the previous tick's.
  WaveView wave_view(float alpha) const;
  // ---- damage-floor blur: for 8 frames after a hit the host blends the previous
  // picture over the new one at 50 %, shifted by (tx, ty) PS1 px and scaled about the picture centre.
  struct JoltView {
    bool on = false;
    float tx = 0, ty = 0, scale = 1;
    // 7 .. 0: changes once per game tick (the PS1 displays a new picture then)
    int n = -1;
    // the sequence post pass (3E / 40): the CURRENT picture, blended by `mode` with colour `rgb`
    bool post = false;
    // post: ABR 0 average, 1 add, 2 subtract, 3 add / 4
    int mode = 0;
    std::array<int, 3> rgb{0x80, 0x80, 0x80};
    // FE 14 frame echo (post, ABR 0): the previous output scaled per axis by FE 12 (4096 = 1.0), turned by the FE 13 angles and
    // projected about the field's projection centre (frame_echo_point); `scale` / `tx` / `ty` are unused then.
    bool echo = false;
    std::array<int, 3> echo_scale{0x1000, 0x1000, 0x1000};
    std::array<int, 3> echo_rot{0, 0, 0};
  };
  JoltView jolt_view(float alpha) const;
  // Where the frame echo puts the previous output's point (x, y), in buffer pixels from the projection centre: the point at depth 512
  // under the field's projection distance 512, scaled by echo_scale and turned by RotMatrix(echo_rot) (Rx * Ry * Rz). `share` (0..1]
  // is the part of one pass drawn (the half tick of a 30 Hz field: scale^share, angles * share).
  static void frame_echo_point(const JoltView& view, float share, float& x, float& y);
  // Dialogue portrait side (window flags bit 12): window flag 0x800 forces the right, 0x1000 the left; otherwise the portrait is on
  // the right when (script heading + portrait yaw + model yaw) & 0xFFF lies in 0x401..0xC00, else on the left.
  static bool portrait_on_left(int heading, int portrait_yaw, int model_yaw, u32 window_flags);
  // What the message window widths read: the executable's name / item / grammar-form strings, the build's pen advance and font, and
  // the dialogue's name tables (init does this).
  void load_text_metrics(const vfs::Vfs& files);
  // Width in PS1 pixels of a room message's text area (place_dialogue_window), `speaker` the entity that speaks.
  int ps1_message_width(std::span<const u8> bytes, int speaker);
  // The ordering-table slab every field drawer honours (layers, shadows, actor faces, effect quads): only content with lo < slot <= hi is
  // drawn. The host draws the deep part (ot, inf], warps it, then the near part (-inf, ot]. Reset to everything after use.
  void set_draw_slab(float lo, float hi);
  // [Enhancements] Lighting: actors cast their silhouette, as if lit from straight above.
  void set_cast_shadows(bool on) { cast_shadows_ = on; }
  // [Game] CameraRelative: the pad / arrow headings turn with the room camera (pad_heading) instead of the control yaw (op 63).
  void set_camera_relative(bool on) { camera_relative_ = on; }
  // [Game] AutoAdvance / AutoAdvanceDelay (percent): the modal message windows confirm themselves after their reading pause
  // (ui::DialogueBox::auto_advance_due) while no voice line plays and no button panel is open.
  void set_auto_advance(bool on, int delay_percent) {
    auto_advance_ = on;
    auto_advance_scale_ = static_cast<float>(delay_percent) / 100.0f;
  }
  // [Game] OpenCrossMenu: `hook` receives each room message whose framed window has closed (ui::DialogueDemo::on_logged), from the windows
  // opened after this call; empty = nothing is gathered.
  void set_dialogue_log(std::function<void(save::DialogueEntry)> hook) { dialogue_log_ = std::move(hook); }
  // [Shaders] the character shaders: the shading of the field actors.
  void set_character_shading(render::CharacterShading shading) { character_shading_ = shading; }
  // HD models in fields: characters are drawn with their menu model, posed by their field model (game/menu_rig.h).
  void set_menu_models(bool on) { menu_models_ = on; }
  // Draws the frame's shadow tiles: before anything of the frame needs depth (ShadowPipeline::begin_tiles).
  void prepare_shadows(const render::Frame& frame, float alpha);
  // ---- FE 02 captured-frame transitions (kinds 1 / 3 / 4 additive fade of the old frame, 5 / 6 slide) ------
  // The host hands the next presented frame to FieldWorld when capture_wanted() (GpuContext::request_capture), and draws the overlay as usual.
  bool capture_wanted() const { return capture_.want; }
  // Tile groups the room shows as screen-fixed sprites instead of tiles in HD art (import::room_group_sprites; 0 in classic art): the
  // host hides them in the room view (RoomView::set_hidden_groups); the window pass draws the sprites of the visible ones.
  u32 sprite_groups() const;
  void set_captured_frame(std::vector<u8>&& rgba, u32 w, u32 h);
  // FE 70 as the A3 / C9 battle handlers copy it: the entity whose attach point 9 (waist) the
  // encounter effect 'enct' (effect/particle.prd > nested pack 'fenc') is placed on (emitter op 0x39 selector 12, effects_actor_basis);
  // the leader when unset.
  int battle_intro_anchor() const { return handoff_.battle_anchor >= 0 ? handoff_.battle_anchor : player_entity(); }

  // ---- introspection (debug UI) ---------------------------------------------------------------------------------
  const script::FieldVM& vm() const { return vm_; }
  script::FieldVM& vm() { return vm_; }
  size_t entity_count() const { return ents_.size(); }
  const Ent& ent(size_t i) const { return ents_[i]; }
  int player_entity() const;
  u64 tick_count() const { return tick_count_; }
  // load_room() calls so far (routes: an art switch must not load the room)
  u64 room_loads() const { return room_loads_; }
  // in-place art swaps of a loaded room (set_art_mode)
  u64 art_swaps() const { return art_swaps_; }
  int room_id() const { return room_id_; }
  // script / save location id
  int map_id() const { return map_id_; }
  // ROOM_PARAM of the last load_room
  int entrance_param() const { return entrance_param_; }
  const RoomView& view() const { return view_; }
  RoomView& view() { return view_; }
  bool dialogue_is_open() const { return any_window_open(); }
  // Side of the face panel of the last window opened in slot 0: "left", "right", or "none" (no face, or a label).
  const char* dialogue_portrait_side() const { return dialogue_face_ < 0 || label_ ? "none" : portrait_left_ ? "left" : "right"; }
  // Message index of the last window opened (-1: none yet).
  int last_dialogue_message() const { return last_dialogue_msg_; }
  float fade_level() const { return fade_; }
  // RDE's HD card of this room entrance (import::room_cards, drawn by ui::WorldName): up from the room's load until a fade to black
  // over its dismiss length starts; nullptr when there is none or it was taken down.
  const import::RoomCard* room_card() const { return room_card_; }
  // No screen fade left: the picture shows, and the next A8 to black acts. At a controlled run's restart (App::control_restart), as at
  // boot. This and fade_in_from_black set the fade outright: the next frame draws it without a blend from the last tick's.
  void clear_screen_fade() {
    fade_ = fade_target_ = drawn_prev_.fade = 0.0f;
    fade_step_ = 1.0f;
    fade_hold_ = 0;
    fade_add_ = fade_black_ = false;
    fade_kind_ = 0;
  }
  // Field menu closed: the field comes back from black over `ticks`.
  void fade_in_from_black(int ticks) {
    fade_ = drawn_prev_.fade = 1.0f;
    fade_target_ = 0.0f;
    fade_step_ = 1.0f / static_cast<float>(ticks);
    fade_add_ = false;
    fade_black_ = false;
    fade_kind_ = 0;
  }
  const std::string& status() const { return status_; }
  // A room change whose target failed to load after the room before was cleared: no room is left to play in (reported once).
  bool take_room_lost() {
    const bool lost = room_lost_;
    room_lost_ = false;
    return lost;
  }
  bool camera_scripted() const { return camera_.cam.scripted; }
  int control_yaw() const { return control_yaw_; }
  const std::map<std::string, u64>& stub_hits() const { return stub_hits_; }
  int auto_target_entity() const { return auto_target_; }
  // controls are free (no dialogue, fade, transition or running action)
  bool idle() const { return controls_free(); }
  // The pad may ask for the main menu: as idle(), but the input lock does not refuse it while GF.19 is set (FE 81).
  bool menu_idle() const { return controls_free(true); }
  // GF.13 (FE 80) holds the key-item list: it opens hidden, the field keeps running, the menu stays refused, and it shows once
  // the bit clears.
  bool key_list_held() const { return (vm_.global_flags() & script::gflag::kKeyListHold) != 0; }
  // the pause screen may open over the field (message windows, choices and locked controls do not prevent it)
  bool pause_allowed() const;
  // RDE's fast / slow modes may change the field loop's speed: not on the title / ending maps 8 and 9, while variable 0x36 is set,
  // during a room load or room change, a movie, or the input locks that follow a room load, a menu screen or the key-item list.
  bool speed_allowed() const;
  // Fast / slow mode: the field ticks `factor` times as fast as real time and the message windows run on the real clock at `pace`.
  void set_text_clock(float factor, ui::TextPace pace) {
    text_seconds_per_tick_ = 1.0f / (60.0f * factor);
    text_pace_ = pace;
  }
  // route `assert choiceline`: the message line the hand is on in any open choice window (-1 none)
  int dialogue_choice_line() const {
    int line = dialogue_.is_open() ? dialogue_.picking_line() : -1;
    for (const auto& window : extra_win_)
      if (line < 0 && window.box && window.box->is_open()) line = window.box->picking_line();
    return line;
  }
  bool dialogue_choice_pending() const { return any_window_open() && choice_pending_; }
  // route `wait/assert text`: every open window, space-joined
  std::string dialogue_text() const {
    std::string text = dialogue_.is_open() ? dialogue_.text() : std::string();
    for (const auto& window : extra_win_)
      if (window.box && window.box->is_open()) text += (text.empty() ? "" : " ") + window.box->text();
    return text;
  }
  // route `snap`: the typewriter position of every open window (DialogueDemo::progress), -1 = closed
  std::vector<int> dialogue_progress() const {
    std::vector<int> progress{dialogue_.is_open() ? dialogue_.progress() : -1};
    for (const auto& window : extra_win_) progress.push_back(window.box && window.box->is_open() ? window.box->progress() : -1);
    return progress;
  }
  const std::vector<int>& party_chars() const { return party_chars_; }
  // Route hooks: a character's current HP (what 0), max HP (1) or status bits (2); -1 = no such character. The setter writes 0 / 2.
  int debug_char_stat(int char_id, int what) const;
  void debug_set_char_stat(int char_id, int what, int value);
  // The player-controlled entity's position (false without one).
  bool player_xz(float& x, float& z) const;
  // Highest count of ticks any non-party model entity stood off the walkable mesh in this room (sweep / route check); `ent` = which.
  int worst_npc_off_mesh(int& ent) const {
    int worst = 0;
    for (size_t i = 0; i < ents_.size(); ++i)
      if (ents_[i].pc_slot < 0 && ents_[i].off_mesh_ticks > worst) worst = ents_[i].off_mesh_ticks, ent = static_cast<int>(i);
    return worst;
  }
  bool entity_xz(int ent, float& x, float& z) const;
  // route hook; -1 = controlled entity
  int entity_facing(int ent) const;
  // route hook: the entity's head-turn angles, false = head not turning
  bool entity_head(int ent, int& ax, int& az) const;
  // route hook: (clip index << 12) | keyframe * 4 of the entity's actor, -1 = none
  int entity_clip(int ent, bool source = false) const;
  // route hook: model yaw in script space (= facing once the turn is done)
  int entity_yaw(int ent) const;
  // Control `state`: the entity's actor pose at the end of the last tick (Actor::pose_now); a default one when there is no such entity.
  Actor::PoseNow entity_pose(int ent) const;
  // Route planner (debug automation): waypoints over the walk mesh from (x0, z0) to (x1, z1), A* across triangle adjacency with
  // optional straight-line smoothing (off = plain triangle centroids, safer along walls); empty when either end is off the mesh or unreachable. Solid entities are not considered.
  std::vector<std::array<float, 2>> find_path(float x0, float z0, float x1, float z1, bool smooth = true) const;
  // Route `put beside`: the party on the walk mesh beside entity `ent` where it stands now, the leader facing it, so the action
  // button talks at once. dist = centre distance (0 = inside talk range, outside touch range). Spot written to (x, z); false =
  // no walkable spot around it (the party stays).
  bool put_party_beside(int ent, float dist, float& x, float& z);
  // The floor heights put_party_beside takes (Y down): the trigger pass's band target_y - target_height .. target_y + leader_height,
  // 2 units inside it on each side when it is wider than 4.
  struct FloorBand {
    float lo, hi;
  };
  static FloorBand beside_floor_band(float target_y, float target_height, float leader_height);
  // Rings put_party_beside searches round a circle entity when the middle of the talk band has no floor: 1 + one per 4 units of the
  // band (one ring with a given distance or a box), and the centre distance of ring `ring` >= 1 (base = the two radii), nearest first
  // from just outside the touch range.
  static int beside_rings(float dist, bool box);
  static float beside_ring_reach(float base, int ring);
  // Route `talk`: whether entity `ent` takes a talk now (the trigger pass's filter: active, not 0x400002, no no-action flag).
  bool takes_talk(int ent) const;
  // Route `talk`: an inactive entity made active and shown again (its inactive and hidden bits cleared); false when it was active.
  bool bring_in(int ent);
  // Route `put` / `put beside`: the camera on the moved leader as a room entry leaves it (the kept-scroll ease), the off-screen cull
  // redone. A player walks there with the camera following; a talk right after a jump locks the input, and the camera then holds
  // short of the leader: the talked-to entity stays off screen and its animation (a WAIT_ANIMATION on it) never ends. Not while a
  // script holds the camera.
  void settle_camera_on_player();
  // Controlled runs: the field scroll held at (x, y) layer pixels from now on (the camera's follow and script targets ignored) and the
  // off-screen cull redone for it at once, so a frame of the same tick shows that part of the room; unpin = the camera again.
  void debug_pin_scroll(int x, int y);
  void debug_unpin_scroll() { scroll_pinned_ = false; }
  // A controlled run's whole-room picture: entities off the camera's screen are drawn too (their off-screen flag is the sim's, for its
  // own scroll); set around the draw and the state reply only.
  void set_draw_offscreen(bool on) { draw_offscreen_ = on; }
  // A controlled run's picture without the actors and their shadows (Control `camera ... noactors`: effects alone); drawing only.
  void set_hide_actors(bool on) { hide_actors_ = on; }
  // [Debug] HoldScripts (a controlled run): the room's scripts stop after its INIT (no cutscene starts, actors stand), its effects and
  // background animation go on: an editor's picture of the room's effects.
  void set_hold_scripts(bool on) { hold_scripts_ = on; }
  // A controlled run: the room on show loaded again with unchanged art keeps its built art, room models and effects (RoomView::same_art).
  void set_keep_same_art(bool on) { view_.set_keep_same_art(on); }
  // Control `anim`: the entity's actor back on its automatic clip (stand, walk or run as it moves), no script animation in force.
  void clear_animation(int ent) {
    if (ent >= 0 && ent < static_cast<int>(ents_.size())) ents_[static_cast<size_t>(ent)].actor.clear_play();
  }
  // A controlled run's floor grid (Control `grid`), drawn with the effects (effects::add_grid_quads) only while the run draws through its
  // own camera (RoomView::set_camera_override). Drawing only.
  void set_debug_grid(std::optional<effects::FloorGrid> grid) { debug_grid_ = grid; }
  // Control `xform`: the named room effects drawn moved (effects::DrawXform); drawing only. False: no effects in this run.
  bool set_effect_xform(std::optional<effects::DrawXform> xform) {
    if (!emitters_) return false;
    emitters_->set_draw_xform(std::move(xform));
    return true;
  }
  // Control `fxsprites`: the room effects' sprite quads as they stand, projected through `view` (an editor's own camera), in draw order
  // (EmitterSystem::collect_quads at the tick, sort_draw_order); nothing is drawn. False: no effects in this run.
  bool collect_effect_quads(const effects::ViewParams& view, std::vector<effects::DrawQuad>& out) const {
    if (!emitters_ || !particles_ok_) return false;
    emitters_->collect_quads(view, 1.0f, out);
    effects::sort_draw_order(out);
    return true;
  }
  // Control `fxsprites`: the faces of the room effects' meshes (sprite type 14 of the room's effect .prd, RoomMeshes) as they stand,
  // projected through `view` to the layer point (no letterbox), each corner with its view depth; a dragged effect's through its moved
  // view, as draw_effects does. The textures: room_meshes().texture_rgba(RoomMeshTri::tex).
  void collect_effect_meshes(const effects::ViewParams& view, std::vector<effects::RoomMeshTri>& out) const;
  const effects::RoomMeshes& room_meshes() const { return room_meshes_; }
  // Control `replay`: each named room effect played again from its start (EmitterSystem::replay), the room going on. The number replayed.
  int replay_effects(const std::vector<std::string>& names) { return emitters_ ? emitters_->replay(names) : 0; }
  // Sweep check: problems of the room's background layer ops ("" = fine). Every literal group of a BG_LAYER_ON / OFF (80 / 81) / C2
  // reachable from the entity scripts must be a tile group of the room, and after INIT at least one group image must be visible.
  std::string layer_report(std::string* notes = nullptr) const;
  // one line per entity: position, model, flags, trigger size (route "dump")
  std::string dump_entities() const;
  // Route `remote`: parties placed as if the network had sent them, shown with set_remote_parties' list (the network's entry wins a
  // shared pid); remote_drawn() = how many remote parties the last tick picked to draw.
  std::vector<net::RemoteParty>& route_remote_parties() { return route_remote_; }
  int remote_drawn() const;

  // ---- battle handoff (A3 / C9) ---------------------------------------------------------------------------------------
  // The script op calls request_battle(); the field plays the encounter sequence 'enct' (105 ticks, the field keeps running with the
  // input locked) and battle_ready() turns true when its task has ended. The host (app/app_battle.cpp) runs the BattleView for
  // take_battle() (the battle starts from white) and reports the outcome with end_battle(); the field fades in from black over 0x30
  // ticks and the blocked script resumes with BATTLE_RESULT (var 0x32: 0 victory, 1 party wiped, 2 fled) set.
  using BattleRequest = BattleHandoff::BattleRequest;
  bool battle_ready() const { return handoff_.ready(); }
  // A room change is asked for or under way (5A and the like, until the next room has loaded).
  bool room_change_pending() const { return jump_.active || trans_ != Trans::None; }
  // The host loads the battle behind the swirl / the frozen hold: battle_requested() from request_battle() on (font prefetch),
  // battle_loading() while the hold runs (BattleView::load_step each frame), peek_battle() reads the request without taking it.
  bool battle_requested() const { return handoff_.requested(); }
  bool battle_loading() const { return handoff_.loading(); }
  BattleRequest peek_battle() const { return handoff_.battle_req; }
  // the tick before the white: the host keeps the previous output as the hold's picture
  bool transition_prefreeze() const;
  // btlinit's white clear is on screen (4 frames); the host feeds it into the 3E strips' feed-back
  bool transition_white() const;
  using TransitionStrips = BattleHandoff::TransitionStrips;
  TransitionStrips transition_strips() const;
  // `main`'s bracket clock now (the battle continues it from the take-over)
  int transition_main_clock() const;
  BattleRequest take_battle();
  // `fade_delay` ticks pass after the song is restored before the fade-in from black starts (the results screen's exit).
  void end_battle(int result_code, int fade_delay = 0);
  // The way back from a battle that leaves no trace (a versus battle): end_battle's music and fade-in, with BATTLE_RESULT and the last
  // result code as they were before it.
  void end_sandbox_battle();
  // The battle song of request flags `flags` ahead of the battle request (a versus battle's, once both players agreed), saving the field
  // song as request_battle does; the request then keeps it. cancel_battle_music restores the field song when no battle came.
  void start_battle_music(int flags);
  void cancel_battle_music();
  // BATTLE flag 4: model byte 0x3B on every party member but Poshul / Mojo
  void apply_battle_disguise();
  int battle_result() const { return vm_.var(script::var::kBattleResult); }

  // ---- script::FieldHost ----------------------------------------------------------------------------------------------
  bool system_ready() override;
  bool busy_clear() override;
  bool entry_window() override { return entry_window_ > 0; }
  bool window_open() override { return any_window_open(); }
  void end_of_tick(script::FieldVM& vm) override;
  int party_entity(int slot) override;
  int character_entity(int char_id) override;
  int party_slot_of_entity(int ent) override;
  void setup_pc(int ent, int char_id, int flags) override;
  void place_on_controlled(int ent) override;
  void place_followers() override;
  void setup_npc(int ent, int model) override;
  int load_model(int ent, int model) override;
  void set_model_source(int model, int kind, int id, int sub) override;
  bool monster_defeated(int ordinal) override;
  void set_monster_defeated(int ordinal) override;
  void update_entity(int ent) override;
  void set_position_xz(int ent, s32 x, s32 z, int param) override;
  void set_position_xyz(int ent, s32 x, s32 y, s32 z) override;
  script::Vec3 get_position(int ent) override;
  void set_facing(int ent, int angle) override;
  int get_facing(int ent) override;
  void turn_to_entity(int ent, int target) override;
  bool rotation_busy(int ent) override;
  void face_point(int ent, s32 x, s32 z) override;
  void set_animation(int ent, int anim) override;
  void play_animation(int ent, int anim) override;
  void set_walk_animation(int ent, int mode, int anim) override;
  bool animation_busy(int ent) override;
  void set_move_speed(int ent, int speed) override;
  void start_motion(int ent, const script::MotionRequest& req) override;
  bool motion_busy(int ent) override;
  bool motion_wait(int ent) override;
  bool near_and_facing(int ent, int target, int dist, int tolerance) override;
  bool region_test(int ent, int region, bool band) override;
  int entity_state(int ent) override;
  void head_op(script::HeadOp op, int ent, int other, s32 x, s32 y, s32 z, int rate) override;
  bool attach_point(int ent, int point, script::Vec3& out) override;
  void entity_effect(u16 key, int ent, std::span<const s32> args) override;
  void attach_entity(int ent, int target, int offset) override;
  void extra_animation(u16 key, bool start, int ent, int arg) override;
  bool extra_animation_busy() override;
  bool extra_pack_in_use(int ent) override;
  void camera_set_position(s32 x, s32 y, int frames) override;
  void camera_to_actor(int frames) override;
  void camera_follow(int ent, int frames) override;
  bool camera_wait(script::CameraWait kind, s32 x, s32 y) override;
  void camera_limits(s32 x0, s32 x1, s32 y0, s32 y1) override;
  void camera_auto_follow(bool on) override;
  std::pair<s32, s32> camera_position() override;
  void set_camera_origin(s32 x, s32 y) override;
  void set_camera_target(int ent) override;
  void set_controlled_entity(int ent) override;
  void shake(int x, int y, int ticks) override;
  void formation(u16 key, std::span<const s32> args) override;
  void walk_party_member(int slot, float x, float z, int final_facing = -1, int gate_slot = 0, bool to_floor = true);
  void party_v_spot(int slot, float lx, float lz, int heading, float& x, float& z) const;
  bool formation_done() override;
  bool follow_wait() override;
  void setup_dialog_window(int ent, std::span<const s32> v5) override;
  void set_dialog_face(int face) override;
  bool dialogue_open() override;
  // Control `trace`: each message window's state after a tick into the trace's notes when it changed (`w <tick> <win> page <n>` /
  // `typed <n>` (the page fully shown, waiting) / `close`); with open_dialogue's `d` line an editor knows when each page reads.
  void trace_windows();
  bool drop_culled_dialogue() override;
  bool dialogue_blocked() override;
  void open_dialogue(int speaker, int message, int flags) override;
  void dialogue_choice(int first, int last) override;
  void bg_layer(int layer, bool on) override;
  void set_layer_opacity(int layer, int r, int g, int b) override;
  bool bg_wave(int mode, int arg) override;
  void bg_wave_start(std::span<const s32> p8) override;
  void set_shadow_colors(std::span<const u8> rgbx16) override;
  void set_screen_rgb(int abr, int r, int g, int b, int frames) override;
  void set_underwater_rgb(int r, int g, int b) override;
  void fade(int mode, int arg) override;
  void draw_sync() override;
  void set_entity_rgb(int ent, int r, int g, int b) override;
  bool play_song(int song) override;
  bool play_song_ex(int song, int volume) override;
  // PLAY_SONG = 127, FE 78 = its own volume and the short fade-out
  bool play_song_at(int song, int volume, bool short_fade = false);
  bool song_changing() override;
  int music_wait(int ticks) override;
  bool music_hold(int op, u32 word) override;
  void play_sfx(int mode, int id, int volume, int pan, int extra) override;
  void sfx_volume(int slot, int frames, int volume) override;
  void sfx_pan(int slot, int frames, int pan) override;
  void fade_master_volume(int frames, int volume) override;
  void named_effect(script::NamedOp op, std::string_view name, int ent) override;
  void attach_effect_to_point(std::string_view name, int ent, int point) override;
  void play_movie(int index, int flags) override;
  bool movie_playing() override;
  void request_battle(int battle_id, int arg, int flags, bool scene_op) override;
  // The same with the engine's scene ids (the debug tools, routes): no mod's [Formations]. `story`: BattleRequest::story.
  void request_engine_battle(int battle_id, int arg, int flags, bool story = false);
  bool battle_active() override;
  // Cheats: No encounters
  bool skip_battle(int arg, bool c9, int ent) override;
  bool skip_model_swap(int ent) override;
  // the encounter sequence 'enct' runs before a battle (BattleState::Intro)
  bool battle_intro() const;
  void request_map_jump(int room, int param) override;
  void set_movie_jump(int room, int param) override;
  void request_menu(script::MenuKind kind, int arg) override;
  // The same with the engine's shop rows (routes): no mod's [ElementShops] / [Smiths].
  void request_engine_menu(script::MenuKind kind, int arg);
  bool menu_active() override;
  void field_reset() override;
  int script_character(int id) override;
  int script_character_id(int id) override;
  int party_member(int slot) override;
  bool in_party(int char_id) override;
  bool party_add(int char_id) override;
  void party_remove(int char_id) override;
  void party_override(bool enter, int key) override;
  void swap_leader(int char_id) override;
  void roster_add(int char_id) override;
  void roster_remove(int char_id) override;
  int reserve_member(int slot) override;
  void set_reserve_member(int slot, int char_id) override;
  int item_count(int id) override;
  void give_item(int id) override;
  void var_bit_set(u32 bit_ref) override {
    if (on_var_bit_set_) on_var_bit_set_(bit_ref);
  }
  int mod_variable(u32 handle) override;
  void take_item(int id) override;
  s32 money() override;
  void set_money(s32 amount) override;
  int char_life(int char_id) override;
  void change_char_life(script::LifeOp op, int char_id, s32 value) override;
  int char_status(int char_id) override;
  void heal_group(int group) override;
  void change_status(int char_ref, int mask, bool set) override;
  void learn_limit(int level, int char_id, int value) override;
  void set_limit_mode(int mode) override;
  int set_character_model(int char_ref, int value) override;
  bool model_swap_busy() override;
  bool model_swap_pending() override;
  void model_swap_commit() override;
  int character_model_byte(int char_id) override;
  void refresh_party_models() override;
  void table_op(u16 key, int arg, int index) override;
  u16 keys_held() override;
  u16 key_latch() override;
  void clear_key_latch() override;
  void button_panel() override;
  bool predicate(script::Predicate op, int arg) override;
  s32 query(script::Query which) override;
  void set_global(script::Global which, s32 value) override;
  void opaque_op(u16 key, std::span<const u8> operands) override;

 private:
  enum class MenuState { None, Requested, Open };
  enum class MovieState { None, Requested, Playing };
  enum class Trans { None, Out, In };
  using BattleState = BattleHandoff::BattleState;

  struct PendingJump {
    bool active = false;
    int room = 0, param = 0;
    // The screen is already off (a movie ended): the room switches with no fade-out.
    bool cut = false;
  };

  // ---- room / model plumbing
  // keep_art: the same room's art stays (an editor's reload, RoomView::same_art): its room models and effect meshes are not dropped.
  void clear_room(bool keep_art = false);
  // Room model `index` as 0F / D1 name it: the source FE D0 gave the number, else the room's own model.
  std::shared_ptr<ModelHandle> room_model(int index);
  std::shared_ptr<ModelHandle> own_room_model(int index);
  // FE D0's other rooms' models and battle models, by source_key (empty: no such model): kept across rooms like the characters'.
  std::string source_key(const ModelSource& source) const;
  std::shared_ptr<ModelHandle> sourced_model(const std::string& key);
  void prefetch_sourced_model(const std::string& key);
  // set_art_mode on a loaded room: art from the other file set, simulation state untouched
  void swap_art();
  // Whether rooms draw their chip2 background: in HD art, and in any art mode an active mod gives chip2 files in (only a mod's chip2 is
  // read outside HD art, RoomView::read_chip2).
  bool chip2_layers() const;
  std::shared_ptr<ModelHandle> character_model(int char_id);
  // The field model of a character mods add by name when its mod ships one (fieldobj/player/<name>/<name>.obj) and the character is in
  // its own body (its model byte is its record's); else null (the model byte's model applies).
  std::shared_ptr<ModelHandle> named_character_model(int char_id);
  // The CPU half of character_model (files, import, texture mods, bled uploads) for a model byte not loaded yet, on a worker: a party
  // member shown in another body (Viper Manor's uniforms) gets its own model ready for the script that switches it back.
  void prefetch_character_model(int model_byte);
  void drop_character_prefetches();
  void bind_party_entity(int slot);
  void rebind_party();
  void place_party_spawn(int slot);
  // Select in the field / on the world map: the party order rotates one place (the entities stay where they are).
  void rotate_party();

  // ---- simulation
  void sim_tick();
  // turn rates and the scripted-turn state of every entity
  void step_turn_rates();
  void step_wander();
  void step_motions();
  void step_player();
  void step_followers();
  // walk speed of a pad-controlled or party-following entity: its script speed or the default
  int party_speed(int ent) const;
  // follow rule 1 (dL < 80) for party slot 1 / 2: one step toward the point 128 units from the leader (free step while it lands on the
  // mesh, else the probe / slide step, else stand)
  // ent_override: a non-party entity running op 0A
  void follower_back_off(int slot, int ent_override = -1);
  void step_triggers();
  void step_visuals();
  // the off-screen test of every model entity
  void step_cull();
  void step_camera();
  // water ripples (library emitter mz01) under actors standing in deep water
  void step_wakes();
  // per-actor shadow strength
  void step_shadows();
  // The actor casts a floor shadow at all.
  bool casts_shadow(size_t index) const;
  void step_fade();
  // Every field entry fades in from black after INIT, whatever INIT's own A8 asked for: kind 2 over 0x20 ticks from white, else
  // over 0x30 from black (a captured kind then sets its own length).
  void begin_entry_fade(int kind);
  void step_transition();
  void update_input_lock();
  // A script gave the scroll another entity to follow (5F): the camera follows it before any scripted target.
  bool camera_override() const;
  // the 5F entity while camera_override(), else the controlled entity
  int camera_entity() const;
  bool controls_free(bool menu_request = false) const;
  int pad_heading(bool& run) const;
  bool blocked_by_solids(int player, float x, float z, float old_x, float old_z);
  // a solid non-party actor whose current spot touches the controlled entity: a velocity step ending there is taken back
  bool touches_leader(int i) const;
  bool push_target_inside_box(int crate, float vx, float vz) const;
  // the wall-collision step as a probe
  bool push_step_ok(Ent& ent_state, float dx, float dz);
  // the pushed actor takes its pending velocity
  void apply_push(Ent& ent_state);
  float ent_radius(int i) const;
  float ent_height(int i) const;
  bool ent_box(int i) const;
  bool in_box(int i, float px, float pz, float margin) const;
  bool ent_hidden(int i) const;
  // retail draw skip: only the hidden / off-screen flags (an inactive entity keeps the model drawn)
  bool ent_not_drawn(int i) const;
  // The entity's walk flags: the attr flags of its triangle, 0 for a free-height NPC.
  u32 walk_flags(int i) const;
  float ground_y(const Ent& ent_state) const;
  int bearing(float dx, float dz) const;
  void snap_camera_to_player(bool keep_scroll);
  void begin_jump(int room);
  // The .prd path RoomView::set_prd_path takes for a room on the current disc.
  std::string prd_path_for(std::string_view name);
  void finish_jump_failed(const std::string& why);
  // The movie behind DC ended: the recorded jump starts.
  void start_movie_jump();
  void stub(const char* what);
  bool tint_active() const;
  // True once a room light (type-17 emitter object) has lit a slot. The PS1 shades FE 64 actors from the slots whatever they hold; with all three
  // at intensity 0 that is black, which no shipped scene intends, so until a light exists the actor keeps its flat zone colour.
  bool lights_active() const { return lights_.slot[0].intensity > 0 || lights_.slot[1].intensity > 0 || lights_.slot[2].intensity > 0; }
  // `resumable` = false: the song takes no part in the music resume (the battle theme the encounter starts). The one-shot songs never do.
  void start_song(int song, int volume, double start_seconds = 0.0, bool resumable = true);
  // The field song after a battle (or a battle song that led to none): the room's last song where the battle cut it, or silence.
  void restore_field_song();
  u32 rand_u32() {
    rng_ ^= rng_ << 13;
    rng_ ^= rng_ >> 17;
    rng_ ^= rng_ << 5;
    return rng_;
  }
  void pick_auto_target();
  std::string describe_ent(int i) const;
  int map_id_for(std::string_view stem);
  void sync_flag_table();
  // The FE 4F slot entities' X / Z / facing into variables 0x300 + 6k, +2, +4 and the scroll into 0x330 / 0x332 (what FE 50 reads
  // back on a world-map Continue).
  void publish_slot_entities(script::FieldVM& vm);
  u32 flag_writes_seen_ = 0;
  // room stem -> script room id on the current disc, a mod room's internal id (lazy)
  std::map<std::string, int> stem_ids_;
  const ModRooms* mod_rooms_ = nullptr;
  // The same, also without mod rooms: which mod owns a room (its script's element ids are that mod's own).
  const ModRooms* room_owners_ = nullptr;
  const ModVars* mod_vars_ = nullptr;
  // The running room's owner: its [Variables] (handle -> slot; null = none), its name, and the handles it lacks that were logged.
  const std::map<int, int>* room_vars_ = nullptr;
  std::string room_vars_owner_;
  std::set<u32> unlisted_vars_;

  const vfs::Vfs* files_ = nullptr;
  render::GpuContext* ctx_ = nullptr;
  render::SpriteBatch* sprites_ = nullptr;
  render::MeshPipeline* meshes_ = nullptr;
  RoomView view_;
  ui::DialogueDemo dialogue_;
  float text_seconds_per_tick_ = 1.0f / 60.0f;
  ui::TextPace text_pace_;
  // The other message windows (the engine keeps 4, one per owning entity; see FieldWorld::open_dialogue), created on first use.
  struct ExtraWindow {
    std::unique_ptr<ui::DialogueDemo> box;
    int owner = -1;
    bool label = false;
    // op 62 flag 0x400 at open: a culled owner's E2 leaves it open
    bool kept = false;
    // placed under the speaker (auto placement below, or mode 1)
    bool below = false;
  };
  std::array<ExtraWindow, 3> extra_win_;
  // The mod UI's text elements (script::ModUi::kText): a message window each, created on first use, shown again when the element's revision
  // changes; `element` = the element id it shows (-1 free).
  struct ModUiWindow {
    std::unique_ptr<ui::DialogueDemo> box;
    int element = -1;
    u32 revision = 0;
  };
  std::array<ModUiWindow, 8> mod_ui_win_;
  bool mod_ui_full_logged_ = false;
  // The window whose skin the mod UI's skinned rects (script::ModUi::kSkin) draw, created on first use.
  std::unique_ptr<ui::DialogueDemo> mod_ui_skin_;
  ui::DialogueDemo* mod_ui_skin_box();
  // The mod UI's images (script::ModUi::kImage), by image number: hd/modui/<n>.png, loaded on first draw and kept until shutdown;
  // a missing or unreadable file is tried once (an empty `set`).
  struct ModUiImage {
    render::Texture tex;
    render::TexRef set;
  };
  std::map<int, ModUiImage> mod_ui_images_;
  render::Sampler mod_ui_sampler_;
  const ModUiImage& mod_ui_image(int number);
  void sync_mod_ui_windows();
  // RDE's button panel (FE D1) and its message window, laid out again when `panel_shown_` (the state it shows) changes.
  ButtonPanel panel_;
  std::unique_ptr<ui::DialogueDemo> panel_win_;
  int panel_shown_ = -1;
  void sync_panel_window();
  std::string portrait_set_ = "2021";
  // Button glyphs in the message windows: key caps after a key press, pad glyphs after a pad press.
  bool key_caps_ = false;
  ui::DialogueDemo* window_owned_by(int ent);
  void confirm_window(ui::DialogueDemo& box, int owner);
  bool any_window_open() const;
  bool modal_window_open() const;
  void close_windows();
  script::FieldVM vm_;
  import::Lang lang_ = import::Lang::En;
  bool initialised_ = false;

  std::vector<Ent> ents_;
  // by room model index (null = not loaded / failed)
  std::vector<std::shared_ptr<ModelHandle>> room_models_;
  std::vector<bool> room_model_tried_;
  // texture_registry::generation() when room_models_ were made: a reload that keeps the art keeps them only while it is the same.
  unsigned room_models_gen_ = 0;
  // build_effects keeps room_meshes_ (set by load_room when the art was kept).
  bool keep_room_meshes_ = false;
  bool draw_offscreen_ = false;
  bool hide_actors_ = false;
  bool hold_scripts_ = false;
  bool save_point_heal_ = false;
  bool save_point_touch_ = false;
  struct HealPop {
    int slot = 0, amount = 0, age = 0;
  };
  std::vector<HealPop> heal_pops_;
  std::vector<HealLabel> heal_labels_;
  void save_point_touched();
  void place_heal_labels(float alpha);
  void play_heal_sound();
  std::optional<effects::FloorGrid> debug_grid_;
  // The room's models built with the room (RoomView::take_prepared_models), taken by room_model on first use.
  std::vector<std::optional<PreparedRoomModel>> room_prepared_;
  // FE D0: room model index -> where its model comes from in this room
  std::map<int, ModelSource> model_sources_;
  // by character id, kept across rooms
  std::map<int, std::shared_ptr<ModelHandle>> char_models_;
  // named_character_model's, by the character's name (null: the mod ships none)
  std::map<std::string, std::shared_ptr<ModelHandle>> named_models_;
  // HD models in fields, by battle model (the model byte for a character) and field mesh (WornModel::field_mesh): the detailed
  // body (a character's menu model, an NPC's battle model) and how it follows a field model with skeleton `skeleton` (texture registry
  // generation `generation`). No body = drawn with the field model (no detailed body, or the skeletons do not match). all_uses: read
  // for a character's all-uses model file alone (the HD models in fields off).
  struct MenuBody {
    std::shared_ptr<ModelHandle> body;
    assets::Skeleton skeleton;
    unsigned generation = 0;
    bool all_uses = false;
    MenuRig rig;
  };
  std::map<std::pair<int, int>, MenuBody> menu_bodies_;
  bool menu_models_ = false;
  std::vector<render::Mat4> menu_palette_;
  // The battle model whose detailed body a model is drawn with (worn_body), -1 = none; by model, for the models that are not in
  // char_models_ (a room's own copy of a character, an NPC's own model, a model from elsewhere).
  // field_mesh: which of a story NPC's field meshes the model is (its game::npc_bodies entry; one battle model may stand for several, each
  // with its own height), -1 for a character's.
  struct WornModel {
    std::weak_ptr<ModelHandle> model;
    int body = -1;
    int field_mesh = -1;
  };
  std::map<const ModelHandle*, WornModel> worn_models_;
  // The field skeleton of every model byte up to the last menu model, in the art mode `field_skeletons_hd_` (read on first need).
  std::vector<std::optional<assets::Skeleton>> field_skeletons_;
  bool field_skeletons_hd_ = false;
  WornModel worn_body(const std::shared_ptr<ModelHandle>& model);
  // With HD models in fields, the menu body `actor` is drawn with (null = its own model): `palette` (the actor's) becomes the menu model's
  // and its size is folded into `model`.
  const MenuBody* dress(const Actor& actor, std::vector<render::Mat4>& palette, render::Mat4& model);
  struct PrefetchedCharacter {
    assets::ModelAsset asset;
    render::ModelUploads uploads;
    render::ModelTextures textures;
    unsigned generation = 0;
  };
  // by model byte: prefetch_character_model's workers, taken by character_model
  std::map<int, std::future<std::optional<PrefetchedCharacter>>> char_prefetch_;
  // by source_key: FE D0's models from other rooms and battle models, and their workers (prefetch_sourced_model)
  std::map<std::string, std::shared_ptr<ModelHandle>> sourced_models_;
  std::map<std::string, std::future<std::optional<PrefetchedCharacter>>> sourced_prefetch_;
  std::array<int, 3> party_ent_{-1, -1, -1};
  // character id per party slot (cache of gs_->party())
  std::vector<int> party_chars_{0};
  // used until the host passes the shared state
  ui::GameState own_state_;
  ui::GameState* gs_ = &own_state_;
  const std::map<int, std::u32string>* custom_names_ = nullptr;
  std::function<void(int, std::u32string)> name_store_;
  std::function<std::u32string(ByteSpan)> record_decoder_;
  // party_chars_ <- the state's party
  void sync_party();
  // state's party <- party_chars_
  void write_party();
  // FE 4C: the controlled entity when not the party leader (-1)
  int controlled_override_ = -1;
  // 5F: the entity the scroll follows (-1 = the controlled entity)
  int camera_target_ = -1;

  std::string status_;
  bool room_lost_ = false;
  // lang.dat room id (dialogue text); map_id_ below is the script / save id on the current disc
  int room_id_ = -1;
  int map_id_ = -1;
  DiscIndex discs_;
  int disc_ = 1;
  bool game_reset_ = false;
  int entrance_param_ = 0;
  bool in_init_ = false;
  u64 tick_count_ = 0;
  // ticks after a room load in which clip cross-fades are cut (INIT's first pose is not a visible move)
  u32 entry_cut_ = 0;
  // The room-entry window: 2 frames (4 ticks) after a room load or a battle return (the field restarts) in which nothing is culled
  // and every model that can turn takes its facing at once. The scripts run after step_cull has counted it down, so 3C / A9 wait
  // on the first 3 ticks and run on the 4th.
  u32 entry_window_ = 0;
  u64 room_loads_ = 0, art_swaps_ = 0;
  // art mode changed while a window was open: applied when the next window opens
  bool dialogue_mode_pending_ = false;

  // input snapshot
  FieldInput input_;
  // a used key item waits for the next trigger pass
  bool key_item_shown_ = false;
  bool tele_porter_anywhere_ = false;
  // entry_var: the globals at room load (only with tele_porter_anywhere_).
  std::vector<s32> entry_vars_;

  // player / control
  int control_yaw_ = 0;
  int portrait_yaw_ = 0;
  // FE 21 SETUP_SHAKE: amplitudes in 16.16 screen pixels ramp to the target over ticks + 1 steps; each
  // tick the scroll gets a uniform random offset in [-a/2, a/2].
  struct Shake {
    s32 ax = 0, ay = 0, dx = 0, dy = 0;
    int tx = 0, ty = 0, frames = 0;
    u32 rng = 0x2545F491u;
  } shake_;
  int shake_offset(s32 amp);
  // Sequence op 2E: the display offset of one frame for the integer amplitude `amp`, in [amp / 2, amp).
  int display_shake_offset(int amp);
  // op BE in progress: follow rule 1 is skipped
  bool follow_hold_ = false;
  // counts down from 0xF0 while the hold is set
  int follow_hold_ticks_ = 0;
  // Follower trails (2 rings x 0x80 entries). Ring 0 = leader, ring 1 = first follower; one entry is
  // appended per tick in which that member actually moves.
  // An entry keeps the position, the tile and its flags, and the facing and the walk / run clip of the member it records.
  struct TrailEntry {
    float x = 0, y = 0, z = 0;
    int tri = -1;
    u32 flags = 0;
    int facing = 0;
    bool walking = false, running = false;
  };
  struct Trail {
    std::array<TrailEntry, 0x80> entries{};
    // next write slot
    int head = 0;
  };
  std::array<Trail, 2> trails_;
  // The leader as it stood when the tick began, before the pad move: the scripts (and with them the follow rules) run before
  // the mover, so ring 0 records this spot and the followers measure their distances to it.
  TrailEntry lead_start_;
  int lead_start_facing_ = 0;
  bool lead_start_valid_ = false;
  bool lead_start_pushed_ = false;
  // the leader stood on a push tile when the follow rules last ran: the terrain push moved him on from there
  bool lead_carried_ = false;
  // The run speed cheat: the leader between its two pad steps of the tick.
  TrailEntry lead_middle_;
  int lead_middle_facing_ = 0;
  // where the last pad step left the leader (not a scripted move)
  TrailEntry lead_pad_end_;
  TrailEntry trail_entry_of(const Actor& actor, bool walking = false, bool running = false) const;
  void trail_fill(int ring, const TrailEntry& entry);
  void trail_push(int ring, const TrailEntry& entry);
  void reset_trails();

  FieldCamera camera_;

  // screen
  render::Texture white_;
  render::Sampler white_sampler_;
  render::TexRef white_set_;
  // black coverage 0..1
  float fade_ = 0;
  float fade_target_ = 0;
  // per tick
  float fade_step_ = 1;
  // ticks the fade holds before it moves
  int fade_hold_ = 0;
  // fade_ is the slot-0 screen fade (room changes, A8, menu returns): subtractive toward black (ABR 2, B - F), or additive toward
  // white (ABR 1, B + F) for a kind 2 room change.
  bool fade_add_ = false;
  // The last slot-0 fade went to black (a room exit, A8 mode 1); a fade-in clears it. A8 only acts when it flips this.
  bool fade_black_ = false;
  const import::RoomCard* room_card_ = nullptr;
  // Effect-sequence screen colour (sequence ops 2B / 2C):
  // a full-screen flat quad of colour `cur`, mode m (0 opaque, else ABR m - 1), linear from the start
  // colour to the target over the given ticks. Only drawn while the colour is not black. 'enct' dims the field with it (mode 3 = B - F).
  struct SeqDim {
    std::array<int, 3> cur{}, start{}, target{};
    int elapsed = 0, ticks = 0, mode = 0;
    bool task = false;
  };
  std::array<SeqDim, 2> seq_dim_{};
  // Sequence ops 3E / 3F / 40 (run last in the frame while active): a transformed copy of
  // the whole picture blended over it. Parameters: rotation, translation (z = zoom), screen offset, colour, ABR mode; op 40
  // ramps them linearly to the targets over `ticks`.
  struct SeqPost {
    bool on = false, ramp = false;
    // rot x y z, trans x y z, offset x y
    std::array<int, 8> cur{}, start{}, target{};
    std::array<int, 3> rgb{0x80, 0x80, 0x80}, rgb_start{}, rgb_target{};
    int abr = 0, elapsed = 0, ticks = 0;
  };
  SeqPost seq_post_;
  // The screen colours, room fade, post pass and back colour at the start of the tick (snapshot_drawn): the draw blends from them to
  // the current values by the frame's alpha, so a ramp that steps once a tick moves smoothly at any display rate.
  struct DrawnPrev {
    std::array<float, 3> fog{};
    std::array<std::array<int, 3>, 2> dim{};
    std::array<int, 8> post{};
    std::array<int, 3> post_rgb{};
    std::array<int, 3> bk{};
    float fade = 0.0f;
  } drawn_prev_;
  void snapshot_drawn();
  bool drawn_prev_shown() const;
  int drawn_shadow_grey(const Ent& entity, float alpha) const;
  void seq_post_op(const assets::SeqCmd& cmd);
  void seq_post_step();
  void seq_dim_set(size_t slot, int r, int g, int b, int mode, int ticks);
  void seq_dim_step(SeqDim& dim);
  bool seq_dim_shown() const { return seq_dim_[0].cur != std::array<int, 3>{} || seq_dim_[1].cur != std::array<int, 3>{}; }
  // The world stands still only during the frozen-capture exit kinds (1, 3..6; no sweeping alpha then). The fade kinds 0 / 2 tick the
  // whole field, so their interpolation pairs advance normally.
  bool exit_frozen() const { return trans_ == Trans::Out && capture_kind(fade_kind_); }
  float interp_alpha(float alpha) const { return exit_frozen() ? 1.0f : alpha; }
  Trans trans_ = Trans::None;
  PendingJump jump_;
  // DC's record: the jump the movie behind it starts when it ends or is skipped.
  PendingJump movie_jump_;
  int trans_wait_ = 0;
  // Op 68 SET_SCREEN_RGB abr, r, g, b, frames: a full-screen flat quad of colour (r, g, b) in
  // 0..255, drawn with PS1 semi-transparency mode `abr` (2 = subtract), its colour interpolated linearly from the current value to the
  // target over `frames` ticks (0 = 1).
  struct ScreenFog {
    std::array<float, 3> cur{0, 0, 0}, step{0, 0, 0}, target{0, 0, 0};
    int left = 0;
    int abr = 2;
  } fog_;
  RoomLighting lighting_;
  // op 87: colour of actors standing on water triangles (128 = neutral)
  std::array<int, 3> underwater_rgb_{32, 32, 180};
  // op A4: slot push of submerged model faces; -1 = the room default, layer 0's z
  int water_bias_ = -1;
  // floor shadows
  ActorShadows shadows_;
  bool shadows_ok_ = false;
  // [Enhancements] Lighting; created when first used.
  render::ShadowPipeline shadow_tiles_;
  bool cast_shadows_ = false, shadow_tiles_failed_ = false;
  bool camera_relative_ = false;
  bool auto_advance_ = false;
  float auto_advance_scale_ = 1.0f;
  std::function<void(save::DialogueEntry)> dialogue_log_;
  render::CharacterShading character_shading_;
  // art mode: party actors use their 4x texture
  bool hd_ = true;

  // audio
  audio::Mixer* mixer_ = nullptr;
  audio::Sfx* sfx_ = nullptr;
  audio::LogSfx log_sfx_;
  // The sfx sink in use: the real one, or the logging stand-in when none is attached.
  audio::Sfx& sfx_out();
  // True when `e` indexes an entity of this room.
  bool valid_ent(int ent) const { return ent >= 0 && ent < static_cast<int>(ents_.size()); }
  // The entity's current pose, null when `ent` indexes no entity of this room.
  const ActorPose* pose_of(int ent) const { return valid_ent(ent) ? &ents_[static_cast<size_t>(ent)].actor.current() : nullptr; }
  // FE 22 / FE 23: per C6 slot, the volume and pan the slot's sounds slide to.
  struct SfxSlide {
    float cur = 127, target = 127, step = 0;
    int left = 0;
  };
  std::array<SfxSlide, 8> sfx_vol_, sfx_pan_ = {SfxSlide{64, 64, 0, 0}, SfxSlide{64, 64, 0, 0}, SfxSlide{64, 64, 0, 0}, SfxSlide{64, 64, 0, 0},
                                                SfxSlide{64, 64, 0, 0}, SfxSlide{64, 64, 0, 0}, SfxSlide{64, 64, 0, 0}, SfxSlide{64, 64, 0, 0}};
  void step_sfx_slides();
  // Per C6 slot, the record of its last sound: the id C6 started (0xFF = none), the volume and the pan byte (C6, then the FE 22 / FE 23
  // targets). C7 and the room load clear it; after a battle the field starts every live record's sound again.
  struct SfxSlotRecord {
    int id = 0xFF;
    int volume = 0;
    int pan8 = 0x80;
  };
  std::array<SfxSlotRecord, 8> sfx_records_;
  // The records of the slots whose sound has ended are cleared (a menu screen or a battle request).
  void clear_ended_sfx_records();
  // After a battle: the running sounds end and every slot with a live record starts its sound again, without slides.
  void restart_sfx_records();
  bool bgm_remastered_ = true;
  // volume of the next PLAY_SONG (FE 78 sets it)
  int song_volume_ = 127;
  // volume of the playing song (FE 76 reads it; FE 1D / play set it)
  int bgm_volume_ = 127;
  // last song the script asked for (replayed when BgmSource switches back to remastered)
  int last_song_ = -1;
  // song whose start the mixer has not confirmed yet (WAIT_SONG)
  int pending_song_ = -1;
  int pending_ticks_ = 0;
  // A song request while another song is registered: the old one fades out and is cut, then the new one starts (step_song_change).
  struct SongChange {
    int song = -1;
    int volume = 127;
    int ticks = 0;
  };
  SongChange song_change_;
  void step_song_change();
  // The remastered music cue holding an op (music_hold): step 1 = faded out, counting the hold.
  struct SongCueState {
    int step = 0;
    int ticks = 0;
  };
  SongCueState song_cue_;
  // The song a cue started over the script's own (-1 = none).
  int cue_song_ = -1;
  // The last song whose remastered stream could not be loaded (-1 = none).
  int failed_stream_ = -1;
  // The last BGM file read (path, Vfs::generation, bytes): a song started again (a room reloaded, a return from a battle) is not read again.
  std::string bgm_cache_path_;
  u32 bgm_cache_gen_ = 0;
  Bytes bgm_cache_;
  bool play_stream(int song, int volume, double start_seconds, bool resumable = false);
  // FE 29: C6 slots kept across the next room change
  u32 sfx_keep_slots_ = 0;

  // scripted menus / movies
  MenuState menu_state_ = MenuState::None;
  MenuRequest menu_req_;
  // FE 75's round (the stored byte register) and the Grand Slam state.
  int picker_round_ = 0;
  std::array<u8, 9> grand_slam_table_{0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF};
  std::array<int, 3> monster_party_{-1, -1, -1};
  // Scroll in effect before the picker opened.
  int picker_scroll_x_ = 0, picker_scroll_y_ = 0;
  // debug_pin_scroll
  bool scroll_pinned_ = false;
  int pin_x_ = 0, pin_y_ = 0;
  MovieState movie_state_ = MovieState::None;
  std::function<bool(script::NamedOp, std::string_view)> effect_tap_;
  std::function<void(int)> on_key_item_;
  std::function<void(std::string_view, Bytes&)> script_patch_;
  std::function<void(save::SaveSlot&)> on_new_game_;
  std::function<void(int)> on_face_;
  std::function<void(int)> on_item_given_;
  std::function<void(u32)> on_var_bit_set_;
  std::function<void(int)> on_disc_change_;
  MovieRequest movie_req_;
  // the sequence the playing movie started ("" = none)
  std::string movie_sequence_;

  // room effects
  void build_effects();
  void clear_effects(bool keep_meshes = false);
  // effect/particle.prd (shared sprite library)
  assets::RoomEffects lib_fx_;
  bool lib_loaded_ = false;
  // effect/particle.prd > nested pack 'fenc' (same registry): the encounter sequences enct / enc2, emitters e00 e01 e04
  // e041 e06 e061 and the meshes enc0 / enc1 (sprite type 14, drawn by draw_effects).
  assets::RoomEffects fenc_fx_;
  std::optional<assets::StageAsset> fenc_meshes_;
  // the room .prd's type-0x02 mesh objects (`elem` ...)
  effects::RoomMeshes room_meshes_;
  // emitter op 0x39 / path selectors through the field getter
  bool effects_actor_basis(int selector, int point, effects::Basis& out) const;
  effects::EffectBank bank_;
  // the three light slots the room's type-17 emitter objects write (FE 64 actors are lit by them)
  effects::LightTable lights_;
  // Back colour of the lit actors: 0 at room init, then the pack's type-0x24 entry and
  // sequence op 0x65 ramps set it; opn_a01i's lift pack sets (159, 160, 115).
  struct BackColor {
    std::array<int, 3> cur{}, from{}, to{};
    int elapsed = 0, ticks = 0;
    bool ramping = false;
  } bk_;
  void bk_set(int r, int g, int b, int ticks);
  void bk_step();
  std::unique_ptr<effects::EmitterSystem> emitters_;
  std::unique_ptr<effects::SequencePlayer> sequences_;
  effects::GpuEffects gpu_fx_;
  render::ParticleBatch particles_;
  bool particles_ok_ = false;
  bool effects_gpu_ = true;
  bool effects_logged_ = false;
  size_t last_quads_ = 0;
  u32 seed_ = 0;

  // battle handoff
  BattleHandoff handoff_;

  // dialogue
  bool choice_pending_ = false;
  bool portrait_left_ = false;
  int flags_hi_for(int flag_byte) const;
  int ps1_string_width(int table, int id);
  // Returns true when the window went under the speaker.
  bool place_dialogue_window(ui::DialogueDemo& dlg, int speaker, int message, int flag_byte, bool portrait);
  // -1: no other message window is open; 1: another open window sits under its speaker; 0: the others sit elsewhere.
  int other_window_below(const ui::DialogueDemo& self) const;
  // the open window is a label (non-modal: the player keeps control)
  bool label_ = false;
  // window 0's ExtraWindow::kept / below
  bool dialogue_kept_ = false, dialogue_below_ = false;
  // The executable's name / item / grammar-form strings (window widths).
  import::ExeStrings exe_strings_;
  // The build's message font: the width of a name the executable has no string for.
  std::shared_ptr<const import::Ps1Font> exe_font_;
  // The build the executable's string tables belong to (their table numbers differ per build); null when unknown.
  const import::Ps1TextBuild* exe_build_ = nullptr;
  // USA build: the pen advance of every single-byte glyph (the 256-byte width record) and the dialect column of character ids 0..49;
  // both empty for the JP build.
  Bytes usa_widths_, grammar_columns_;
  // ps1_string_width's table number of grammar form 0 (form n = kGrammarTables + n).
  static constexpr int kGrammarTables = 0x100;
  // Pen advance of a text glyph code in pixels: the USA width record, else 8 below 0x75 and 12 from there (JP).
  int glyph_width(u8 code) const { return usa_widths_.empty() ? (code < 0x75 ? 8 : 12) : usa_widths_[code - 0x20u]; }
  // entity whose script opened it
  int dialogue_owner_ = -1;
  int dialogue_face_ = -1;
  // The face by name of a character mods add for the open dialogue (hd/face/<set>/<name>.png), "" none.
  std::string dialogue_face_name_;
  // A face of a character rather than a face id (SET_DIALOG_FACE 0x100 + a character id; Ent::face keeps kCharacterFace + the engine's
  // id, past any face id a script gives).
  static constexpr int kCharacterFace = 0x10000;
  // SET_DIALOG_FACE's character form: 0x100 + a 7-bit character id.
  static constexpr int kScriptCharacterFace = 0x100;
  int last_dialogue_msg_ = -1;
  int pending_choice_first_ = 0, pending_choice_last_ = -1;

  // debug
  FieldDebug debug_;
  int auto_target_ = -1;
  bool auto_teleported_ = false;
  std::map<std::string, u64> stub_hits_;
  // Softlock watchdog (step_watchdog): a script wait or a player input lock that nothing but the script itself can end, held for
  // `stuck_limit_` ticks, is logged with the entity, script, pc and op. The Debug/Release builds both run it; OC_STUCK_TICKS overrides.
  void step_watchdog();
  FieldWatchdog watchdog_;
  // The entity-side cause of one stuck record, for the watchdog's report.
  std::string describe_stuck(const script::FieldVM::StuckInfo& stuck);
 public:
  // reports of this session (sweep / tests)
  const std::vector<std::string>& stuck_log() const { return watchdog_.stuck_log; }
  void set_stuck_limit(u32 ticks) { watchdog_.stuck_limit = ticks; }
  // Sweep probe: starts ON_ACTION (class 3) of `ent`, as a talk would; false when the script cannot start.
  bool probe_action(int ent) { return vm_.trigger_action(ent); }
  // [Debug] SweepTalk: starts the ON_ACTION and then ON_COLLISION script of every non-party entity of the loaded room, one after the other,
  // presses confirm every 10 ticks and runs `ticks` ticks each (battles are won, movies and menus end at once, a map jump request
  // reloads the room). Scripts that wait for ever are logged by the softlock watchdog (set OC_STUCK_TICKS below `ticks`).
  // `settle` runs after every reload: the probes of a room all run inside one frame, so nothing else lets the GPU reclaim the old room.
  void sweep_talk(int ticks, const std::function<void()>& settle);
 private:
  // LOAD_ANIMATION packs (clips + sequence table) by char/name
  std::map<std::string, ExPack> ex_pack_cache_;
  // FE 2B / FE 34 footstep globals; reset_room_sound_regs restores the room defaults (the floor types persist across rooms).
  struct FootstepRegs {
    s32 volume = 0x7F, dry_type = 0, water_type = 0, listener_x = 0, listener_y = 0, listener_z = 0, nearest = 0x7FFF, farthest = 0x7FFF;
  } footstep_;
  u32 rng_ = 0x2545F491u;

  // ---- engine state behind script ops (B5 D0 D1 D2 D9 DA DB B2 FE 52 FE 02 FE 1A FE 1B FE 77 C5 C8
  // FE 43 8F 90 AC FE 03 FE 45 92 and anim-sequence op 1D)
  // 8F ramp / phases
  void step_wave();
  // D6-attached entities on their parent's joint (FE 46 / FE 47)
  void step_attached();
  // OC_ATTACH_DRIFT: logs attached models drawn away from their parent's attach point
  void check_attach_drift() const;
  // walk-flag 0x800 terrain push, strength set by B5
  void step_push();
  // the push entity i takes this tick, false when it takes none
  bool terrain_push(int i, Actor::TerrainPush& push) const;
  // anim-sequence op 1D followers
  void step_bone_emitters();
  // C5 / C8 / FE 43 records
  void step_sound_emitters();
  void defeated_enter_room();
  // Path stem under fieldobj/player of a character model byte (file id 2b + 2): "<folder>/<file>", e.g. "neko2/neko"
  std::string model_stem(int model_byte) const;
  // Animation pack of a character model byte (file id 0x795 + byte), the clips 0x80 + k it plays without a LOAD_ANIMATION: "<name>"
  // of fieldobj/ex/<name>.bin ("gren" for 0x32 = gren2/gren2), "" = none; without the disc index the pack named after the model's file.
  std::string model_pack(int model_byte) const;
  // character record model byte (D9 / DB)
  int model_byte(int char_id) const;
  static int model_byte_in(const save::SaveSlot& slot, int char_id);
  // B5; room init 5
  int push_strength_ = 5;
  // the controlled entity when its pad step of this tick settled its terrain push (step_push skips it)
  int pad_pushed_ = -1;
  // FE 02: transition of the next room change; 0 after use
  int exit_kind_ = 0;
  // kind of the running room transition (0 black: subtract, 2 white: add)
  int fade_kind_ = 0;
  // 3 x {room, defeated-monster mask}, most recent first
  struct DefeatedRec {
    int room = -1;
    u32 mask = 0;
  };
  std::array<DefeatedRec, 3> defeated_{};
  // D1 ordinal of the room (zeroed at room init)
  int d1_counter_ = 0;
  // B2: the party tables are saved
  bool party_override_on_ = false;
  std::vector<int> saved_party_chars_;
  std::array<int, 3> saved_party_ent_{-1, -1, -1};
  // room_loads_ when B2 saved the tables (the entity table only means something in that room)
  u64 saved_party_room_ = 0;
  // D9 -> DA: party slot whose model is replaced, -1 none
  int model_swap_slot_ = -1;
  // 8F / 90: screen ripple parameters, 16.16
  struct BgWave {
    bool active = false;
    bool stop_at_end = false;
    std::array<s64, 6> cur{}, step{};
    int frames = 0;
    int ot = 7;
    s32 phase_x = 0, phase_y = 0;
    // The values before the last step_wave, the start of the drawn blend.
    std::array<s64, 6> prev_cur{};
    s32 prev_phase_x = 0, prev_phase_y = 0;
  } wave_;
  // op 92: background group key -> its tiles' semi-transparency bit
  std::map<u32, bool> bg_group_abe_;
  // set_draw_slab: ordering-table slab of the current draw pass
  float slab_min_ = -1e9f, slab_max_ = 1e9f;
  bool in_slab(float slot) const { return slot > slab_min_ && slot <= slab_max_; }
  // FE 02 kinds 1 / 3 / 4 / 5 / 6.
  struct FrameCapture {
    // asked the host for the next presented frame
    bool want = false;
    // the frame arrived
    bool ready = false;
    // drawn over the new room
    bool active = false;
    int kind = 0;
    // ticks of the frozen old picture before the room switch (4 frames)
    int hold = 0;
    // brightness 16.16 (0x800000 = 0x80), step 0x800000 / D per tick
    s32 acc = 0, step = 0;
    // kind 5 (x) / kind 6 (y): +12 per tick
    int slide = 0;
    std::vector<u8> px;
    u32 w = 0, h = 0;
    // px not uploaded yet
    bool dirty = false;
    render::Texture tex;
    render::TexRef set;
  } capture_;
  // During the 4 frozen frames the room itself still shows the captured picture (nothing ticks), so only the new room draws it.
  bool capture_shown() const { return capture_.active; }
  static bool capture_kind(int kind) { return kind == 1 || kind == 3 || kind == 4 || kind == 5 || kind == 6; }
  void step_capture();
  void draw_capture(render::SpriteBatch& sprites, float vw, float vh);
  // op 1D bone-attached emitter follower; script op DE's (joint_only) follows the point's joint
  struct BoneFollower {
    int ent = -1, point = 0, mode = 0;
    // flag 0x80: re-placed every tick
    bool follow = false;
    // DE: the basis is the point's joint matrix itself (no attach offset, no extra scale); `effect` is the emitter's name
    bool joint_only = false;
    std::string effect;
    std::array<s16, 3> off{}, ang{};
    // the emitter header's duration
    int life = 0;
    effects::Basis basis;
  };
  // anchor ids above the entity range
  static constexpr int kBoneAnchorBase = 0x1000;
  std::map<int, BoneFollower> bone_followers_;
  int next_bone_anchor_ = kBoneAnchorBase;
  bool bone_basis(BoneFollower& follower);
  // C5 / C8 sound record (8 slots)
  struct SoundEmitter {
    // sound id (0xFF = free; bit 0x100 = global effect00 id)
    int id = 0xFF;
    // source entity (-1 = fixed point)
    int src = -1;
    int x = 0, y = 0, z = 0;
    bool oneshot = false;
    int volume = 0;
    bool started = false;
    int ramp_frames = 0;
    bool ramp = false;
    // 16.16
    s32 ramp_value = 0, ramp_step = 0;
    // voice slot 0x10..0x17
    int voice = 0;
  };
  std::vector<SoundEmitter> sound_emitters_;

  // ---- field status / HP effects and footsteps
  struct FieldStatus {
    // poison drain counter
    int poison_ticks = 0;
    // flu timer and its random extra
    int flu_ticks = 0;
    int flu_next = 0;
    // damage-floor accumulator (walk-mesh flag 0x10000)
    int floor_acc = 0;
    // frames of the damage jolt (screen warp) left
    int jolt = 0;
    // flu heading wobble phase
    u32 flu_phase = 0;
    // footstep channel toggle (mask 0x40 / 0x80)
    int step_voice = 0;
    // own generator for the PS1's rand() calls here, so NPC idling (rng_) keeps its sequence
    u32 rng = 0x6C078965u;
    // debug counters
    u64 floor_hits = 0, poison_hits = 0, steps = 0;
  } fstat_;
  void for_char_targets(int ref, const std::function<void(save::SaveChar&)>& fn);
  // OR of the party members' status words
  int party_status_bits() const;
  // the per-tick status block
  void step_status();
  // damage-floor accumulator while the pad moves the player
  void status_on_move(int ent, u32 tri_flags, bool run);
  // heading offset of the flu wobble (0 without flu)
  int status_flu_wobble();
  // sprain: the player cannot run
  bool status_no_run() const;
  // defaults of the footstep registers
  void reset_room_sound_regs();
  void play_footstep(int ent, int feet);
  // see draw_background_late
  float late_layer_z() const;
  // the jolt's n (7 .. 0) for the frame being drawn, -1 = none
  int jolt_n_ = -1;
  // status icons: PS1 systim.bin TIM 8 (classic), hd/map/etc/system-*.png (HD)
  struct StatusIcon {
    render::Texture tex;
    render::TexRef set;
    // PS1 pixels
    float w = 0, h = 0;
    float u0 = 0, u1 = 1;
  };
  std::array<StatusIcon, 4> icons_ps1_{}, icons_hd_{};
  bool icons_tried_ps1_ = false, icons_tried_hd_ = false;
  render::Sampler icon_sampler_;
  void load_status_icons(bool hd);
  void free_status_icons();
  bool status_icons_shown() const;
  void draw_status_icons(render::SpriteBatch& sprites, float vw, float vh, bool ps1 = false);
  // the room's group sprite rows and their images (one texture per image file)
  struct GroupSpriteImage {
    std::string path;
    render::Texture tex;
    render::TexRef set;
  };
  std::vector<import::RoomGroupSprite> group_sprites_;
  std::vector<std::unique_ptr<GroupSpriteImage>> group_sprite_images_;
  render::Sampler group_sprite_sampler_;
  void load_group_sprites(std::string_view room);
  void free_group_sprites();
  void draw_group_sprites(render::SpriteBatch& sprites, float vw, float vh, bool ps1);

  // ---- multiplayer: remote parties (field_world_remote.cpp); they read the room and write nothing of it
  // One tick of the remote parties, after the field's own.
  void step_remote();
  void drop_remote_models();
  void match_party_scale();
  // The remote parties are placed for the room and art on show (a draw before their first tick in a new room shows none).
  bool remote_current() const { return remote_room_ == room_loads_ && remote_art_ == art_swaps_; }
  // A character model for a remote member without blocking: the cached one, a finished worker's, else a worker is started (null meanwhile).
  std::shared_ptr<ModelHandle> remote_model(int model_byte, bool& failed);
  // The label point over `actor`, in window pixels; false when it falls outside the visible field picture.
  bool label_point(const Actor& actor, float alpha, float scroll_x, float scroll_y, float& x, float& y) const;
  // [inside draw_actors] the local leader's label point.
  void place_local_label(float alpha);
  // [3D pass, inside draw_actors] the remote members, and their name labels.
  void draw_remote_actors(render::MeshPipeline& meshes, const render::Frame& frame, float alpha, const render::Rect& scissor,
                          const render::Mat4& view_proj, const render::Mat4& view, float water_bias, bool& begun);
  // The remote members' floor shadows (draw_background): the blob, or with [Enhancements] Lighting the tile prepare_shadows cast.
  void remote_shadows(std::vector<ShadowParams>& shadows, float alpha) const;
  // A member's shadow strength, halved with [Multiplayer] Translucent.
  int remote_shadow_grey(const RemoteParties::Member& member) const;
  RemoteParties remote_;
  std::vector<net::RemoteParty> net_remote_, route_remote_;
  net::RemoteDrawOptions remote_options_;
  std::vector<net::RemoteLabel> remote_labels_;
  std::optional<net::RemoteLabel> local_label_;
  // room_loads_ / art_swaps_ the remote parties were placed for.
  u64 remote_room_ = 0, remote_art_ = 0;
  // Model bytes first loaded for a remote member: a room change drops them from the cache when nothing shows them.
  std::set<int> remote_loaded_;
};

}  // namespace oc::game
