#pragma once
// The OpenCross application: everything the process owns, from the boot sequence to the main loop and the frame composition.
// One translation unit per concern:
//   app_boot.cpp      init(): config -> window -> GPU -> data source -> VFS / mods -> renderer -> audio -> routes -> flow / saves -> menus
//                     -> field -> battle -> title
//   app_source.cpp    the data source: an RDE install or the player's PS1 discs, the not-found screen, the version picker, disc mode
//   app_sim.cpp       advance(): one block of simulation (flow, pause, movies, menus, the field), the art / audio switches
//   app_battle.cpp    the field -> battle hand-off and back
//   app_route.cpp     scripted routes, input replay, the room sweep
//   app_control.cpp   a route run driven by another program over stdin / stdout ([Debug] Control)
//   app_debug.cpp     the Esc overlay's Debug tab
//   app_run.cpp       run(): the main loop (hotkeys, per-frame settings, mode dispatch, the options window's changes)
//   app_draw.cpp      draw_frame(): the frame composition (scene target, PS1-resolution passes, 8F warp, overlays, pillarboxing)
//   app_feedback.cpp  the encounter feed-back / damage-jolt pass over the scene target
//   app_multiplayer.cpp  multiplayer presence and chat: the connection, the local player's state, remote parties, chat and labels
//   app_achievements.cpp OpenCross's own achievements: the profile file, the tab, the per-frame feed and the unlock popup
//   app_crosswalk.cpp CrossWalk local companion HTTP+SSE (Protocol v1)
// The members stand in the order the objects are created; destruction runs in reverse, so every GPU resource goes before ctx and
// the voice player before the mixer.
#include <algorithm>
#include <array>
#include <chrono>
#include <cmath>
#include <condition_variable>
#include <cstdio>
#include <filesystem>
#include <functional>
#include <future>
#include <iosfwd>
#include <map>
#include <memory>
#include <mutex>
#include <optional>
#include <cstdint>
#include <string>
#include <string_view>
#include <unordered_map>
#include <vector>

#include "audio/mixer.h"
#include "audio/sfx.h"
#include "audio/voice.h"
#include "core/features.h"
#include "data/char_name.h"
#include "data/tables.h"
#include "game/autosave.h"
#include "game/battle/battle_results.h"
#include "game/battle/battle_view.h"
#include "game/battle/spell_preview.h"
#include "game/battle/texture_dump.h"
#include "game/cheats.h"
#include "game/achievements.h"
#include "game/debug_tools.h"
#include "game/oc_achievements_ui.h"
#include "platform/steam.h"
#include "game/field_world.h"
#include "game/game_flow.h"
#include "game/game_session.h"
#include "game/model_export.h"
#include "game/randomizer.h"
#include "game/route_script.h"
#include "game/scan_service.h"
#include "game/title_backdrop.h"
#include "app/data_source.h"
#include "import/disc/disc_backend.h"
#include "import/disc/disc_search.h"
#include "import/disc/drive_source.h"
#include "import/text.h"
#include "movie/player.h"
#include "crosswalk/server.h"
#include "net/multiplayer_client.h"
#include "platform/config.h"
#include "platform/pad_remap.h"
#include "platform/updater.h"
#include "platform/window.h"
#include "render/screen_pass.h"
#include "render/gpu_context.h"
#include "render/imgui_guide.h"
#include "render/imgui_layer.h"
#include "render/imgui_multiplayer.h"
#include "render/mesh_pipeline.h"
#include "render/render_target.h"
#include "render/sprite_batch.h"
#include "render/text_batch.h"
#include "render/texture.h"
#include "save/cc_save.h"
#include "save/collection.h"
#include "save/dialogue_log.h"
#include "save/extras_unlocks.h"
#include "save/oc_saves.h"
#include "ui/dialogue_log_view.h"
#include "ui/disc_prompt.h"
#include "ui/keyitem_popup.h"
#include "ui/lowres.h"
#include "ui/menu/enemy_model.h"
#include "ui/menu/main_menu.h"
#include "ui/menu/picker_model.h"
#include "ui/menu/status_model.h"
#include "ui/monster_pick_screen.h"
#include "ui/party_screen.h"
#include "ui/retry_prompt.h"
#include "ui/feature_icons.h"
#include "ui/pause_screen.h"
#include "ui/world_name.h"
#include "ui/shop/shop_screen.h"
#include "vfs/mods.h"
#include "vfs/vfs.h"

namespace oc::app {

// The command lines a controlled run has received and not yet taken (app_control.cpp).
struct ControlInbox;

// Everything the BattleView needs from a field encounter request. Built when the load begins (the hold) and reused by the take-over.
struct FieldBattleArgs {
  game::FieldWorld::BattleRequest rq;
  int scene = -1;
  std::vector<battle::PartyMember> party;
  game::BattleView::StartOptions bopt;
};

// What one frame's composition shares between its passes (app_draw.cpp, app_feedback.cpp).
struct SceneFrame {
  // The window frame and its size.
  render::Frame frame;
  float vw = 0, vh = 0;
  bool field_shown = false, battle_shown = false, title_scene = false, title_sea = false, title_lowres = false;
  bool field_lowres = false, results_up = false, battle_3d = false, battle_lowres = false;
  // OC_NO_WARP (0 = off, 1 = unwarped, 2 = the deep part only).
  int warp_debug = 0;
  // The frame the 3D pictures are drawn into (the window or the scene target) and its size.
  render::Frame pf;
  float pw = 0, ph = 0;
  // [Video] RenderScale.
  float rscale = 1.0f;
  // The scene target of this frame when scene_scaled (scene_rt).
  bool scene_scaled = false;
  render::RenderTarget* srt = nullptr;
  render::TexRef* sset = nullptr;
  game::FieldWorld::JoltView jolt;
  game::FieldWorld::WaveView wave;
  bool wave_hd = false;
};

// The picture rectangle of one feed-back pass (app_feedback.cpp).
struct FeedbackRect;

class App {
 public:
  App() = default;
  App(const App&) = delete;
  App& operator=(const App&) = delete;

  // Boots the game. Returns 0 when it may run, else the process exit code.
  int init(int argc, char** argv);
  // The main loop and the teardown after it. The process exit code (and a restart for the updater) goes to platform::begin_exit, which
  // also bounds the teardown; main ends the process with platform::finish_exit once the App is destroyed.
  void run();

 private:
  // ---- app_boot.cpp -----------------------------------------------------------------------------------------------------------
  void init_config(int argc, char** argv);
  bool init_window();
  // The GPU device and the ImGui layer: what the screens before the game (app_source.cpp) need.
  bool init_gpu();
  void init_vfs();
  bool init_render();
  void init_audio();
  bool init_routes();
  void init_flow();
  void init_saves();
  void init_menus();
  // The Detail panel tweaks settings (feature kDetailedDescriptions) for the menu, the shops and the battle element window; off when
  // played from the discs (their bitmap fonts and panel layouts keep the game's rows).
  ui::DescriptionOptions description_options() const;
  void init_field();
  void init_battle();
  // [Debug] Battle: (re)start the standalone battle with [Debug] BattleParty / BattleField (boot and a controlled run's restart).
  bool start_debug_battle();
  // The standalone battle's start options as init_battle set them up (start_debug_battle copies them; it sets the battlefield).
  game::BattleView::StartOptions debug_battle_options;
  void init_title();
  void init_start_state();

  // ---- app_source.cpp ---------------------------------------------------------------------------------------------------------
  // Picks the game data before anything reads it and opens the VFS over it, showing the not-found screen and the version picker while
  // nothing can be played; then the save folder. False when the player quit there.
  bool init_source();
  // app::search_sources (data_source.h) through scan_image_file.
  SourceSearch search_sources();
  // The image file's discs into `search`; a file found unusable before (same size and time) is not opened again.
  void scan_image_file(const std::filesystem::path& file, SourceSearch& search);
  // Per frame in disc mode: a disc taken out of its drive is unmounted; while one is missing the drives are searched every 2 s and a
  // disc of the build being played is mounted by its disc number (a swap on a single drive).
  void poll_drive_discs();
  // The not-found screen / version picker, frame by frame, until `search` is playable (true) or the player quits (false).
  bool source_screen(SourceSearch& search);
  // The file dialog of the not-found screen's Browse...; its answer arrives on another thread (browsed_files).
  void browse_for_discs();
  // Files picked with Browse... go to [Paths] Disc1 / Disc2 by the disc they hold. False when nothing was picked since the last call;
  // `notes` then keeps its lines, else it gets why picked files cannot be played.
  bool take_browsed_files(std::vector<std::string>& notes);
  void open_discs(const SourceSearch& search);
  // Disc mode's fixed settings (paths.h disc_mode); the ini keeps the player's own (save_config writes them back).
  void apply_disc_mode();
  void pick_save_dir();
  // The field changed the disc in the drive: the VFS reads it, and the drives are searched when it is not mounted.
  void disc_changed(int disc);
  // The "insert disc" screen: set up at boot in disc mode; per frame, opened when the disc the story names (variable 0x42 of the
  // field, or of the save being loaded) is not mounted, and while it shows the game stands still. True while it shows.
  void init_disc_prompt();
  bool disc_prompt_frame();
  // Looks for disc 1 or 2 of the played build in the configured images, the images next to the exe and the drives, and mounts it.
  ui::DiscPrompt::MountResult mount_disc(int disc);
  // The state of every place the prompt looks: each drive's media-change count and label, the image files and their stamps. Any
  // change (whatever disc it brings) makes the prompt try again.
  std::string source_signature();
  // The VFS has the game's files (an RDE install or a disc).
  bool data_ready() const { return files.has_archive("cdrom"); }

  // ---- app_sim.cpp ------------------------------------------------------------------------------------------------------------
  static bool confirm_edge(const platform::Input& in);
  void apply_audio_config();
  void apply_art_mode();
  void install_mod_rooms_and_text();
  void end_movie();
  void start_movie(const game::FieldWorld::MovieRequest& rq);
  // Opens and starts the movie of row `rq.index` of disc `disc`'s movie table; false when it cannot be opened.
  bool open_movie(const game::FieldWorld::MovieRequest& rq, int disc);
  void open_main_menu(bool script);
  void handle_script_menu(const game::FieldWorld::MenuRequest& rq);
  void open_name_entry(int char_id);
  void open_shop(const game::FieldWorld::MenuRequest& rq);
  void close_field_screen(int fade_ticks);
  void apply_flow_action(const game::FlowAction& action);
  bool pause_modal(const platform::Input& in);
  void open_pause();
  void advance(const platform::Input& raw, double dt, int ticks);
  bool field_visible() const { return world_ok && world.view().loaded(); }
  // First open: the title room runs ~20 ticks before its script starts the logo FMV; nothing of it may be presented until the movie
  // takes over (or it was skipped / failed, which marks the logo ready).
  bool title_hold() const {
    return flow_ready && flow.scene_mode() && !flow.title_logo_ready() && !movie_open && (!field_visible() || world.tick_count() - title_scene_tick0 < 150);
  }

  // ---- app_battle.cpp ---------------------------------------------------------------------------------------------------------
  FieldBattleArgs make_field_battle_args(const game::FieldWorld::BattleRequest& rq);
  void field_battle_load_step();
  void start_field_battle();
  void finish_field_battle(bool after_results = false);
  // A wipe in a battle that is not losable: the game-over room (map 9), the title when it cannot be loaded.
  void enter_game_over();
  void scene_battle();
  // Retry lost battles (Quality of life): every field battle keeps the state it began from; a wipe that would end the game opens the choice
  // instead of the game over. Retry restores the state and starts the same scene again, Retry after changes restores it and opens the
  // limited main menu, whose closing starts the battle; Give up runs the battle's normal end.
  struct RetryPoint {
    game::BattleSnapshot state;
    game::FieldWorld::BattleRequest request;
    int scene = -1;
    // ext_save.dat's battle counter.
    u32 battles = 0;
  };
  void take_retry_point(const game::FieldWorld::BattleRequest& rq, int scene);
  bool retry_offered();
  void open_retry();
  // One frame of the choice or of the limited menu; false when neither is up.
  bool retry_step(const platform::Input& in, double dt, int ticks);
  void restore_retry_point();
  void restart_field_battle();
  bool retry_busy() const { return retry_choosing || retry_menu; }
  std::optional<RetryPoint> retry_point;
  bool retry_choosing = false, retry_menu = false;
  // A versus battle (rules/versus.md) from the field: the next battle request is `setup` (the field's battle request path with a carrier
  // scene; nothing of the save goes in or comes back), the other side plays through `link`, `net` = a server's battle (pvp_end at the
  // end). False when it cannot start now (not a free field, a battle under way, a dev switch of the battle set, no stage).
  bool start_versus_battle(game::BattleView::VersusSetup setup, std::unique_ptr<game::VersusLink> link, bool net);
  // A versus battle's request flags: 0x40 = the boss theme.
  static constexpr int kVersusBattleFlags = 0x40;
  // This game's player's side: the field party (at most 3), the summon stars and the Dopplegang pool.
  std::optional<battle::VersusSide> local_versus_side();
  // A versus battle against the local opponent (route `request versus`): this game's party as side `side`, the built-in test party as the
  // other.
  bool start_local_versus(u32 seed, int side);
  // The battle is over (or never started): the field comes back as it was, with no result written; a server's battle gets its pvp_end.
  void finish_versus_battle();
  // The versus battle the next field battle request starts, its link, and whether a versus battle runs / came from the server.
  std::optional<game::BattleView::VersusSetup> versus_next;
  std::unique_ptr<game::VersusLink> versus_link;
  bool versus_running = false, versus_net = false;

  // ---- app_achievements.cpp ---------------------------------------------------------------------------------------------------
  // Gives the rules the element table, reads achievements.txt next to the player's ini and hands the menu the Achievements page's rows.
  void init_oc_achievements();
  void save_oc_achievements();
  // The collection file ([Game] OpenCrossMenu): read beside the OpenCross saves; field battles record into it (app_collection.cpp).
  void init_collection();
  void record_battle_start();
  void record_battle_end(int code);
  void save_collection();
  // The Chronicle's Reset: forgets everything recorded but the grid presets.
  void reset_collection();
  // The General tab's OpenCross menu row.
  void opencross_menu_row();
  // The OpenCross row's pages and their Options pages, once per frame.
  void update_opencross_menu();
  // ---- app_randomizer.cpp -----------------------------------------------------------------------------------------------------
  // The randomizer's hooks into the field, the shops and the Mods tab page; the settings of the launch.
  void init_randomizer();
  // The [Randomizer] values after a Mods tab change: the plan follows them at once (no restart).
  void update_randomizer();
  // The plan while the randomizer is on (built on first use; waits for the scan), else null.
  const game::randomizer::Plan* randomizer();
  // The shop rows as the randomizer gives them (an empty function while it is off or its tiers leave the shops alone).
  ui::shop::StockMap randomizer_stock_map();
  // A field encounter's scene and options under the enemy shuffle and the moved drops.
  void randomize_battle(int& scene, game::BattleView::StartOptions& bopt);
  // Marks in the collection what the open game holds (its recruited characters, elements and key items), after a load and a save.
  void record_slot(const char* why);
  // Builds the record pages' knowledge once the scan has finished and hands it to the menu.
  void update_records_info();

  // ---- app_dialogue_log.cpp --------------------------------------------------------------------------------------------------- The
  // dialogue log ([Game] OpenCrossMenu): the log file read beside the OpenCross saves (written only with the player's own ini), the hooks
  // of the field and the battle, a loaded game's divider, the log window over the field and the replay of a logged line's voice files.
  void init_dialogue_log();
  void dialogue_log_frame();
  void add_dialogue_line(save::DialogueEntry entry);
  void note_dialogue_load();
  // The window over the field: opened / closed by the L key or the pad's RB + Back, its input while it is open (true = it took the
  // frame). `in` loses the Back press while RB is held, so the chord does not change the leader.
  bool dialogue_log_step(platform::Input& in);
  bool dialogue_log_allowed() const;
  void close_dialogue_log();

  // ---- app_extras.cpp --------------------------------------------------------------------------------------------------------- The
  // Extras pages ([Game] OpenCrossMenu): the songs and movies they list, the player of its jukebox and theatre, and the unlocks play adds
  // to the collection file (a song that sounded, a movie that started, a face a dialogue window showed).
  struct ExtrasPlayer final : ui::ExtrasHost {
    App* app = nullptr;
    bool play_song(int song, bool remastered) override;
    void switch_song_source(bool remastered) override;
    void stop_song() override;
    bool play_movie(int disc, int row) override;
    bool remastered_music() const override;
  };
  void init_extras();
  // Once per frame: the playing song's unlock, and the field's music back when the page that took it is gone.
  void update_extras();
  void unlock_extra(save::Unlock kind, int index);
  // The music the page played (a jukebox song or a movie) gives way to the field's own.
  void give_music_back();
  // A theatre movie ended or was skipped: back to the page.
  void end_theatre();
  // Dual Screen Astral FMV: the top screen plays the first part of the movie and the companion the rest.
  void astral_lab_play(const ::oc::crosswalk::ElementCommand& cmd);
  void astral_lab_configure(const ::oc::crosswalk::ElementCommand& cmd);
  void astral_lab_pause();
  void astral_lab_stop();
  void astral_lab_tick();
  void end_astral_lab();
  void astral_begin_live_if_hanyo();
  void astral_end_live();
  bool astral_session_on() const;
  ui::ExtrasCatalog extras_catalog;
  ExtrasPlayer extras_player;
  // The page's music replaced the field's; a theatre movie plays (movie_open is set too).
  bool extras_music = false, theatre_open = false;
  // Astral FMV session. One decoder runs throughout: past the handoff the top screen draws nothing and the audio goes on.
  // astral_live_dual marks the field's own Opassa Beach movie, which still ends through end_movie.
  bool astral_lab_open = false;
  bool astral_lab_paused = false;
  bool astral_lab_pending = false;
  bool astral_live_dual = false;
  bool astral_lab_fade_both = true;
  bool astral_lab_dual_screen = true;
  int astral_lab_offset_hundredths = 0;
  int astral_lab_transition_ms = 0;
  int astral_lab_fade_ms = 600;
  double astral_lab_handoff_sec = 8.0;
  std::string astral_lab_movie = "b08hanyo";
  std::chrono::steady_clock::time_point astral_lab_start_at{};
  bool astral_lab_blank_top() const;
  // The set's state for `ticks` ticks of play: the battle's begun actions, forges, the room samples; unlocks go to the file and the popup.
  void update_oc_achievements(int ticks);
  // The unlock popup, inside the ImGui frame.
  void oc_achievements_overlay();

  // ---- app_route.cpp ----------------------------------------------------------------------------------------------------------
  // Route `request savemark` / `savecheck`: the save as the game would write it now, play time left out.
  Bytes route_save_block();
  Bytes route_save_mark;
  void init_route_state();
  void fill_route_state();
  void route_request(const game::RouteOut& out);
  void route_frame();
  // One route step and one simulation tick; true = draw now (a screenshot was asked for, or the route ended).
  bool route_step();
  void replay_frame();
  // Returns false when the sweep is over (the main loop ends).
  bool sweep_frame();

  // ---- app_control.cpp --------------------------------------------------------------------------------------------------------
  // [Debug] Control: another program drives the route run over stdin / stdout (docs/formats/routes.md, "Controlled runs").
  void init_control();
  // The frame's work while controlled: take the commands, run towards the asked tick, ask for the frame once it is reached.
  void control_frame();
  // Starts the run over from its first route line, in the same process (new game, seed, room, route).
  void control_restart();
  // `btrace <from> <ticks> <file>`: a battle action's trace (BattleView::set_route_trace) from driver tick `from` until the view is idle.
  std::string control_btrace(u64 from, u64 ticks, const std::string& file);
  void control_reply(const std::string& line);
  // The `state` reply of the tick reached: the camera scroll and the entities' places.
  std::string control_state();
  // The `trace` command: the scripts' timeline from driver tick `from` on, run without drawing (its reply line).
  std::string control_trace(u64 from, u64 ticks, const std::string& file);
  // `plan <ini>`: another run in the same process (a room or a standalone battle, its route, party, draft folder, window shape), as if
  // started with that ini's [Debug] / [Video] keys; the reply line.
  std::string control_plan(const std::string& file);
  // `camera ...` / `camera off`: the field drawn through a controller's own camera (an editor's orbit); the reply line.
  std::string control_camera(std::istringstream& words);
  // `fxsprites ...`: the room effects' sprite quads at a tick through a controller's camera, written to a file (nothing drawn).
  std::string control_fxsprites(std::istringstream& words);
  // Back to the room's camera, the actors drawn (a new plan, `camera off`).
  void control_camera_off();
  // One command line (control_frame): its reply, "" when there is none now.
  std::string control_command(const std::string& op, std::istringstream& words);
  // The other commands (docs/formats/routes.md 8.1), each giving its reply line.
  std::string control_seek(const std::string& op, std::istringstream& words);
  std::string control_scroll(std::istringstream& words);
  std::string control_xform(std::istringstream& words);
  std::string control_grid(std::istringstream& words);
  std::string control_replay(std::istringstream& words);
  std::string control_fxmem();
  std::string control_campose();
  std::string control_stage(std::istringstream& words);
  std::string control_anim(std::istringstream& words);
  // After each tick of a controlled run: a Control `anim` that has played out puts its actor back on the animation it had.
  void control_anim_step();
  void control_anim_end();
  // The mods scanned again with the draft folder and applied (`reload`, a `plan` with another DraftDir).
  void control_rescan_mods();
  // [Debug] HoldScripts / ForceBranches applied to the field (the run's start, each `plan`).
  void control_apply_debug_keys();

  // ---- app_debug.cpp ----------------------------------------------------------------------------------------------------------
  game::DebugTools::Ctx debug_tools_ctx();
  // One frame of Steam, then the game's achievement state for `ticks` ticks of play.
  void update_achievements(int ticks);
  void restart_game();
  // The script reset the game during play (FE 2F in the title room after a game over or the credits): the title over that room.
  void return_to_title();
  void init_debug_tab();
  void debug_tools_frame();

  // ---- app_run.cpp ------------------------------------------------------------------------------------------------------------
  void log_frametime();
  void frame_hotkeys();
  void guide_hotkeys();
  void frame_pad_remap();
  void settings_pad_filter();
  // Alt+Enter: windowed <-> fullscreen.
  void toggle_fullscreen_key();
  // Writes the settings to opencross.ini; a --config ini (a route or test) is never rewritten. Disc mode's fixed settings are written as
  // the player had them.
  void save_config() const;
  // Mods reach a run started with the player's own ini and no [Debug] Script, or one that sets [Debug] ScriptMods.
  bool with_mods() const { return (own_ini && config.debug_script.empty()) || config.debug_script_mods; }
  // A controlled run's [Debug] DraftDir is in the mod list (it applies even when with_mods() is off).
  bool has_draft_mod() const {
    return std::any_of(mods.mods().begin(), mods.mods().end(), [](const vfs::Mod& mod) { return mod.name == vfs::kDraftMod; });
  }
  // RDE's speed toggles do nothing in room 386 and in the battles launched from it (the room decides, not the battle id); a standalone
  // battle is never locked.
  bool speed_locked() const;
  // This frame's LoopSpeed (a frame of `dt` seconds) from the toggles and the field's state.
  void update_loop_speed(double dt);
  // The SFX player's tick rate and the field's text clock for a frame that runs the field (or the battle) at `factor`.
  void apply_loop_speed(float factor, bool field);
  void rde_toggle_keys();
  void frame_settings();
  // Returns false when the run is over (the sweep's last room).
  bool simulate();
  void field_frame();
  void apply_options_change(const render::OptionsChange& change);

  // ---- app_draw.cpp -----------------------------------------------------------------------------------------------------------
  void draw_frame(const render::Frame& frame);
  // The UI screens' PS1-resolution pass: [Video] Ps1ResUi, or always when playing from the PS1 discs (their screens exist only in the
  // PS1 layout); there the setting decides only whether the menus' 3D models are drawn at the PS1 size or the window's.
  bool ps1_ui_pass() const;
  void apply_frame_options();
  // [Shaders] the full-screen look of this frame from the settings.
  render::ScreenSettings screen_look() const;
  // [Shaders] the matcaps and LUTs of the enabled mods: added to the mesh pipeline and the screen pass, named in the settings window.
  void load_shader_looks();
  void draw_scene(SceneFrame& sf);
  void begin_scene_target(SceneFrame& sf);
  void draw_battle_picture(const SceneFrame& sf);
  void draw_title_lowres(const SceneFrame& sf);
  void draw_field_lowres(const SceneFrame& sf);
  // Control `room`: the whole room (the camera's pan range) in one pass into room_rt, which this frame's captures then read.
  void draw_room_shot(const SceneFrame& sf);
  void draw_field_full(const SceneFrame& sf);
  void draw_battle_ui(const SceneFrame& sf);
  void draw_field_ui(const SceneFrame& sf);
  void draw_title_menu(const SceneFrame& sf);
  void field_clip(const SceneFrame& sf, bool on);
  bool ensure_target(render::RenderTarget& rt, render::TexRef& set, u32 w, u32 h, const render::Sampler& smp, bool multisampled = false);
  void draw_field_slab(const SceneFrame& sf, const render::Frame& slab_frame, float fw, float fh, bool clip);
  void draw_warp(const SceneFrame& sf, render::TexRef set, const render::Letterbox& dst, const render::Letterbox& src, float sw, float sh);
  void show_lowres(const SceneFrame& sf, render::TexRef set, const render::Letterbox& lb, float lw, float lh);
  template <typename Draw>
  bool ps1_pass_43(const render::Frame& frame, float vw, float vh, render::TextBatch* tb, Draw&& draw);
  template <typename Draw>
  bool ps1_pass_wide(const render::Frame& frame, float vw, float vh, render::TextBatch* tb, Draw&& draw);

  // ---- app_feedback.cpp -------------------------------------------------------------------------------------------------------
  void composite_scene(const SceneFrame& sf);
  void feedback_pass(const SceneFrame& sf, render::TexRef& outset, bool& fb_done);
  void feedback_hold_pass(const SceneFrame& sf, const FeedbackRect& rect, const game::FieldWorld::TransitionStrips& ts);
  void feedback_field_pass(const SceneFrame& sf, const FeedbackRect& rect);
  void jolt_paste(const SceneFrame& sf);
  void keep_jolt_picture(const SceneFrame& sf);
  bool ensure_transition_targets(u32 w, u32 h);
  void scene_extent(float w, float h, u32& tw, u32& th) const;
  void draw_scene_copy(const SceneFrame& sf, const render::Frame& target, const render::TexRef& scene);

  // ---- app_crosswalk.cpp ------------------------------------------------------------------------------------------------------
  // Local companion (Protocol v1). A failure to start or update leaves the game unchanged.
  void init_crosswalk();
  void update_crosswalk(int ticks);
  void shutdown_crosswalk();
  // Dual Screen Companion Feature: off, CrossWalk only listens for the handshake and the power button. Top-screen dual behaviour runs
  // only when on and a companion is connected.
  void crosswalk_standby(std::chrono::steady_clock::time_point now, bool due);
  void crosswalk_power(bool on);
  void crosswalk_refresh(int id);
  std::optional<bool> crosswalk_opassa_home();
  bool dual_screen_feature_on() const;
  bool dual_screen_astral_on() const;
  bool companion_connected() const;
  bool dual_screen_active() const;
  bool dual_astral_active() const;
  // Live VFS/TIM → PNG (or JSON error) for /api/v1/assets/*; no companion-stored game art.
  ::oc::crosswalk::AssetResponse serve_crosswalk_asset(std::string_view path, std::string_view query);
  // Game-thread: if companion asked for a Status model still, draw one offscreen frame into the RAM PNG cache.
  void bake_crosswalk_status_model_still(const render::Frame& frame);
  // Game-thread: companion Foe Info / bestiary model still (`/api/v1/assets/enemy`).
  void bake_crosswalk_enemy_model_still(const render::Frame& frame);
  // ---- app_multiplayer.cpp ----------------------------------------------------------------------------------------------------
  void init_multiplayer();
  // The chat key; while the chat (or a settings text field) is typed in, the keys are taken from the game.
  void multiplayer_input();
  // Connects or disconnects as [Multiplayer] says, gives the client the local player and the field the remote parties. After simulate().
  void multiplayer_frame();
  // The chat panel and the name labels, inside the ImGui frame.
  void multiplayer_overlay();
  // The turn banner of a versus battle, over the battle (also a local one without a server).
  void versus_banner_overlay();
  net::LocalPresence multiplayer_local() const;
  // A menu, shop or other screen of the game covers the field (the settings window not counted).
  bool game_screen_up() const;
  // The player is free in a field room (state 0 under the settings window): they may challenge and be challenged.
  bool multiplayer_free() const;
  // The local party's card for a battle challenge; nullopt without a field game.
  std::optional<net::PartyCard> multiplayer_card();
  // A challenge was accepted: this game's side goes to the other game (begin_pvp), and once the versus screen is over and the other side
  // has come the battle starts here.
  void begin_pvp(net::PvpStart start);
  void start_pvp_battle(const net::PvpStart& start);
  // The name sent while [Multiplayer] Name is empty: the Steam persona name when Steam is connected, else "Player".
  std::string multiplayer_default_name();
  // The client's clock: seconds since the App was made.
  double multiplayer_clock() const;

  // ---- the session ------------------------------------------------------------------------------------------------------------
  std::filesystem::path exe;
  std::filesystem::path config_file;
  bool own_ini = true;
  // The folder of the player's ini (the exe's, or --profile's).
  std::filesystem::path profile_dir;
  std::string log_path;
  bool log_forced = false;
  platform::Config config;
  // No ini was found: the defaults were written and [Game] Language follows the OS once the window has initialised SDL.
  bool first_launch = false;
  std::filesystem::path game_dir;
  std::filesystem::path save_dir;
  // Disc mode: the build played ("jp" / "usa"), the warning about an unknown build ("" = none), the ini's own values of the settings
  // disc mode fixes, the not-found screen's memory of unusable image files (path -> size/time and why) and the Browse... answer.
  std::string disc_region_word;
  // The played build (DiscGroup::key), the mounted discs that sit in an optical drive (null = an image or none), and the drive search
  // after a disc left its drive.
  std::string disc_build_key;
  std::array<const import::disc::DriveSource*, 2> drive_discs{};
  bool drive_wait = false;
  // Something new may hold a disc (a drive's media changed, a file was picked, the image files changed): the prompt tries again.
  bool disc_source_changed = false;
  std::string source_stamps;
  std::chrono::steady_clock::time_point next_source_check;
  std::chrono::steady_clock::time_point next_drive_scan;
  std::string source_warning;
  platform::Config disc_held;
  std::map<std::filesystem::path, std::pair<std::string, std::vector<std::string>>> unusable_images;
  std::mutex browse_mutex;
  std::optional<std::vector<std::filesystem::path>> browsed_files;

  platform::Window window;
  vfs::Vfs files;
  // The disc backend inside `files` in disc mode (owned by it), else null.
  import::disc::DiscBackend* disc_backend = nullptr;
  vfs::ModManager mods;
  // The engine features of this run (core/features.h): the enabled mods' mod.ini and [Features], resolved once at launch.
  features::Resolved features;
  // The rooms the enabled mods add and each mod's ids for them ([Rooms] in mod.ini), with the per-mod text rows (text\ in a mod):
  // built once at launch with the features (App::init_vfs).
  game::ModRooms mod_rooms;
  // The variables the enabled mods add and each mod's handles for them ([Variables] in mod.ini), built with mod_rooms.
  game::ModVars mod_vars;
  game::TextureDumpJob texture_dump_job;
  game::ModelExportJob model_export_job;

  // ---- rendering --------------------------------------------------------------------------------------------------------------
  render::GpuContext ctx;
  render::SpriteBatch sprites;
  render::MeshPipeline meshes;
  render::Sampler linear;
  render::Texture background;
  render::ImGuiLayer ui;
  // The guide overlay ([Guide]); guide_chord is the pad's LB + RB that shows and hides it.
  render::GuideOverlay guide;
  game::MenuChord guide_chord;
  render::ScreenPass screen_pass;
  bool screen_ok = false;
  // Frames drawn: the screen pass's animation clock (the composite dot crawl).
  u32 screen_tick = 0;
  // Set when the Mods tab changed the mod list: re-apply the art mode after the overlay window.
  bool mods_dirty = false;
  platform::Updater updater;
  platform::SteamClient steam;
  bool steam_allowed = false;
  bool steam_wanted = false;
  game::Achievements achievements;
  // Multiplayer: mp_allowed is false in runs that never connect (--config, OC_QUIET, [Debug] Script); the client is made at the first
  // enable. mp_parties_given: the field holds remote parties (cleared once when multiplayer goes off). mp_labels_shown: this frame's
  // field shows the remote parties' labels (not under a battle, a menu or a movie). mp_stored_persona: the Steam display name stored on
  // this machine, read once. mp_own_side: the side this game sent for the coming versus battle (encode_versus_side).
  bool mp_allowed = false;
  std::string mp_own_side;
  std::unique_ptr<net::MultiplayerClient> mp_client;
  render::MultiplayerUi mp_ui;
  bool mp_parties_given = false;
  bool mp_labels_shown = false;
  std::optional<std::string> mp_stored_persona;
  // The version sent to the server: OpenCross's version and the exe's build identity (battles need both games on the same build), and
  // the battle data fingerprint (gameplay mods or another game version refuse a battle); made at the first connection.
  std::string mp_version;
  std::optional<std::string> mp_battle_data;
  std::chrono::steady_clock::time_point mp_epoch = std::chrono::steady_clock::now();
  // Steam API names and OpenCross achievement ids earned this run; routes read them.
  std::vector<std::string> earned_achievements;
  // OpenCross's own achievements: the rules, the rows the Achievements page shows, the popup, and the profile file (empty: nothing is
  // written).
  game::OcAchievements oc_achievements;
  ui::AchievementList oc_achievement_rows;
  bool oc_achievement_rows_stale = true;
  game::OcAchievementPopup oc_popup;
  std::filesystem::path oc_achievements_file;
  // CrossWalk companion service. Quiet loopback listen stays up so Dual Screen power can reach OpenCross
  // even when [CrossWalk] Enabled defaults off. Top-screen dual behaviour stays gated on the feature.
  std::unique_ptr<::oc::crosswalk::Server> crosswalk_server;
  bool crosswalk_ok = false;
  bool crosswalk_standby_ = false;
  std::uint64_t crosswalk_seq = 0;
  std::chrono::steady_clock::time_point crosswalk_last_publish{};
  // Companion battle backgrounds: the field and the battlefield, each rendered once per battle offscreen.
  // Hold companion field-effect colours until the cast animation finishes.
  std::array<int, 3> held_ring_{{-1, -1, -1}};
  bool held_ring_valid_ = false;
  struct CompanionBackdrop {
    render::RenderTarget target;
    std::vector<std::uint8_t> png;
    std::future<std::vector<std::uint8_t>> job;
    u64 job_battle = 0;
    bool reading = false;
    bool captured = false;
    int gen = 0;
  };
  // 0 = field, 1 = battlefield.
  CompanionBackdrop companion_backdrops_[2];
  u64 companion_backdrop_battle_ = 0;
  u64 companion_backdrop_serial_ = 0;
  bool companion_backdrop_active_ = false;
  void tick_battle_backdrop_capture(const SceneFrame& sf);
  void process_companion_backdrop(int which, u64 serial, std::vector<u8>&& rgba, u32 width, u32 height, render::Rect crop);
  // Last field location for companion info bar during battle (Debug Battle / arena rooms may blank mapName).
  ::oc::crosswalk::LocationSnap last_field_location_;
  bool last_field_location_ok_ = false;
  // On-demand Status model stills for the companion (session RAM only; no disk).
  struct CrosswalkModelStill {
    std::mutex mu;
    std::condition_variable cv;
    struct Pending {
      int char_id = -1;
      int model = 0;
      int weapon_item = 0;
      int weapon_model = 0;
      int weapon_part = -1;
      u32 status = 0;
      bool hd = true;
      bool hurt = false;
      std::string own_model;
      std::string key;
    };
    std::optional<Pending> pending;
    std::unordered_map<std::string, std::vector<std::uint8_t>> png;
    render::RenderTarget target;
    bool target_ok = false;
    u32 session = 1;
    bool bake_failed = false;
  };
  CrosswalkModelStill cw_model_still_;
  // On-demand enemy / bestiary model stills for Foe Info (session RAM only).
  struct CrosswalkEnemyStill {
    std::mutex mu;
    std::condition_variable cv;
    struct Pending {
      int monster = -1;
      int model = -1;
      int weapon_part = -1;
      int weapon_item = 0;
      bool silhouette = false;
      bool hd = true;
      std::string key;
    };
    std::optional<Pending> pending;
    std::unordered_map<std::string, std::vector<std::uint8_t>> png;
    render::RenderTarget target;
    bool target_ok = false;
    bool bake_failed = false;
  };
  CrosswalkEnemyStill cw_enemy_still_;
  bool restart_for_update = false;
  // The launch update check is running; run() shows a toast when it finds a newer release.
  bool update_notice_pending = false;
  render::TexRef background_set;
  // Classic art, [Video] Ps1ResGraphics: the field picture is drawn into the PS1 field buffer size (320 x 224) and scaled up with nearest
  // sampling into RDE's field frame, so models / effects have the pixel size of the 1x backdrops.
  render::RenderTarget field_rt;
  // Control `room`: the whole-room picture's target (samplable depth) and the pan range of the shot asked for this frame.
  render::RenderTarget room_rt;
  struct RoomBounds {
    int x_max = 0, x_min = 0, y_max = 0, y_min = 0;
    // Control `view`: zoom > 0 = the game camera's frame at scroll (x, y) showing zoom times as much room each way, the message windows in
    // it (x_max..y_min unused).
    float zoom = 0, x = 0, y = 0;
  };
  std::optional<RoomBounds> control_room, room_shot_pending;
  render::Sampler nearest;
  render::TexRef field_rt_set;
  // 8F screen ripple: the frame drawn so far is re-drawn warped. Classic PS1-resolution art: the deep part goes into field_rt, the
  // warp + near part into wave_lo_rt (320 x 224); otherwise the deep part into wave_rt (window size), warped into the frame.
  render::RenderTarget wave_lo_rt, wave_rt;
  render::TexRef wave_lo_set, wave_set;
  // [Video] RenderScale: the window-resolution 3D pictures at the scale x the window size (created on first use, follows the size).
  render::RenderTarget scene_rt;
  render::TexRef scene_set;
  // Damage-floor blur (FieldWorld::jolt_view): while it runs the field picture (scene_rt) is also kept in one of two window-sized
  // targets, and the other one (the previous picture) is blended over it at 50 %. jolt_rt[1 - jolt_cur] holds the previous picture when
  // jolt_have is set. Window-sized, whatever the render scale: the transitions allocate nothing of the scene target's size.
  render::RenderTarget jolt_rt[2];
  render::TexRef jolt_set[2] = {};
  // The window size ensure_transition_targets last ran for ahead of a transition.
  u32 transition_w = 0, transition_h = 0;
  int jolt_cur = 0;
  bool jolt_have = false;
  int jolt_last_n = -1;
  // Encounter feed-back pass (sequence ops 3E / 40): the picture of every tick is 50 % blended with the zoomed PREVIOUS OUTPUT, kept
  // here (two window-sized targets, ping-pong). fb_flip_next: the next game tick writes the other target (false inside a strip update:
  // its anchor stays the previous output). fb_have: fb_rt[1 - fb_cur] holds the previous output.
  render::RenderTarget fb_rt[2];
  render::TexRef fb_set[2] = {};
  int fb_cur = 0, fb_last_n = -1;
  bool fb_flip_next = true;
  bool fb_have = false;
  // The hold after the battle-start white clear shows no fresh field picture: the strips keep sampling the last pre-white output.
  render::RenderTarget fb_frozen;
  render::TexRef fb_frozen_set;
  bool fb_frozen_have = false;

  import::Lang lang = import::Lang::En;
  bool sweeping = false;

  // ---- audio ------------------------------------------------------------------------------------------------------------------
  audio::Mixer mixer;
  std::unique_ptr<audio::VoicePlayer> voice_player;
  audio::LogSfx log_sfx;
  audio::SfxBank sfx_bank;
  audio::AkaoSfx akao_sfx{&mixer, &sfx_bank};
  bool sfx_ok = false;
  audio::Sfx* sfx_sink = nullptr;
  std::function<void(int)> ui_sfx;

  // ---- scripted input ---------------------------------------------------------------------------------------------------------
  game::Route route;
  game::InputReplayer replayer;
  game::InputRecorder recorder;
  bool routing = false;
  bool replaying = false;
  std::filesystem::path shots_dir;
  std::optional<game::FlowState> flow_start;
  bool flow_enabled = true;
  std::string dev_room;

  // ---- game data, flow, saves -------------------------------------------------------------------------------------------------
  data::GameTables tables;
  bool tables_ok = false;
  // The language tables of the battle's character names.
  import::LangTables name_tables;
  data::CharNames char_names();
  game::GameFlow flow;
  bool flow_ready = false;
  save::SaveDat save_dat;
  bool have_save_dat = false;
  // The OpenCross save page (folder OpenCross next to save.dat).
  save::OcSaves oc_saves;
  // What the record pages show; written only by a run with the player's own ini (a --config run keeps it in memory).
  save::Collection collection;
  // The room-script scan the record pages read (treasure, recruitment, where enemies appear), run in the background once the OpenCross menu
  // is on.
  game::ScanService scan_service;
  // The randomizer (features::kRandomizer): the settings in force, the pools read from the scan and the tables, the plan built from both.
  game::randomizer::Settings randomizer_settings;
  std::optional<game::randomizer::Pools> randomizer_pools;
  std::optional<game::randomizer::Plan> randomizer_plan;
  // What the Characters, Elements, Key items and Treasure pages know from that scan (game/records_info.h).
  std::optional<ui::RecordsInfo> records_info;
  // The dialogue log: the logged messages and their window (dialogue_log_open: shown over the field); dialogue_log_hooked = the field
  // and battle hooks are installed; dialogue_log_chord = RB + Back were both down last frame; the held direction's repeat count; the
  // voice files a replay still has to play; dialogue_log_keys = the keyboard was used last (the window draws key caps, else pad glyphs).
  save::DialogueLog dialogue_log;
  ui::DialogueLogView dialogue_log_view;
  bool dialogue_log_view_ok = false;
  bool dialogue_log_open = false;
  bool dialogue_log_hooked = false;
  bool dialogue_log_chord = false;
  int dialogue_log_held = 0;
  std::vector<std::string> dialogue_log_replay;
  bool dialogue_log_keys = false;
  std::filesystem::path save_path;
  save::ExtHost ext_host;
  game::Autosave autosave;

  // ---- menus and screens ------------------------------------------------------------------------------------------------------
  render::TextBatch menu_text;
  // Disc mode's "insert disc" screen.
  ui::DiscPrompt disc_prompt;
  bool disc_prompt_ok = false;
  // [Video] Ps1ResUi: the PS1-resolution target of the battle HUD / results / pause screen / field windows (any art mode).
  ui::LowRes ps1_ui;
  ui::MainMenu menu;
  ui::ShopScreen shop;
  ui::StatusModelView status_model{meshes, files};
  // Separate instance so CrossWalk still bakes do not fight the live Status menu pose/tick state.
  ui::StatusModelView crosswalk_status_model{meshes, files};
  ui::EnemyModelLibrary enemy_models{meshes, files};
  ui::KeyItemPopup key_popup;
  // FieldWorld::room_loads() when the key-item list opened.
  u64 key_popup_room = 0;
  ui::PauseScreen pause_screen;
  bool pause_ok = false;
  // The choice after a wipe (Retry battle).
  ui::RetryPrompt retry_prompt;
  // RDE's feature icons and the hotkeys / pad buttons of its play-time toggles.
  ui::FeatureIcons feature_icons;
  bool feature_icons_ok = false;
  game::RdeHotkeys rde_hotkeys;
  game::MenuChord menu_chord;
  // Pad buttons / axes held while the settings window was open: hidden from the game until let go.
  platform::PadRemap pad_remap;
  std::array<bool, platform::Input::kButtons> settings_held_buttons{};
  std::array<bool, platform::Input::kAxes> settings_held_axes{};
  // The pad's Start press that may still open the settings window (held long enough) or the pause screen (released before), and when it
  // went down; start_tap = this frame released it early (the pause screen's Start).
  bool start_held = false, start_tap = false;
  // The left stick's d-pad directions of the previous advance() (platform::stick_to_dpad).
  std::array<bool, 4> stick_dpad{};
  u64 start_down_ms = 0;
  // The fullscreen mode Alt+Enter returns to from the window: the last one this session used (the ini's at start), else borderless.
  platform::WindowMode last_fullscreen = platform::WindowMode::Borderless;
  game::SlowFieldCycle slow_field_cycle;
  // RDE's HD "Home / Another World" name over the world maps.
  ui::WorldName world_name;
  bool world_name_ok = false;
  ui::PartyScreen party_screen;
  bool party_ok = false;
  // The Grand Slam monster picker (FE 75 + FE 61) and its creature models.
  ui::MonsterPickScreen monster_picker;
  ui::PickerModelView picker_models{meshes, files};
  bool monster_picker_ok = false;
  bool menu_ok = false, shop_ok = false, key_popup_ok = false;

  // ---- the field, battles, the title ------------------------------------------------------------------------------------------
  game::FieldWorld world;
  bool world_ok = false;
  game::BattleView battle;
  // The Elements page's spell, a battle view of its own.
  game::SpellPreview spell_preview;
  // battle_ok: [Debug] Battle, the battle view runs alone; battle_ready: BattleView initialised (tables loaded); battle_in_field: a
  // field encounter is being fought.
  bool battle_ok = false;
  bool battle_ready = false;
  bool battle_in_field = false;
  game::BattleResults results;
  bool results_ok = false;
  // results_shown: the standalone [Debug] Battle opens the screen once; battle_scene: scene of the running field encounter.
  bool results_shown = false;
  int battle_scene = -1;
  // The running field battle is a story fight: started by C9 BATTLE_200 (BattleRequest::story), not by A3 BATTLE.
  bool battle_story = false;
  // [Debug] SkipBattles: the battles this controlled run skipped so far (the next takes that index of the list); a restart clears it.
  size_t skipped_battles = 0;
  // The randomizer's tuning of the running field encounter (a retry starts the same scene with it).
  std::array<battle::EnemyTuning, 3> battle_tuning{};
  game::TitleBackdrop title_bd;
  // The field tick the title scene began at.
  u64 title_scene_tick0 = 0;
  // Routes count sequence starts (an art switch must not restart the title sequence).
  u64 title_plays = 0;
  std::string title_seq;
  size_t sweep_first = 0;
  std::vector<std::string> sweep_rooms;

  // ---- the main loop ----------------------------------------------------------------------------------------------------------
  platform::Input input;
  platform::FrameTimer timer;
  platform::FixedStep stepper;
  double frame_dt = 0.0;
  platform::FixedStep::Result step{0, 0.0f};
  // RDE's fast / slow modes speed only the field loop and the battle loop (run(), per route tick; off in replays): the field ticks on its
  // own stepper at field_factor, the battle advances by battle_factor times the frame time; everything else keeps the real step.
  struct LoopSpeed {
    // ran: this frame ran the field or the battle loop.
    bool on = false, ran = false;
    float field_factor = 1.0f, battle_factor = 1.0f;
    platform::FixedStep::Result field{0, 0.0f};
  };
  platform::FixedStep field_stepper;
  LoopSpeed loop_speed;
  bool screenshot_pending = false;
  u64 screenshot_tick = 0;
  const char* screenshot_name = "screenshot.png";
  size_t sweep_idx = 0, sweep_failed = 0, sweep_layer_problems = 0, sweep_npc_rooms = 0;
  bool exit_when_idle = false;
  int exit_countdown = 0;
  u64 frame_count = 0;
  // 60 Hz frames advanced so far (advance's dt x 60: real time, one per route step), the clock of RDE's per-frame screen fades
  // (world name, room cards); fast and slow mode do not change it.
  double screen_clock = 0.0;
  bool quit_requested = false;
  bool restart_requested = false;
  // [Video] Widescreen: the extra layer columns of this frame's picture, and the columns the HUD / menus spread out by.
  float wide_extra = 0.0f;
  float hud_cols = 0.0f;

  // ---- overlays driven from the field: FMV, main menu, shops ------------------------------------------------------------------
  movie::Player movie_player;
  // movie_fade: the request's flag 8 (movie::held_frame_alpha); the last frame fades out over the resumed field, else it is held.
  bool movie_open = false, movie_fade = false;
  bool menu_from_script = false, shop_open = false;
  // Script screen (name entry or shop) that opens once the menu-open fade-out is over.
  std::optional<game::FieldWorld::MenuRequest> screen_after_fade;
  int battle_flags = 0;
  u32 battle_counter = 0;
  // Routes count field battles started (an art switch must not restart a battle).
  u64 battle_starts = 0;
  // The Debug tab's battle / room / party / cast / script tools; using one disables saving for the session.
  game::DebugTools debug_tools;
  std::optional<FieldBattleArgs> fb_args;
  bool fb_prefetched = false;
  // battle_warmed: BattleView::warm_up is done; fb_req_frames: frames since the encounter request (the load starts a few frames later).
  bool battle_warmed = false;
  int fb_req_frames = 0;
  // A flow action whose room load waits for its movie (New Game: a02koryu, then opn_a01i).
  game::FlowAction deferred_flow;
  bool deferred_flow_set = false;

  // ---- routes -----------------------------------------------------------------------------------------------------------------
  game::RouteState rstate;
  u64 route_tick = 0;
  // A controlled battle run's presented action (BattleView::action_phase) as of the last route step, and the route tick its phase left
  // none (btrace reports it: the action begins a tick or so before the route's `cast` line sees it begun).
  int act_phase = 0;
  u64 act_begun = 0;
  // [Debug] ForceBranches as the VM reads it (control_apply_debug_keys).
  std::unordered_map<u32, u32> forced_branches;
  int exit_code = 0;
  bool route_finished = false;
  // Controlled run: the command lines read from stdin (a reader thread fills `control_inbox`), the tick asked for (-1 = none), the
  // file its frame goes to, whether the frame capture is on its way, and the host's quit.
  bool controlled = false;
  std::shared_ptr<ControlInbox> control_inbox;
  long long control_target = -1;
  std::filesystem::path control_frame_file;
  bool control_capture_pending = false;
  // [Debug] ControlDepth and the device can read the depth back: each frame comes with <frame file>.depth.
  bool control_depth = false;
  // Control `camera`: the colour a `view` picture is cleared to while the run draws through its own camera (no background layers).
  float control_backdrop[4] = {0.0f, 0.0f, 0.0f, 1.0f};
  // Control `stage 0`: the colour a standalone battle is cleared to while its stage is not drawn.
  float stage_backdrop[3] = {0.0f, 0.0f, 0.0f};
  // Control `anim` playing: the entity, the animation id it goes back to (-1 = its automatic clip), the ticks shown so far and at least,
  // and the room load it was asked in (another room's entity of that number is someone else).
  struct ControlAnim {
    int ent = -1, idle = -1, ticks = 0, min_ticks = 0;
    u64 room_load = 0;
  };
  std::optional<ControlAnim> control_anim_playing;

  // ---- debugging --------------------------------------------------------------------------------------------------------------
  // A field room is shown this frame (the Debug tab's field sections).
  bool debug_field = false;
  platform::FrameLimiter limiter;
  // OC_FRAMETIME logs the wall time of main-loop iterations over 20 ms while a field -> battle hand-over is running; a value starting
  // with 2 logs every iteration.
  bool frametime_log = false;
  std::chrono::steady_clock::time_point ft_prev;
  u64 ft_frame = 0;
};

// A 4:3 screen (results, pause) drawn on the 1280 x 960 canvas into a 320 x 240 target and scaled up nearest into the canvas rectangle.
template <typename Draw>
bool App::ps1_pass_43(const render::Frame& frame, float vw, float vh, render::TextBatch* tb, Draw&& draw) {
  static constexpr ui::Ps1Display kD{320, 240, "lowres 4:3 320x240"};
  if (!ps1_ui.ready()) ps1_ui.init(ctx, sprites);
  render::Frame lf;
  if (!ps1_ui.begin(frame, kD, tb, lf)) return false;
  draw(lf);
  ps1_ui.end(frame, vw, vh);
  return true;
}

// The widescreen picture frame's UI (battle HUD, field windows): a (320 + 2 e) x 240 target, e = render::wide_extra() columns per side
// (the 240-row frame: picture rows 2..238 line up with the field / battle picture), scaled up nearest into Letterbox::wide(vw, vh, e)'s
// rectangle. `draw` gets the target's frame, its pixel size and a Letterbox::identity(1280 + 8 e, 960, 4) for canvas-unit drawers.
template <typename Draw>
bool App::ps1_pass_wide(const render::Frame& frame, float vw, float vh, render::TextBatch* tb, Draw&& draw) {
  const float extra = render::wide_extra();
  const u32 tw = static_cast<u32>(std::lround(render::kLayerW + 2.0f * extra));
  char tag[40];
  std::snprintf(tag, sizeof tag, "lowres ui %ux240", tw);
  // Ps1Display keeps the pointer (OC_LOWRES_LOG): one string per width.
  static std::string tag_store;
  tag_store = tag;
  const ui::Ps1Display display{tw, 240, tag_store.c_str()};
  if (!ps1_ui.ready()) ps1_ui.init(ctx, sprites);
  const float cw = 1280.0f + 8.0f * extra;
  render::Frame lf;
  if (!ps1_ui.begin(frame, display, tb, lf, cw, 960.0f)) return false;
  draw(lf, static_cast<float>(tw), 240.0f, render::Letterbox::identity(cw, 960.0f, 4.0f));
  const render::Letterbox wide = render::Letterbox::wide(vw, vh, extra);
  const render::Letterbox::Rect dst{wide.left(), wide.oy, wide.width(), render::kLayerH * wide.scale};
  ps1_ui.end(frame, vw, vh, &dst);
  return true;
}

}  // namespace oc::app
