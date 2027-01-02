#pragma once
// Battle presentation: the stage, the party and enemy models, the HUD and the command menu on top of the headless battle::Battle.
//
// Usage:
//   BattleView view;  view.init(ctx, vfs, sprites, meshes, tables, mixer);  view.start(scene_id, {});
//   per frame:        view.update(dt, input);   ... ctx.begin_frame(frame) ...  view.draw(frame);
// update() runs the 60 Hz visual tick (interpolated at draw time). The rules run only when the player confirms a command
// (Battle::apply also runs the enemy turns): the ActionEvents they produce are queued and replayed by the animation-sequence scripts
// of the models (battle_seq.h: approach, attack, hit reaction, return), so HP, numbers and KOs change at the moment the script says.
//
// Space: the stage is y up in model units; skinned models (y down in their own space) are mirrored with S(1,-1,1).
// Camera: BattleCamera (battle_camera.h) plays the stage's intro sequence, then the "zen0" command shot, and the per-action shots;
// drawn into the field's picture frame (320 x 224 buffer, Letterbox::field; see picture()). HUD: 1280x960 canvas scaled into the 4:3 letterbox.
//
// The implementation is split by concern: battle_view.cpp (setup and loading), battle_model_cache.cpp (unit / weapon model loading),
// battle_view_camera.cpp (camera basis, tick), battle_view_hud.cpp (HUD art and the draw-op list), battle_view_draw.cpp (frame drawing),
// battle_view_action.cpp (the real-time command flow), battle_view_script.cpp (the battle-script stream and message window),
// battle_view_units.cpp (unit scripts, movement, hits), battle_view_sequence.cpp (action playback and the finish), battle_view_anchor.cpp
// (camera reference points, audit), battle_view_anm.cpp (anmseq emitters), battle_view_pseudo.cpp (the effect pack's pseudo-actor),
// battle_view_fx*.cpp (element effect packs: scene, cast, state, lights, skin, draw), battle_view_ui.cpp (menus / HUD),
// battle_view_trail.cpp (weapon trails and per-unit model state), battle_transition.cpp (the field -> battle swirl), battle_view_versus.cpp
// (a versus battle: the perspective, the turn, the other side's commands).
#include <array>
#include <chrono>
#include <deque>
#include <map>
#include <functional>
#include <future>
#include <memory>
#include <optional>
#include <random>
#include <string>
#include <unordered_map>
#include <vector>

#include "assets/battle_stage.h"
#include "audio/mixer.h"
#include "battle/battle.h"
#include "battle/pac_vm.h"
#include "data/tables.h"
#include "game/actor.h"
#include "game/battle/battle_audio.h"
#include "game/battle/battle_audit.h"
#include "game/battle/battle_camera.h"
#include "game/battle/battle_model_cache.h"
#include "game/battle/battle_numbers.h"
#include "game/battle/battle_spell_lights.h"
#include "game/battle/battle_fx.h"
#include "game/battle/battle_fx_textures.h"
#include "game/battle/cast_header.h"
#include "game/battle/hud_rules.h"
#include "game/battle/hud_sheets.h"
#include "game/battle/float_text.h"
#include "game/disc_index.h"
#include "game/effects/gpu_effects.h"
#include "game/effects/light_extract.h"
#include "import/battle_hud.h"
#include "import/text.h"
#include "render/particles.h"
#include "game/battle/battle_pose.h"
#include "game/battle/battle_seq.h"
#include "platform/window.h"
#include "render/camera.h"
#include "render/mesh_pipeline.h"
#include "render/post_fx.h"
#include "render/sprite_batch.h"
#include "render/render_target.h"
#include "render/stage_pipeline.h"
#include "save/dialogue_log.h"
#include "game/battle/stage_scene.h"
#include "game/battle/versus_link.h"
#include "import/text.h"
#include "render/text_batch.h"
#include "ui/description_text.h"
#include "ui/ps1_font.h"
#include "ui/scroll_text.h"
#include "vfs/vfs.h"

namespace oc::game {

class BattleView {
 public:
  BattleView();
  ~BattleView();
  BattleView(const BattleView&) = delete;
  BattleView& operator=(const BattleView&) = delete;

  // `tables` and `mixer` (optional) must outlive the view. The mixer plays the battle theme (when the field did not keep its music)
  // and the sound effects. hud = false (the spell preview): no battle scripts, HUD art or HUD fonts are read.
  bool init(render::GpuContext& ctx, const vfs::Vfs& vfs, render::SpriteBatch& sprites, render::MeshPipeline& meshes,
            const data::GameTables& tables, audio::Mixer* mixer = nullptr, bool hud = true);
  // Waits for the GPU; also called by the destructor.
  void shutdown();

  // Loads the scene's stage (battle/bg/bg_NN) and models and starts the rules. `party` empty = Serge, Kid, Harle.
  bool start(int scene_id, std::vector<battle::PartyMember> party = {});
  // A versus battle (rules/versus.md): both sides as exchanged, the shared seed, the side this game plays (0 = A), side A's opening stamina
  // and the battlefield.
  struct VersusSetup {
    u32 seed = 0;
    battle::VersusSide side_a, side_b;
    int local_side = 0;
    int opening_stamina = battle::kVersusOpeningStamina;
    int battlefield = -1;
    // The other player's name ("<name>'s turn").
    std::string opponent;
  };
  // What the field hands over with a battle: NG+, the party's growth state and the bench (for a star-up), and the BATTLE opcode flags.
  struct StartOptions {
    bool ng_plus = false;
    bool gold_bonus = false;
    battle::GrowthState growth;
    std::vector<battle::PartyMember> bench;
    // The Dopplegang pool bits.
    std::array<u16, 16> dopple_mask{};
    // The save's variables 0x3D0..0x3DE (battle::BattleOptions::saved_vars).
    std::array<u16, 8> saved_vars{};
    // Van's piggy-bank savings (script variable 0x176).
    int piggy_bank = 0;
    // The Grand Slam picks: monster records of the party slots in a monster-party scene (battle::BattleOptions::monster_party).
    std::array<int, 3> monster_party{-1, -1, -1};
    // The Lynx duel: the character the third enemy becomes (battle::BattleOptions::duel_third).
    int duel_third = -1;
    std::vector<std::string> duel_names;
    int duel_relief = -1;
    // Party swap (battle::BattleOptions::party_swap / swap_reserve).
    bool party_swap = false;
    std::vector<int> swap_reserve;
    // The randomizer's drop table and enemy tuning (battle::BattleOptions::drops / enemy_tuning).
    std::shared_ptr<const std::vector<data::DropRow>> drops;
    std::array<battle::EnemyTuning, 3> enemy_tuning{};
    // The Floating text addon: where each kind shows (bfloat::Place by bfloat::Kind); all off = the game as shipped.
    std::array<u8, bfloat::kKindCount> float_text{};
    // The Floating text addon: the game's status message is left out when a label says the same (bfloat::label_covers_message).
    bool hide_status_messages = false;
    // The Floating text addon: a steal's message is left out when the Steals label shows for the target (the miss pop of a failed or
    // empty steal is then that label, faded).
    bool hide_steal_messages = false;
    // The Floating text addon: a colour seal's message is left out when its Seals label says the same.
    bool hide_seal_messages = false;
    // The Floating text addon: a guard effect's message (Negate Physical / Magic) is left out when its label says the same.
    bool hide_guard_messages = false;
    // The Floating text addon: each tone's colour, 0x00BBGGRR (bfloat::Tone).
    std::array<u32, bfloat::kToneCount> float_tones = bfloat::kToneColour;
    // The battle id word: an encounter id < 0x200, or scene + 0x200 for a scene started directly; -1 = scene + 0x200.
    int battle_id = -1;
    // The battlefield operand (stage bg_NN); -1: the scene record's default.
    int battlefield = -1;
    // The stage intro plays live for the load's ticks (kBtlinitLoadTicks) before the party intro, not fast-forwarded by the load: what a
    // field battle shows under the RDE hand-over, without the hand-over ([Debug] BattleIntroLive, a stage preview).
    bool intro_live = false;
    // 1 keep the field music, 2 losable (a wipe is not game over), 4 dragoon disguise (every PC except Poshul / Mojo uses model 0x3B),
    // 0x10 no victory music, 0x20 the field restarts no music after the battle (host side).
    int flags = 0;
    // A versus battle (VersusSetup): the scene given to start() only lends its stage spots; its enemies and script take no part, and the
    // party argument is not used.
    std::optional<VersusSetup> versus;
  };
  bool start(int scene_id, std::vector<battle::PartyMember> party, const StartOptions& opt);
  // start() in slices. The host calls begin_load() once the field hands over (the swirl / the frozen hold), then load_step() every frame
  // (a time budget in ms; at least one step), and start() with the same scene finishes in a few ms instead of loading everything on the
  // take-over frame. prefetch_fonts() reads the two ~190 MB JP fonts on a worker thread (call it as soon as the encounter is requested).
  bool begin_load(int scene_id, std::vector<battle::PartyMember> party, const StartOptions& opt);
  // True when the load is complete.
  bool load_step(double budget_ms);
  bool prepare_fx_targets(u32 w, u32 h);
  bool load_complete() const { return !load_ || load_->done; }
  bool loading() const { return load_ && !load_->done; }
  void prefetch_fonts();
  // Effects-library init + JP font prefetch on worker threads (host: at title / room load; begin_load repeats it as a fallback).
  void warm_up();
  // [Video] Filter: bilinear or nearest sampling of the battle 3D (stage objects, units, weapons). Until the host calls it the art mode
  // decides (HD bilinear, original nearest).
  void set_texture_filter(bool linear) { linear_filter_ = linear ? 1 : 0; }
  // [Video] WideHud: layer columns per side the HUD edge groups move out by.
  void set_wide_hud_columns(float columns) { wide_hud_cols_ = std::max(0.0f, columns); }
  // [Enhancements] Lighting (smooth floor darkening, spell lights).
  void set_smooth_fog(bool on) { stage_pipe_.set_smooth_fog(on); }
  void set_spell_lights(bool on) {
    spell_lights_shown_ = on;
    spell_.lights_on = spell_lights_shown_ || spell_rim_;
  }
  // [Shaders] Characters / Outlines / Rim: the shading of the units and their weapons. spell_rim: the rim takes the running spell's
  // light colour (the spell lights are then worked out even without [Enhancements] Lighting, but light nothing); cast_tint: a caster glows
  // in its element's colour while the cast runs.
  void set_character_shading(render::CharacterShading shading, bool spell_rim, bool cast_tint) {
    character_shading_ = shading;
    spell_rim_ = spell_rim;
    cast_tint_ = cast_tint;
    spell_.lights_on = spell_lights_shown_ || spell_rim_;
  }
  // [Shaders] Ssao / DepthOfField: the post-processing of the battle 3D picture (render/post_fx.h); both off releases its images.
  // ao_range, focus_range, blur_strength: SsaoRange, DofFocusRange, DofStrength (PostFxView).
  void set_post_fx(bool ssao, bool dof, float ao_range, float focus_range, float blur_strength) {
    ssao_ = ssao;
    dof_ = dof;
    post_fx_ao_range_ = ao_range;
    post_fx_focus_range_ = focus_range;
    post_fx_blur_strength_ = blur_strength;
    if (!ssao && !dof) post_fx_.destroy();
  }
  // force: rebuild even if `hd` is unchanged (HD <-> Modded). HD: large_font_*; original: small_font_* (the HUD art is RDE's in both modes).
  void set_art_mode(bool hd, bool force = false);
  // Element descriptions (sysmes 0x1A rows) of the element menu.
  void set_language(import::Lang lang) { lang_ = lang; }
  bool set_bgm_remastered(bool on) { return audio_.set_remastered(on); }
  // [Debug] BattleAuto: every turn the first ready PC attacks the first enemy with a fierce hit (chain of one), and the result page and
  // battle-script message windows confirm themselves (headless runs).
  void set_auto(bool on) { auto_ = auto_confirm_ = on; }
  // Cheats "Auto battle" (RDE F5): the command picks only; the results page and message windows stay manual. Call after set_auto each frame.
  // Off in a versus battle, where set_auto lets the random legal player command this game's side.
  void set_auto_commands(bool on) { auto_ = auto_ || (on && !versus_); }
  // A versus battle: the other side's commands come from `link` and this game's go to it (versus_link.h); it must outlive the battle.
  // Set before start(). Without a link the other side never acts.
  void set_versus_link(VersusLink* link) { versus_link_ = link; }
  bool versus() const { return versus_; }
  // How a finished versus battle ended for this game's player: Void = no result (the games fell out of step, or the other game is gone).
  enum class VersusResult { None, Won, Lost, Draw, Void };
  VersusResult versus_result() const { return versus_result_; }
  // The Victory / Defeat / Draw plate is up (it replaces the results screen).
  bool versus_plate() const { return versus_ && ui_ == Ui::Result; }
  // Route vocabulary (`assert battle plate`): the word of the plate the last versus battle showed, "" = none.
  std::string route_plate() const;
  // The versus turn banner the host draws over the battle (in the game's language); own = this game's side holds the turn. None outside a
  // running versus battle.
  struct VersusBanner {
    std::string text;
    bool own = false;
  };
  std::optional<VersusBanner> versus_banner() const;
  // Settings rows "Cursor Position" and "Accuracy Selection", pushed by the host every frame.
  void set_menu_options(bool cursor_memory, bool auto_accuracy) { cursor_memory_ = cursor_memory, auto_accuracy_ = auto_accuracy; }
  // Detail panel tweaks (feature kDetailedDescriptions): the element menu's description window reflows and scrolls its text.
  void set_description_options(const ui::DescriptionOptions& options) { desc_ = options; }
  // Dev: skip the intro and open a menu as soon as a PC can act (1 element grid, 2 attack chain, 3 element grid -> target selection, 4 cast an element, 5 run, 6 wipe the party).
  void debug_ui(int mode) { debug_ui_ = mode; }
  // Dev hooks that config.* can wire ([Debug] BattleCast=<element id>, BattleFx=0/1).
  struct Debug {
    // > 0: skip the intro and let the first PC cast this element on the first enemy as soon as the view ticks.
    int cast_element = 0;
    // false: element casts use the generic path (no effect packs).
    bool effects = true;
    // cast_element: the first enemy casts it on the first PC (instead of PC 0 on the first enemy).
    bool enemy_cast = false;
    // >= 0: skip the intro, the lead PC attacks the first enemy with this strength (0 weak, 1 medium, 2 heavy).
    int weapon = -1;
    // Camera overlay: active shot, eye / target, axis gizmo at each unit (F9 toggles it at run time); overlay_key: F3 toggles it too
    // (ocbattleview only: in the game F3 is RDE's encounters-off key).
    bool overlay = false;
    bool overlay_key = false;
    // Both >= 0 with cast_element: that unit casts it on that unit (Debug tab; an all-targets element hits that side).
    int cast_actor = -1, cast_target = -1;
    // The PC unit that casts cast_element (without cast_actor) and makes the weapon attack.
    int lead = 0;
    // The next start() runs without the scene's battle script (Debug tab: replaced enemies do not match the script's units).
    bool no_script = false;
    // Debug tab: Battle::set_invincible, applied at the start and every tick.
    bool inv_party = false, inv_enemies = false;
  };
  void set_debug(const Debug& debug) { dbg_ = debug; }
  // [Debug] Showcase: the next start() puts every playable character on the stage in its battle stance and hides the battle's units.
  void set_showcase(bool on) { showcase_on_ = on; }
  // The OpenCross menu's spell view (battle_view_preview.cpp). set_preview(element) before start(): the battle runs without its script,
  // both sides invincible, the lead PC casts `element` as soon as the view ticks and again kPreviewGap seconds after each cast has ended;
  // the units, their shadows, the stage and the HUD are not drawn. 0 = an ordinary battle.
  void set_preview(int element);
  // A preview battle that is not presenting a cast takes `element` for its next cast, which starts at once; false (nothing changed) while
  // a cast is running.
  bool preview_recast(int element);
  // The window rectangle `rect`: black, and with `scene` the effects of the preview battle, drawn in a target of the rectangle's size
  // (nothing reaches outside it) whose rows the battle picture fills, its column 160 at the centre.
  void draw_preview(const render::Frame& frame, const render::Rect& rect, bool scene);
  const Debug& debug() const { return dbg_; }
  // Route vocabulary (`cast`, `attack`, `wait battle idle`): the harness actions (Debug cast_element / weapon) begun since start(), and
  // whether the view is idle: past the intro and the spawn scripts, no action, event, script window or menu hand-over running and no
  // harness action waiting; the point where a command menu would take over.
  int debug_actions() const { return debug_actions_; }
  // The presented action's phase (0 = none; then approach, hit, return, cast, release, run, swap, settle): an action runs from the tick
  // its phase leaves none to the tick it is none again, its pre-roll and the settle (the hit reactions and numbers) included.
  int action_phase() const { return static_cast<int>(act_.phase); }
  static const char* action_phase_name(int phase);
  bool route_idle() const;
  // A controlled run's `btrace`: from now on (null = off) every anmseq op any unit runs, every effect-sequence command and every camera
  // select is appended to `lines` as text, with `tick` (the caller's counter) as its time:
  //   a <tick> <unit> <table> <pc> <word>...   unit 0-8, 9 = the pack's pseudo-actor, -1 other; table = pack:<tag> / pack:anim /
  //                                            s5:<model> / atk:<model> / own / ?; pc = the op's word index in that table
  //   s <tick> <sequence> <offset> <op> <hex bytes after the 4-byte prefix>   offset = the command's byte offset in its sequence
  //   c <tick> <shot>
  void set_route_trace(std::vector<std::string>* lines, const u64* tick);
  // Camera shots selected so far (BattleCamera::selects).
  int camera_selects() const { return camera_.selects(); }
  const std::string& camera_shot() const { return camera_.shot_name(); }
  // The camera's pose at the end of the last tick (stage world, y up): a tool comparing it with a recording of the game.
  CamPose camera_pose() const { return camera_.pose(1.0f); }
  // Wide command / overview shot (`zen0`) for companion empty-arena capture. False when the stage has no zen0.
  bool companion_zen0_pose(CamPose& out) const { return camera_.key_pose("zen0", out); }
  // Ring home X (stage space) for unit `i` — companion sorts foe cards left→right.
  // The value is the unit's home place in the menu camera's view space (larger = further right on screen, the order the target ring walks), kept
  // from the last tick a command menu was up so a moving battle camera never reshuffles the cards; the stage X until a menu has been up.
  float companion_unit_home_x(int i) const;
  // True when the unit is script-/FX-hidden or not yet placed (companion should omit enemy cards until summoned).
  bool companion_unit_hidden(int i) const;
  // True while a top-screen HP damage/heal number (CallDamage pop) is flying for `unit`.
  bool companion_hp_float_visible(int unit) const;
  // A unit's place on the floor (x, z; false: no such unit shown), for the same comparisons.
  bool unit_place(int unit, float& x, float& z) const {
    if (!battle_ || unit < 0 || unit >= battle::kUnits || static_cast<size_t>(unit) >= vis_.size() || !bunit(unit).present) return false;
    x = vis_[static_cast<size_t>(unit)].x, z = vis_[static_cast<size_t>(unit)].z;
    return true;
  }
  // Effect state for tools / tests.
  bool fx_active() const { return fx_ != nullptr; }
  // Effect casts since start() (each run's seed is 1 + the casts before it).
  int fx_casts() const { return fx_casts_; }

  void update(float dt, const platform::Input& in);
  // Pause screen over the battle: update() returns at once (no sim ticks, no effect ticks, no UI time), the draw shows the last tick's
  // state at interpolation alpha 1.
  void set_paused(bool on) { paused_ = on; if (on) alpha_ = 1.0f; }
  bool paused() const { return paused_; }
  // RDE: the pad's Select held during a cast hides the HUD, menus and windows (the damage digits stay). Pushed by the host every frame.
  void set_select_held(bool held) { select_held_ = held; }
  // [Enhancements] AutoHideCastHud: the same hiding during every cast, without Select, but the cast header stays a moment so the spell is named.
  void set_autohide_cast(bool on) { autohide_cast_ = on; }
  // [Game] PartyHpBars: an HP bar on each party panel; [Game] BarChangeFlash: the HP and stamina bars show each change in red / green first.
  void set_bar_options(bool party_hp_bars, bool change_flash) { party_hp_bars_ = party_hp_bars, bar_flash_ = change_flash; }
  // CrossWalk Battle UI Bottom Screen Only: hide the top battle HUD except cast plates, floaters and camera tips.
  void set_hide_battle_ui(bool on) { hide_battle_ui_ = on; }
  // CrossWalk: a companion is connected with the feature on. Off, the battle runs as stock and drops any queued companion input.
  void set_companion_active(bool on) {
    companion_active_ = on;
    if (!on) companion_row_ = companion_retarget_ = -1, companion_ok_ = false;
  }
  // The [Cheats] EnemyHpBars and EnemyColours "defeated" modes: whether the enemy kind with this monster.bin record has been defeated before
  // (the collection); the default answers no, so those modes show nothing until the host sets one.
  void set_enemy_defeated_query(std::function<bool(int monster_id)> query) { enemy_defeated_ = std::move(query); }
  // [Game] OpenCrossMenu: `hook` receives each battle-script message of the event window (a story line; not the system plate) once its
  // window has closed: its pages as shown, the speaker its first line names and the voice files that played. Empty = nothing gathered.
  void set_story_log(std::function<void(save::DialogueEntry)> hook) { story_log_ = std::move(hook); }
  // A controlled run's `hud 0`: no HUD / menus / windows at all (the damage digits stay), for an editor's bare picture of an action.
  void set_hud_hidden(bool on) { hud_hidden_ = on; }
  // A controlled run's Control `camera` (an editor previewing effects on a stage): the picture drawn through `pose` (y-up stage world, as a
  // shot's) instead of the shot's, the battle going on underneath; `hide_units`: the units and their shadows not drawn (the stage and
  // the effects alone). nullopt: the battle's own camera again.
  void set_control_camera(const std::optional<CamPose>& pose, bool hide_units) {
    control_pose_ = pose;
    hide_units_ = pose && hide_units;
  }
  bool control_camera() const { return control_pose_.has_value(); }
  // Companion background: the wide stage view with every character and shadow, without the HUD or the entry transition.
  // The caller draws the normal scene afterwards, which restores the battle's own camera.
  void draw_companion_snapshot(const render::Frame& frame);
  bool companion_snapshot_ready() const;
  // Control `xform` in a battle: the stage's named emitters drawn moved (StageScene::set_draw_xform).
  void set_stage_xform(std::optional<effects::DrawXform> xform) { stage_scene_.set_draw_xform(std::move(xform)); }
  // Control `grid` in a battle: the floor grid drawn with the stage's effects (StageScene::set_debug_grid).
  void set_stage_grid(std::optional<effects::FloorGrid> grid) { stage_scene_.set_debug_grid(grid); }
  // Control `stage 0` / `stage 1`: the stage not drawn / drawn again (StageScene::set_hidden), for an editor's bare view of an action.
  void set_stage_hidden(bool on) { stage_scene_.set_hidden(on); }
  bool stage_hidden() const { return stage_scene_.hidden(); }
  // Control `replay` in a battle: the named stage emitters played again from their start.
  int replay_stage_effects(const std::vector<std::string>& names) { return stage_scene_.replay(names); }
  // Control `fxmem` in a battle: the stage emitters' arena use (null before the stage loads).
  const effects::EmitterSystem* stage_emitters() { return stage_scene_.emitters(); }
  // Route `set battle hp`: unit `unit`'s HP now (`percent`: of its max HP), 1 .. max; false without a battle or a unit there.
  bool debug_set_hp(int unit, int value, bool percent) {
    if (!battle_ || unit < 0 || unit >= battle::kUnits || !bunit(unit).present) return false;
    battle::Unit& target = bunit_mut(unit);
    target.hp = std::clamp(percent ? target.max_hp * value / 100 : value, 1, std::max(1, target.max_hp));
    return true;
  }
  // [Enhancements] RetainBattleScenery: the stage's `bti0` layer is not stopped when the intro ends (nor by a pack's op 0x60).
  void set_keep_intro_layer(bool on);
  // Call between ctx.begin_frame() and ctx.end_frame(). `sprites_resume` = another sprite pass already ran this frame.
  // draw() = draw_scene() at window resolution into picture(), then draw_ui().
  void draw(const render::Frame& frame, bool sprites_resume = false);
  // The battle display: the same 320 x 224 buffer / screen as the field with the projection centre at (160, 112), so RDE presents buffer
  // rows 0..223 in the field frame (render::Letterbox::field). kBufferRows = the buffer height, kGeomOffsetY = the projection centre row.
  static constexpr float kBufferRows = render::kFieldRows, kGeomOffsetX = 160.0f, kGeomOffsetY = 112.0f;
  static render::Letterbox picture(float vw, float vh) { return render::Letterbox::field(vw, vh); }
  bool scene_visible() const { return ready_ && battle_ && !trans_run_; }
  int scene_id() const { return scene_id_; }
  // [Game] FastMode / SlowMode may change the battle rate: from the end of the intro (and a pack's op 0x60) until the outro (or op 0x5F)
  // brings the `bti0` layer back, and not while an overlay that holds the speed runs (the Time Devourer's end, miyademo).
  bool speed_allowed() const { return speed_gate_ && !(fx_ && fx_->bespoke() && fx_->bespoke()->holds_game_speed()); }
  // The 3D pass: depth cue, stage, unit shadows, units, effects, mapped by `lb` = picture() of the window or Letterbox::identity(320, 224)
  // for a PS1-resolution target ([Video] Ps1ResGraphics; the host scales it up into picture()). Clipped to the 320 x 224 buffer.
  void draw_scene(const render::Frame& frame, const render::Letterbox& lb, bool sprites_resume = false);
  // The 2D pass at window resolution over the scene: screen fade, HUD / menus / text, damage digits, the start white-out.
  // `lb` (optional) = the PS1-resolution pass ([Video] Ps1ResUi): a Letterbox::identity(1280 + 8 e, 960, 4) over a (320 + 2 e) x 240 target (view = canvas
  // units, canvas x from -4 e), replacing the window's 4:3 fit; `text_batch()` is the batch its pixel grid is set on.
  void draw_ui(const render::Frame& frame, bool sprites_resume = false, const render::Letterbox* lb = nullptr);
  render::TextBatch* text_batch() { return &text_; }

  // Field -> battle transition (battle_transition.cpp). The host calls begin_transition() on the frame the field starts to fade out for a
  // battle: the next finished frame is captured, then spirals / zooms / fades for 0.8 s. update() holds the battle (no ticks) and draw()
  // skips the scene while it runs; the host calls update_transition(dt) every frame and draw_transition() after drawing the field.
  // `carry`: the field's last (smeared) output picture; the battle's first ticks blend out of it.
  // `main_clock`: the field's strip bracket clock at the take-over (FieldWorld::transition_main_clock); the battle continues it (encounter_strips.h).
  void begin_transition(render::GpuContext& ctx, render::TexRef carry = {}, int main_clock = 0);
  void update_transition(float dt);
  void draw_transition(const render::Frame& frame, bool sprites_resume = false);
  bool transition_active() const { return trans_wait_ || trans_run_; }

  bool active() const { return battle_ != nullptr && !finished_; }
  // Result panel confirmed / escaped / game over confirmed.
  bool finished() const { return finished_; }
  // Route vocabulary (`assert battle events`): the order of the script windows and actions since the view started: "w<msg>" = battle script window <msg> opened,
  // "a" = a queued action began (begin_group).
  const std::vector<std::string>& route_events() const { return route_events_; }
  // Route vocabulary (`assert battle camera`): "shot" = a camera task or timeline is alive, "orbit <slot>" = the menu orbit round that party
  // slot, "target" = a target-selection glide, "hold" = the pose stays.
  std::string route_camera() const;
  // Route vocabulary (`assert battle menu`): the party slot whose top command menu is up ("-" = none), a space, then one digit per party
  // slot, 1 = the unit holds Defend's guard.
  std::string route_menu() const;
  // "<shown> <cursor> <waiting> <stamina>": the HIT% box (1 = drawn), its cursor row, the picks waiting for the running hit and the menu PC's stamina.
  std::string route_hit_box() const;
  // "<shown> <picks> <done>": the HIT% pick meter (1 = drawn), the strength of each recorded pick from the bottom ("-" = none) and how
  // many of them have ended.
  std::string route_hit_meter() const;
  // Route vocabulary (`assert battle facing`): the yaw each party slot's model shows (12 bit, 4096 = 360 deg), "-" = no unit.
  std::string route_facing() const;
  // The host shows the btlexit results screen (BattleResults) after a victory: the view finishes right after the victory pose /
  // camera sequence without its own result panel and leaves the victory music playing (stop_music() ends it when that screen exits).
  void set_external_results(bool on) { external_results_ = on; }
  void stop_music() { audio_.stop_music(); }
  battle::Outcome outcome() const { return battle_ ? battle_->outcome() : battle::Outcome::Ongoing; }
  // Element ids whose casts have started since the last call.
  std::vector<int> take_cast_elements() { return std::exchange(cast_elements_, {}); }
  // The actions the view has begun to present since the last call, each as the events the rules made for it.
  std::vector<std::vector<battle::ActionEvent>> take_begun_actions() { return std::exchange(begun_actions_, {}); }
  const battle::Battle* battle() const { return battle_.get(); }
  // Dev tools (ocbattleview --enemyhp).
  battle::Battle* battle_mut() { return battle_.get(); }
  // CrossWalk companion: apply a player command through the same path as a confirmed battle-menu pick
  // (rules + ActionEvent collection). All-target elements open the target ring (arrows on every
  // candidate) instead of auto-executing; companion_set_target confirms. False when no battle.
  bool companion_command(const battle::Command& cmd);
  // CrossWalk: switch the acting PC to party slot 0..2 (same path as L1/R1). False when the menu cannot switch.
  bool companion_select_pc(int slot);
  // CrossWalk: a tap on a command-menu row (top menu or the HIT% box): the cursor jumps to it and the next input step confirms it, as the OK key would.
  bool companion_press_row(int row);
  // CrossWalk: a tap on a unit card. In the target ring: the unit is chosen and confirmed (a side-wide ring confirms on any of its cards); False
  // for a unit that is not a valid target. In the HIT% menu (the PC engaged with an enemy): re-aims at another enemy by backing out and picking it,
  // the way the keys would - the PC hops home, the target is chosen again and it runs up to the new one. False while a hit runs or the unit is not a
  // standing enemy.
  bool companion_set_target(int unit);
  int companion_active_pc() const { return active_pc_; }
  // CrossWalk companion: one entry of the party swap list.
  struct CompanionSwapEntry {
    int char_id = 0;
    std::string name;
    int hp = 0, max_hp = 0;
    int colour_index = -1;
  };
  // CrossWalk companion: what the in-game command menu shows right now (state "none" = no menu is up for the player).
  struct CompanionMenu {
    // none | top | target | hit | element | swap
    std::string state = "none";
    int pc = -1;
    int cursor = 0;
    // top rows: attack element defend swap run end_turn
    std::vector<std::string> rows;
    std::vector<int> row_dim;
    // enemy | enemy_all | ally | ally_all | self | both_all
    std::string target_mode;
    int target = -1;
    std::vector<int> targets;
    // attack | element (the command the target ring belongs to)
    std::string pending;
    int pending_cell = -1;
    int hit_pct[3] = {0, 0, 0};
    int hit_dim[3] = {0, 0, 0};
    // the game's yellow row: this hit spends the last of the stamina (cost == whole points; fatigued: within +1.2 of the need)
    int hit_yellow[3] = {0, 0, 0};
    int hit_rows = 4;
    bool hit_element_dim = false, hit_swap_dim = false;
    // HIT% pick meter: strengths 0..2 queued this visit; done = ended hits (grey).
    std::vector<int> hit_meter_picks;
    int hit_meter_done = 0;
    // per grid cell (element state): the target mode of its element ("" = empty)
    std::vector<std::string> cell_modes;
    std::vector<CompanionSwapEntry> swap;
    int swap_cursor = 0;
  };
  CompanionMenu companion_menu() const;
  // CrossWalk: element / tech cast takeover while Cast or Release is running (same window as the in-game top-left cast plate).
  // Empty when not casting or the cast is a plain weapon hit.
  struct CompanionCast {
    bool active = false;
    std::string name;
    // fire | ice | electricity | water | lava | green-wind | white-light | gravity | generic
    std::string fx;
    // 0..5 (green..blue); -1 unknown
    int colour_index = -1;
    int element_id = -1;
    bool enemy = false;
  };
  CompanionCast companion_cast() const;
  // Leave the open battle menu the way the cancel / B key would (element, swap, dopple, target ring, HIT%).
  // False when nothing is open or a hit is mid-play. The companion follows the resulting game state.
  bool companion_back();

 private:
  // ---- camera ------------------------------------------------------------------------------------------------------
  struct Cam {
    std::array<float, 3> eye{0, 0, 0}, right{1, 0, 0}, down{0, 1, 0}, fwd{0, 0, 1};
    float h = 512;
    // Projection centre = the geometry offset + the effect screen shake (a display-window shift).
    float ox = 160.0f, oy = 112.0f;
    render::Mat4 view() const;
    render::Mat4 view_proj(const render::Letterbox& lb) const;
    // -> PS1 screen (GTE: (160, 112) + H * xy / z in the 320 x 224 buffer).
    bool screen(float x, float y, float z, float& sx, float& sy) const;
    // -> 1280x960 canvas, as the picture shows that screen point (picture rows 0..224 = canvas [8, 952]): damage digits, debug gizmos.
    bool project(float x, float y, float z, float& cx, float& cy) const;
  };

  // ---- scene -------------------------------------------------------------------------------------------------------
  // The per-unit presentation state. Positions are world units, y up; `p*` members hold the previous tick's value for draw interpolation.
  struct Visual {
    std::shared_ptr<ModelHandle> model;
    bool has_model = false;
    UnitPose pose;
    std::shared_ptr<ModelScripts> scripts;
    // BattleAudio group of this unit's at0.prd (weapon-class renamed tags).
    std::string sound_key;
    bseq::Vm vm;
    // enum Script.
    int script_kind = 0;
    bool script_done = true;
    // Ring position and the previous tick's.
    float x = 0, z = 0, px = 0, pz = 0;
    // Where the model stood and faced at its last visible pass: while it is hidden its frozen joint matrices carry that placement.
    float hold_x = 0, hold_y = 0, hold_z = 0, hold_fx = 1, hold_fz = 0;
    // Height above the floor: the jump / PosMoveT arcs of the anmseq scripts.
    float y = 0, py = 0;
    float face_x = 1, face_z = 0, pface_x = 1, pface_z = 0;
    float home_x = 0, home_z = 0, home_fx = 1, home_fz = 0;
    // A scripted move: x / z linear from (fx, fz) to (tx, tz) over `total` ticks; y linear between fy and ty (PosMoveT / MoveT), or the
    // ballistic arc of JumpT when `jump`: y (PS1 down) += vy per tick after a half-tick back step on the first tick, vy += g.
    struct Move {
      bool on = false;
      float fx = 0, fz = 0, tx = 0, tz = 0;
      float fy = 0, ty = 0;
      int total = 0, left = 0;
      bool to_home = false;
      bool jump = false, first = true;
      float vy = 0, g = 0;
    } move;
    // RotateT: the yaw (radians) interpolated from `from` to `to` over `total` ticks.
    struct Turn {
      bool on = false;
      float from = 0, to = 0;
      int total = 0, left = 0;
    } turn;
    // The idle script was started with the guard flag.
    bool guard_shown = false;
    // The running idle script starts its clip again even when the model already plays it (a restart the original makes: the pack end).
    bool idle_reblend = false;
    // The running script is the spawn script (S5 entry 8, start_spawn): its fade-in is not cut by an idle restart or the victory pose;
    // idle_owed / victory_owed = one arrived while it ran, done when it ends.
    bool spawn = false;
    bool idle_owed = false;
    bool victory_owed = false;
    // Elements the spawn script froze / set turning (battle-long tasks a cut script keeps).
    unsigned long long spawn_joints = 0;
    // PC weapon mesh (weapon pack part), drawn rigidly at attach point `weapon_attach`.
    std::shared_ptr<ModelHandle> weapon;
    int weapon_attach = -1;
    // A prism weapon (tier byte 5) loaded at battle start: drawn under three turning coloured lights. A later model swap draws it plain.
    bool weapon_prism = false;
    // The colour byte of the unit's control block (anmseq op 0x58): the innate as of the last model build, rewritten by Vary Innate only. A
    // script's own innate write (Time Devourer's phases) and Pip's new form colour before its model swap leave it as it was.
    u8 attrib = 0;
    // The clips of an effect pack's type-0x19 entry ('tech' / 'tec1'..: a tech's own caster animation) hung on this unit as its external
    // clip set (SetAnim 0x80 + k) while the pack runs; dropped at the pack end (fx_drop_clip_packs).
    std::vector<assets::AnimationClip> tech_clips;
    // Model extent along y (the height word).
    float height = 1000;
    // Horizontal reach of attach points 15 (weapon) / 16 (hit point).
    float reach15 = 0, reach16 = 0;
    // Animated HP shown by the bars, and the HP they chase: set when a hit lands (CallDamage), synced when an action ends.
    float hp_disp = 0;
    int hp_shown = 0;
    // The HP a revive gave the unit when its action resolved, until the revive's number lands (-1 = none): the low-HP bit reads it.
    int revive_hp = -1;
    // The status word the party panel's ailment icons are drawn from: copied at battle start, a swap, and with hp_shown at an action end
    // or a command menu start, so a status an action inflicts shows once the action is over.
    u32 status_shown = 0;
    // Scripted death: the action holding the KO hit has begun and the death cast has not ended; scripts see the unit alive.
    bool death_owed = false;
    // The KO is on screen (set by the hit that causes it).
    bool ko_shown = false;
    // The KO came from a hit, not from a script writing the HP.
    bool ko_hit = false;
    // The killing hit ran the target's reaction script: that script owns the death (the dead branch of most reactions fades and hides the model,
    // a reaction without that branch leaves the unit standing on its dead pose).
    bool ko_reacted = false;
    // The running action knocked the unit out: its death flag is set from the resolve on, and showing it restarts no script, so a unit that
    // no reaction script takes keeps the clip it plays (standing).
    bool ko_resolved = false;
    // Actions presented since a script wrote the HP to 0.
    int zero_hp_actions = 0;
    // Battle-script op 84 set the low-HP bit (flag 31); the next hit on the unit recomputes it from the HP.
    bool low_hp_forced = false;
    // Battle-script ops B0 / B1: the height tween (pass k = 1..10 moves y by dir * k * step, PS1 y down), `tick` ticks into its
    // kLiftTicks; dir 0 = none running.
    struct Lift {
      int step = 0, dir = 0, tick = 0;
    } lift;
    // Hit flash 1 -> 0, and the enemy fade-out after the KO.
    float flash = 0, flash_prev = 0;
    float fade = 1, fade_prev = 1;
    // The hit this unit is reacting to.
    battle::ActionEvent react_ev;
    bool has_react = false;
    // Floating text: the hit (action, hit_index) whose labels this unit has floated, so a later CallDamage on the same hit floats none.
    int floated_action = -1, floated_hit = -1;
    // The idle script's pose word, set by the battle script's pose op: 1 = stand-by, 8 = dead.
    int script_pose = 1;
    // Anmseq op 0x88: the head follows attach point `head_point` of unit `head_unit`, refreshed every tick (-1 = no target to follow).
    int head_unit = -1, head_point = 0;
  };
  enum Script { kNone = 0, kIdle, kApproach, kAttack, kReturn, kReact, kCast, kRelease, kRun, kVictory };
  // One CallDamage number (battle_numbers.h): its digits are view-space particles, fixed on the screen from the spawn on. kind 0 = damage
  // to an enemy, 1 = damage to a PC, 2 = heal, 3 = miss, 4 = a Floating text label flown as the miss glyph; `code` picks the flight emitter
  // (0 / 2 damv, 1 gurv, 3 gaiv); (ax, ay) = the anchor in PS1 px from the projection centre (0 = the single-target layout); `delay` = the
  // overlap delay of the offset layout (16 per live overlapped number); `end` = ticks until the last digit's flight has ended. A label's
  // picture is slot `slot` of label_atlas_, `width` PS1 px wide, tinted `tint` (0x00BBGGRR).
  struct Pop {
    int value = 0, kind = 0;
    float age = 0, age_prev = 0;
    int code = 0;
    int ax = 0, ay = 0;
    int delay = 0;
    int end = 0;
    int slot = -1;
    float width = 0;
    // The number's colour factor (0x80 per channel = 1.0, white = none) and size (the critical hit's label); a label's x offset from
    // the miss glyph's centre and y offset from its rows, PS1 px, and its spawn x as a digit's (world units: a mark standing in a number's
    // digit row).
    u32 tint = 0xFFFFFFu;
    float size = 1.0f;
    float dx = 0, dy = 0, x0 = 0;
    // The unit it belongs to. A party panel line (`hud`): (ax, ay) is on the screen itself (PS1 px across, buffer rows down; no
    // projection centre, no shake), `row` its line in the panel's stack of labels, or of status ticks (`tick`).
    int unit = -1, row = 0;
    bool hud = false, tick = false;
  };
  // A one-glyph label flown with `host` (same anchor and timing): before its miss glyph, or as one more digit in front of its number.
  void float_mark(const Pop& host, const std::u32string& text, u32 colour);
  // A status that failed to land on `unit`, with its miss pop (`text` before it, the miss in the faded tone): over the unit (the hit's own
  // miss pop when it has one, else a new one) or on its panel.
  void float_status_miss(int unit, const std::u32string& text, bool panel);
  // Party panel lines flown as the numbers are, at the panel (panel_line_*): a label, a status tick's number, a mark and a number, a mark
  // and a miss. The free row of `unit`'s labels or ticks; the panel's top left (HUD px / rows), false when the unit has no panel.
  int panel_row(int unit, bool tick) const;
  bool panel_origin(int unit, float& px, float& py) const;
  bool panel_line_label(int unit, const std::u32string& text, u32 colour);
  bool panel_line_tick(int unit, int number);
  bool panel_line_damage(int unit, const std::u32string& mark, u32 colour, int damage);
  bool panel_line_miss(int unit, const std::u32string& mark, u32 colour);
  bnum::Overlap pop_rects_;
  // Floating text labels over a unit are drawn as the damage sheet's "miss!" is: that word is the description font (bn, JP kb) inside its
  // own outline ring, so a label is that face's fill and outline baked into a slot of label_atlas_ at the scale where the face's "miss!"
  // is as wide as the sheet's, its line placed so the two stand on the same rows. A slot is kLabelSlotH texels: kLabelMargin above the
  // sheet's first row, its 60 rows, kLabelMargin below (accents, descenders).
  static constexpr int kLabelSlots = 32, kLabelSlotH = 96, kLabelMargin = 18, kLabelAtlasW = 2048;
  // Outside Japanese, a character bn lacks (the weak / resist triangles) is drawn from kb. A triangle (bfloat::is_triangle, any language)
  // is a mark, not a letter: drawn label_mark_scale_ times its face's size, so its fill is as tall as the lowercase x's, and centred on
  // the "miss!" ink rows (the digits' middle); label_mark_mid_ is that middle row in font texels. Its ring is drawn label_ring_ atlas
  // texels wide around its fill (the face's own ring width at the label scale), so it stays as thick as the letters'.
  std::shared_ptr<const import::SpriteFont> label_font_, label_spare_;
  float label_mark_scale_ = 1, label_mark_mid_ = 0, label_ring_ = 0;
  // Font texels -> atlas texels; the slot row of the font's line top.
  float label_scale_ = 0, label_top_ = 0;
  std::array<bool, kLabelSlots> label_used_{};
  // The label font and the scale and rows matching the sheet's "miss!" (its ink rows in the sheet, its ink width in texels).
  void init_label_art(const vfs::Vfs& vfs, int miss_top, int miss_bottom, int miss_width);
  // The sheet's "miss!" (top and bottom ink rows, ink width; width 0 = no sheet) and the language the label art was built for: it is
  // built at a start with the addon on, so with the addon off a battle loads as without it.
  std::array<int, 3> label_miss_{-1, -1, 0};
  import::Lang label_lang_ = import::Lang::En;
  // Bakes `text` (bfloat colour marks switch colours) in `colour` (0x00BBGGRR) into a free slot: its index and the picture's width
  // in PS1 px, or -1 when no slot is free or there is no font.
  int bake_label(const std::u32string& text, u32 colour, float& width);
  // A tone's colour (the Mods tab's colour settings).
  u32 tone_colour(int tone) const;
  // The font slot a flat label (on the panel, when no label slot was free) is drawn in: the language's, kb for one with a character bn lacks.
  int flat_label_slot(const std::u32string& text) const;
  // The caster's own number (anmseq op 0x6B) uses the offset layout.
  bool pop_caster_layout_ = false;
  struct LogLine {
    std::u32string text;
    float ttl = 0;
  };
  enum class Ui { Intro, Top, Chain, Element, Target, Wait, Result, Dopple, Swap };
  struct Op;
  float wide_hud_cols_ = 0.0f;

  // One presented action: all events of one player command / enemy turn. `hand` = the attack-hand toggle the atk script reads (flipped at
  // the start of every attack); `targets` = unit indices of the current hit (script target index -> unit); `casters` = the acting list:
  // [actor] or a monster cast's group, index = the script variant; `cast_after_return` = an element cast starts after the return script
  // (S5 entry 3) has run; `hit_wait` = the next hit's queue_attack was not released yet by the script stream (script_gated).
  struct Act {
    enum class Phase { None, Approach, Hit, Return, Cast, Release, Run, Swap, Settle } phase = Phase::None;
    std::vector<battle::ActionEvent> ev;
    size_t hit = 0;
    int actor = -1;
    int ticks = 0;
    int hand = 0;
    std::vector<int> targets;
    std::vector<int> casters;
    bool cast_after_return = false;
    bool hit_wait = false;
    // Party swap: the slot's stand point while the leaving model hops back to a point behind it.
    float swap_home_x = 0, swap_home_z = 0;
    // The cast's targets turn to the caster when its charge starts (a PC that hopped home from the enemy).
    bool turn_targets_at_charge = false;
    // A versus engage's run-up (stage_engage): no action follows it.
    bool stage_only = false;
  };
  // A reaction scheduled for a later tick (element casts hit one target after the other).
  struct Pending {
    int unit = 0, delay = 0;
    battle::ActionEvent ev;
    // The result shows its number (false: a pack that cannot call CallDamage, FxPack::lands_no_number).
    bool number = true;
  };

  // setup
  std::shared_ptr<ModelHandle> load_model_for(const std::string& dir_stem) { return model_cache_.load_model_for(*vfs_, *meshes_, dir_stem); }
  void prefetch_unit_models();
  // A party member's weapon mesh for weapon item `item` on body `body` (game::pc_weapon), nullptr when there is none.
  std::shared_ptr<ModelHandle> load_pc_weapon(int item, int body);
  std::shared_ptr<ModelHandle> load_enemy_weapon(int monster_id, int part) {
    return model_cache_.load_enemy_weapon(*vfs_, *meshes_, tables_, monster_id, part);
  }
  int weapon_digit(const battle::Unit& unit) const { return ModelCache::weapon_digit(tables_, unit); }
  std::shared_ptr<ModelScripts> load_scripts_for(const std::string& dir_stem) { return model_cache_.load_scripts_for(*vfs_, &bank_, dir_stem); }
  std::string unit_model_stem(const battle::Unit& unit) const { return ModelCache::unit_model_stem(*vfs_, tables_, unit); }
  // Model, scripts, sound group, weapon and extents of a unit from its Unit record.
  void bind_unit_model(int unit);
  void place_units();
  void unload_scene();

  // showcase (battle_view_showcase.cpp)
  struct ShowcaseModel {
    std::shared_ptr<ModelHandle> model, weapon;
    int weapon_attach = -1, weapon_hide = 0;
    u32 part_hide = 0, part_show = 0;
    UnitPose pose;
    float x = 0, z = 0, height = 1000;
  };
  // Every model faces -x, the way the party faces the enemies.
  static constexpr float kShowcaseFaceX = -1.0f, kShowcaseFaceZ = 0.0f;
  void showcase_load();
  void showcase_tick();
  void showcase_shadows(std::vector<StageScene::ShadowCaster>& casters);
  // battle_view_shadows.cpp. Every unit, pseudo-actor and showcase model that casts a drop shadow this frame, handed to the stage scene.
  void collect_shadow_casters();
  // [Enhancements] Lighting: draws the casters into the floor mask and tells the stage scene to lay it on the floor.
  void cast_shadow_pass(const render::Frame& frame);
  // Model -> world of a unit as drawn: translate * yaw * (y mirrored: models are y down, the stage y up; forward is model -Z), or the placement of the
  // bespoke overlay `om` that steers it.
  render::Mat4 unit_model_matrix(int unit, const effects::FxModel* om) const;
  // The unit's weapon `slot` (0, 1) in the joint space of the model, from palette_ (the unit's pose); false = no weapon there.
  bool weapon_matrix(int unit, int slot, render::Mat4& out) const;
  void showcase_draw(const render::Mat4& view_proj, const render::Mat4& view);
  // The units, their weapons and the showcase models through meshes_ (begun by the caller).
  void draw_units(const render::Mat4& view_proj, const render::Mat4& view);
  bool showcase_on_ = false;
  std::vector<ShowcaseModel> showcase_;
  // spell preview (battle_view_preview.cpp): the element cast again and again, the seconds since the last cast ended.
  static constexpr float kPreviewGap = 1.0f;
  bool hud_assets_ = true;
  int preview_element_ = 0;
  float preview_wait_ = 0;
  bool preview_busy_ = true;
  render::RenderTarget preview_rt_;
  void preview_tick(bool busy, float dt);
  void apply_camera(float alpha);
  // The command-menu orbit around party slot `pc` at this tick.
  CamPose orbit_pose(int pc) const;
  // The DYNAMIC target-selection shot from the active PC toward `target`.
  CamPose dynamic_pose(int target) const;
  // The menu camera, once per tick while no camera task and no timeline is alive.
  void menu_camera();
  // The approach shot of an attack: apr0 / apr1 at random, apr2 / apr3 in the DYNAMIC camera mode.
  void select_approach();
  // Every camera task and timeline ends and the screen warp goes off (the pose stays): run by the command-menu steps. True when a task or a
  // timeline was alive.
  bool end_camera_tasks();
  // A top-menu command confirmed: end_camera_tasks; when a shot was running, the orbit pose round the active PC is written at once, so the
  // next menu camera (the target glide, the next PC's orbit) starts from it.
  void top_command_camera();
  // The next PC with an open menu in slot order pc+1, pc+2, pc; -1 = none.
  int next_pc_after(int pc) const;
  // The PC the command menu goes to after the last PC command: the attacker while it can still act, else next_pc_after.
  int menu_pc_after() const;

  // frame tick
  void tick();
  void tick_units();
  void tick_camera();
  // Shots / timelines torn down, a random `pli*` started.
  void start_party_intro(const std::string& pli);
  void tick_action();
  // OC_BATTLE_AUDIT=1 (battle_view_anchor.cpp): per-tick flow checks, one `AUDIT` log line per anomaly.
  void audit_tick();
  void audit_tables();
  BattleAudit audit_;
  // The menu state tick_camera() last saw (elm0 is selected when the element menu opens).
  Ui cam_ui_ = Ui::Intro;
  // The acting / target lists the camera anchors read (rewritten by the command setup, persist between actions), and whether each was ever
  // written (audit: the battle-start state is empty by design).
  mutable bool anchor_actors_set_ = false, anchor_targets_set_ = false;
  mutable std::vector<int> anchor_actors_, anchor_targets_;
  void handle_input(const platform::Input& in);

  // actions (battle_view_action.cpp, battle_view_script.cpp, battle_view_units.cpp, battle_view_sequence.cpp, battle_view_anchor.cpp)
  void execute(const battle::Command& command);
  void collect_events();
  void begin_group();
  // Attack + target: the PC runs up to the enemy and stays there; begin_disengage: the engaged PC returns home, under the approach shot when
  // `approach_shot` (the HIT% menu cancelled), else with the camera holding its pose.
  void begin_engage(int pc, int target);
  void begin_disengage(bool approach_shot = false);
  // Leaving the HIT% menu, also while the PC still runs up to the target: Cross (pass 0) or a switch key (+1 next / -1 previous PC).
  void leave_hit_menu(int pass);
  // One hit of the HIT% menu from where the PC stands; false when it is dropped (the stamina cannot start it).
  bool chain_pick(int strength);
  // The HIT% box's buttons, in the menu and while the run-up or a picked hit runs (hit_box_).
  void hit_box_input(bool ok, bool cancel, int vdir, int hit_pass);
  // Starts the oldest waiting HIT% pick the stamina can start; false when none is left.
  bool start_waiting_hit();
  bool hit_box_shown() const { return active_pc_ >= 0 && (ui_ == Ui::Chain || (ui_ == Ui::Wait && hit_box_)); }
  size_t hit_end(size_t first) const;
  void start_hit();
  void start_return();
  void start_release();
  void end_group();
  bool start_script(int unit, const bseq::Table* table, int entry, int variant, Script kind);
  void start_idle(int unit, bool reblend = false);
  // S5 entry 11 on a unit the element's end hook leaves without an idle restart (the dead first caster): the idle's pose pick, after a
  // monster's cast-end clips; it starts its clip again with the blend.
  void start_cast_end(int unit);
  // The PC standing at its target between HIT% picks (or a versus chain's attacker, stay_unit_) keeps the clip its approach / atk script
  // left (clip 2).
  bool engaged_stance(int unit) const;
  // Model hidden, S5 entry 8 (the spawn script: part words, fade-in) instead of the idle.
  void start_spawn(int unit);
  int fx_model_read_ticks(int unit) const;
  void start_reaction(int unit, const battle::ActionEvent& event);
  void on_script_event(int unit, const bseq::Event& event);
  // number false: the hit lands (HP, KO) without CallDamage's number / flash.
  void on_damage(int unit, bool number = true);
  void fill_ctx(int unit, bseq::Ctx& ctx) const;
  // The unit an anmseq actor selector names: list 0 = the acting list (the caster; entry k >= 1 of a monster cast's list = the k-th other
  // unit of its group), list 1 = the targets, list 2 = the unit number itself. -1 = none.
  int script_list_unit(int list, int idx) const;
  int dev_group_hint(int actor, int element);
  // SetRot requests (unit, yaw) of this tick, applied after fx_tick().
  std::vector<std::pair<int, int>> pending_rot_;
  void set_rot_now(int unit, int yaw4096);
  int target_unit(int idx) const;
  float approach_distance(int self, int target, int attach = 15) const;
  void begin_move(int unit, float tx, float tz, int ticks, bool home, float ty = 0.0f);
  void begin_jump(int unit, float tx, float tz, float ty, int ticks, int mode = 0);
  // LinkEid: `victim` is shifted every tick so that its attach point `victim_attach` meets `carrier`'s attach point `carrier_attach`;
  // left 0 = until the action ends.
  struct Link {
    int carrier = -1, victim = -1, carrier_attach = 0, victim_attach = 0, left = 0;
  };
  std::vector<Link> links_;
  void tick_links();
  // Anmseq op 0x88's target: attach point head_point of head_unit, in the unit's model space (y down). False when it has none.
  bool head_target_model(int unit, float target[3]);
  // Anmseq ops 0xA2 - 0xA5 (texture rect flip). 0xA2 / 0xA3 set rect A / B (x, w in halfwords, y, h in rows) of the running pack's
  // VRAM, 0xA4 the destination (a unit's texture, dx halfwords and dy rows from its origin); 0xA5 starts a task that copies A at once, then B
  // and A in turn, each held t0 / t1 ticks, until `total` ticks have passed. One setup for the whole battle; a copy stays in the texture.
  struct TexFlipSetup {
    std::array<std::array<int, 4>, 2> rect{};
    int unit = -1, dx = 0, dy = 0;
  } tex_flip_setup_;
  struct TexFlip {
    TexFlipSetup setup;
    std::array<int, 2> hold{};
    int counter = 0, sel = 1, left = 0;
  };
  std::vector<TexFlip> tex_flips_;
  void tick_tex_flips();
  // Rect `rect` of the pack's VRAM (8 bpp, the texels coloured with the unit's own CLUT) into the unit's texture at (dx, dy).
  void tex_flip_paste(int unit, int dx, int dy, const std::array<int, 4>& rect);
  void tex_flip_paste_hd(ModelHandle& model, int dx, int dy, const std::array<int, 4>& rect);
  // The unit's position as the effects / cameras / shadows see it: the view's own placement, or where a bespoke overlay put the model
  // (FxModel::steer). `alpha` interpolates between the last two ticks (draw), 1 = the current tick.
  std::array<float, 3> unit_world(int unit, float alpha) const;
  void face_toward(int unit, int target);
  void face_point(int unit, float x, float z);
  void face_cast_targets(bool turn_targets);
  void face_group_cast();
  // The group facing of a cast (midpoint / origin) runs after the charge camera is selected (fx_charge_begin).
  bool face_pending_ = false;
  float face_px_ = 0, face_pz_ = 0;
  void sync_shown();
  void begin_finish();
  void tick_finish();
  CamFrame anchor_frame(int type, int attach) const;
  // The camera reference point of one unit for attach code `attach` (world, y up).
  bool unit_ref_point(int unit, int attach, std::array<float, 3>& point, float& yaw) const;
  // CallDamage's number spawn (battle_view_units.cpp). `at_unit`: the number sits on the unit whatever the action's layout (a status tick).
  void spawn_pop(int unit, int value, int kind, int code, bool at_unit = false);
  // ---- floating text (the Floating text addon; float_text.h)
  // A label of `kind` for a unit, shown where the kind's setting says: over the unit, on its party panel, or not at all. `number` != 0:
  // a status tick (the HP it gave, negative = took) instead of `text`. `over` false: the panel only (the number itself says it over the
  // unit). `text` may hold bfloat marks (colour switches, a strike).
  // `damage`: a panel line's damage number after its text (weak / resist).
  void float_label(int unit, int kind, int tone, std::u32string text, int number = 0, bool over = true, int damage = 0);
  // `resist_label` names a status that failed to land: its plate or Status-screen name, else the labels' word for KO; empty when none.
  std::u32string resist_label(int set, int bit);
  // `seal_label` names a colour seal (lo bits 11 + 4 c) as its Anti element is named, in the seal's colour; empty for any other status.
  std::u32string seal_label(int set, int bit);
  // `guard_label` names a guard effect (Negate Physical / Magic: hi bits 15 / 16) by its short word (bfloat::kWordPhysical / kWordMagic);
  // empty for any other status.
  std::u32string guard_label(int set, int bit);
  // The labels of an event's TextEvents (`after` = those of its action's end) and, with the hit, of the event itself (weak / resist,
  // critical, a steal).
  void float_event_texts(const battle::ActionEvent& event, bool after);
  // `seal_name`: one label for all six colour seals (Seal-All), named so.
  void float_text_event(const battle::TextEvent& text, const std::u32string* seal_name = nullptr);
  // The labels known when an action begins, floated as it starts: a counter-attack.
  void float_start_texts();
  // The labels of a cast's release (its preroll over): a cast caught in a trap.
  void float_release_texts();
  // Whether the unit's number anchor lies inside the numbers' anchor clamp (bnum::anchor_px), i.e. a label spawned now sits on the unit.
  bool unit_in_view(int unit);
  // The start and release labels come before the camera has turned to their unit: while float_defer_ is set, a label for a unit out of
  // view waits in float_pending_ and floats once the unit is in view, or after kFloatWaitTicks.
  struct PendingLabel {
    int unit = -1, kind = 0, tone = 0;
    std::u32string text;
    int waited = 0;
  };
  static constexpr int kFloatWaitTicks = 30;
  std::vector<PendingLabel> float_pending_;
  bool float_defer_ = false;
  void float_pending_tick();
  // Whether a steal's message is left out for this event (and its miss pop is the Steals label): the Steals label says it.
  bool steal_label_covers(const battle::ActionEvent& event);
  // The stolen item's / element's name, as the steal message names it.
  std::string stolen_name(const battle::ActionEvent& event);
  // Whether the event floated a label for `unit` that says what the status message of an element of `mode` would (cures: its cure
  // bit; mode -1 the Frozen row): a status that landed or was cured and has a plate name, a seal, or a stat set, its kind on for the unit.
  bool event_labels_message(const battle::ActionEvent& event, int unit, int mode, bool cures);
  // The name the status plates give a lo status, empty without a plate.
  std::u32string status_label(int set, int bit);
  // The labels of finished actions that wait for their action's end.
  void release_after_texts();
  // The panel lines of party slot `unit`, at the panel's PS1 position.
  void build_panel_labels(int unit, float px, float py);
  // The model's scale word / 4096, 1 without a model.
  float model_scale(int unit) const;
  void play_tag_sound(const std::string& tag, int volume);

  // unit-attached emitters of the anmseq scripts (op 0x1D; battle_view_anm.cpp)
  struct AnmFx;
  void anm_effect(int unit, const bseq::Event& event);
  // The bank of unit `src`'s own effect resources (at0.prd with its weapon class), made on first use.
  AnmFx& anm_bank(int src);
  // Timeline op 0x22 of a per-target repeat serving target index `target` > 0: a clone of the acting unit's emitter that follows that target.
  void anm_effect_for_target(int unit, const std::string& name, int target);
  // Op 0x39 point of the unit emitters: selector `sel` (1 / 9 the actor, 2 / 0xD target 0, 0xE..0x15 target 1..8 of the action's target
  // list in ascending unit order, 10 / 11 acting-list entry 1 / 2; 3 / 4 / 5 the acting list / the targets / every unit, 0x16 / 0x17 the
  // targets on the ground) at attach point `joint` - 2, and the unit's yaw (a list: the bounding-box midpoint and the mean yaw). False when
  // the selector names no unit.
  bool anm_point(int sel, int joint, effects::Vec3& pos, float& yaw);
  // Every unit model's S6 DRP headers (resident registry file).
  void anm_add_s6(effects::EffectBank& bank) const;
  // The EmitterSystem + hooks of one anm bank.
  void anm_start_system(AnmFx& anm);
  // Op 0x1D on one bank (false = no attach point).
  bool anm_attach(AnmFx& anm, int unit, const bseq::Event& event, const std::string& name, int src);
  void anm_tick();
  // Dev object log: every anm bank.
  void anm_each_system(const std::function<void(const effects::EmitterSystem&)>& fn) const;
  void anm_draw(const render::Frame& frame, const render::Letterbox& lb);
  void anm_draw_meshes(const render::Frame& frame, const render::Letterbox& lb, const effects::ViewParams& view);
  void anm_reset();
  std::map<std::string, std::shared_ptr<AnmFx>> anm_;
  int anm_pack_seq_ = 0;

  // weapon trails (ops 0x23-0x25 0x46 0x5B 0x85 0x86; battle_view_trail.cpp)
  struct TrailState;
  void trail_event(int unit, const bseq::Event& event);
  void trail_tick();
  void trail_draw(const render::Frame& frame, const render::Letterbox& lb);
  std::shared_ptr<TrailState> trail_;
  // per-unit model state of the scripts (show / hide, parts, model colour + semi-transparency, colour fade 0x8E): false = the model is hidden
  bool anm_unit_apply(int unit, render::MeshPipeline::DrawParams& dp) const;
  // One ordering-table slot per face (model_ot_faces).
  static void unit_ot_faces(const assets::ModelAsset& asset, render::MeshPipeline::DrawParams& dp) { model_ot_faces(asset, dp); }
  // The S3 shading entries (model_shading_entries) with this stage's stock env page. Shared by the unit draw and the pseudo-actor (pa_draw).
  void shading_params(const assets::ModelAsset& asset, render::MeshPipeline::DrawParams& dp);
  // The model scale words applied to a model-space point.
  void anm_scale_point(int unit, float& x, float& y, float& z) const;
  bool anm_hidden(int unit) const;
  // The script-written model state (semi-transparency, colour) for the dev unit log.
  void anm_unit_probe(int unit, bool& semi, float rgb[3], bool& blink) const;
  // Dev unit log: the hidden parts as drawn.
  unsigned anm_part_hide(int unit, unsigned base) const;
  // The hidden bit of the anmseq model state.
  void anm_set_hidden(int unit, bool hidden);
  // Fades the unit's model colour to 0 over `ticks` as the spawn fade-in in reverse (party swap); rebind or hide it before the ramp ends.
  void anm_fade_out(int unit, int ticks);
  // The spawn script's fade-in (colour 0 -> 128 drawn with the flash routine, opaque at the end) without the rest of the script (party swap).
  void anm_fade_in(int unit, int ticks);
  // The model bind's face flag (a PC in its own form) and the party eye blink bit as op 0x72 sets it.
  void anm_eye_arm(int unit);
  // A revive gives a PC in its own form the face flag again (the eye ops act on it).
  void anm_face_on(int unit);
  // The poison step's KO: the blink ends, the eyes shut and the face flag is cleared, so no eye op opens them again until a revive.
  void anm_eye_shut(int unit);
  // The part words / blinks of the spawn script's first tick (S5 entry 8), also the state a cut script returns to.
  void anm_spawn_parts(int unit);
  // anmseq op 0x7A hid the attached weapon object `slot` (0 = the drawn weapon).
  bool anm_weapon_hidden(int unit, int slot) const;
  // A script cut short: its model state (semi-transparent / tinted / hidden parts / fade) and trail samplers end with it; keep_parts: the
  // part hide bits stay (nothing was cut).
  void anm_unit_reset(int unit, bool keep_colour = false, bool keep_parts = false);

  // element effects (battle_view_fx*.cpp)
  // start_release: starts the pack of the current element; false = generic path.
  bool fx_begin();
  // The effect-pack id of the current action's element (-1 = none) and the colour of its charge pack (-1 = none). fx_prefetch_cast queues
  // the builds of both packs' GPU resources at the element's confirm and fx_prefetch_step advances them in bounded steps, one video frame
  // at a time, so neither the charge start nor the charge -> pack hand-over loads, bakes and uploads a pack (the charge's sheets, a
  // summon's creature model, a level-6 element's meshes) in one frame; fx_prefetch_open queues one pack (an effect id's, or `pack`, a
  // named element's own, under its gpu_key).
  int fx_action_eid() const;
  int fx_charge_colour() const;
  void fx_prefetch_cast();
  void fx_prefetch_open(int eid, std::shared_ptr<const FxPack> pack = nullptr);
  void fx_prefetch_step();
  // The pack fx_begin plays for effect id `eid` of the current action: a named element's own pack (fx_named_pack, null when it ships
  // none), else the effect id's.
  std::shared_ptr<const FxPack> fx_named_pack(int eid);
  std::shared_ptr<const FxPack> fx_action_pack(int eid);
  std::vector<int> cast_elements_;
  std::vector<std::vector<battle::ActionEvent>> begun_actions_;
  // Cast start: cast pose, chant, the colour's charge pack "ch0N".
  void fx_charge_begin();
  static bool fx_dt_emulation();
  int fx_hand_delay() const;
  // Pass delta a freshly born pack task gets.
  int fx_task_credit() const;
  // Element pack ready: the charge is killed, the fog reset; fx_charge_done: the charge signalled op 0x41 (or has nothing left to play).
  void fx_charge_end();
  bool fx_charge_done() const;
  void fx_tick();
  // A bespoke overlay's SetAnim / anmseq requests on the models it steers. `at_init` = the requests of the overlay's init, applied in the
  // pack-start pass: a script it starts runs its first step at once (and the pack drive is left to the tick).
  void fx_model_requests(bool at_init = false);
  // FxModels::PackDrive: the overlay-driven pack model (saraman's 'sara').
  void fx_pack_drive_tick(effects::FxModels& ms);
  bool fx_skin_pack_driven(effects::FxModels& ms, effects::FxSkinnedModel& out);
  using FxTriSink = std::function<void(render::TexRef set, const float* x, const float* y, const float* u, const float* v, u8 r, u8 g, u8 b, int blend,
                                       int slot, u32 order)>;
  // FxModel::copies; fx_textures_.model_sets = sprite-batch sets of unit textures drawn by it.
  void fx_model_copies(const effects::ViewParams& view, const render::Letterbox& lb, u32 order, const FxTriSink& sink);
  FxTextureCache fx_textures_;
  // The overlays' private model draws: FxModels::skin, unit model textures and VRAM pages for FxPrim::TexSrc.
  bool fx_skin_unit(int unit, effects::FxSkinnedModel& out);
  // FxModels::attach.
  bool fx_attach_unit(int unit, int point, effects::Vec3& out, bool raw = false);
  void fx_skin_asset(const assets::ModelAsset& asset, const render::Mat4& model_mat, const effects::FxModel* om, effects::FxSkinnedModel& out);
  // FxModels::skin_pack.
  bool fx_skin_pack(effects::FxSkinnedModel& out);
  // TexSrc::PackModel.
  render::TexRef fx_pack_model_texture_set(int tex);
  // The pack model block as its objects last placed it.
  struct FxPackPlace {
    bool valid = false;
    std::string name;
    effects::Vec3 pos{0, 0, 0};
    effects::Mat3 mat;
    int clip = -1;
    bool loop = false;
    float motion = 0;
    int rgb[3] = {128, 128, 128};
  } fx_pack_place_;
  // Model space (PS1 axes) -> world (y up) as drawn.
  render::Mat4 fx_unit_matrix(int unit) const;
  // white: FxPrim::white silhouette variants.
  render::TexRef fx_unit_texture_set(int unit, int tex, u8 white = 0);
  render::TexRef fx_vram_page_set(u16 tpage, u16 clut);
  // The stock env page of the running stage.
  render::TexRef stock_env_page_set();
  // FxModels::vram_moves -> fx_textures_.vram (after each overlay tick).
  void fx_vram_apply();
  // FxModel::grey -> the unit model textures (restore = back to the originals); fx_grey_ per unit: applied k (-1 = original), STP mode.
  void fx_grey_apply(bool restore);
  std::vector<std::pair<int, bool>> fx_grey_;
  // FxModels::pad_edge collected between ticks (confirm = 0x20).
  u16 fx_pad_edge_ = 0;
  // fx_textures_.vram = the running pack's VRAM (FxPack::build_vram), rebuilt per pack.
  bool fx_vram_ready();
  void fx_end();
  // Lands the hit of one ActionEvent of the current act.
  void fx_fire(size_t event_index, bool number = true);
  // anmseq ops 59 / 5A while a pack runs: the target (idx, -1 = all) runs the reaction script (variant 7) of the pack's atk table.
  void fx_react(int idx, int caller);
  // CallDamage from a script while a pack runs: lands that unit's pending hit (true = consumed).
  bool fx_land(int unit);
  void fx_damage(int target_slot);
  void fx_other(const assets::SeqCmd& cmd);
  // Ops 0x43-0x46 / 0x4F / 0x57: anmseq entries on casters / targets; fx_actor_busy: op 0x50.
  void fx_actor_script(const assets::SeqCmd& cmd);
  bool fx_actor_busy() const;
  void fx_fog_tick();
  void fx_fog_reset();
  void fx_state_log(const char* when) const;
  // GTE depth cue over the backdrop / stage, on the picture of `lb`; `resume` = a sprite pass already ran this frame.
  void fx_draw_fog(const render::Frame& frame, const render::Letterbox& lb, bool before_stage, bool resume);
  void fx_set_hidden(bool pc_side_of_caster, bool hidden);
  FxScene fx_scene() const;
  effects::ViewParams fx_view() const;
  void fx_draw(const render::Frame& frame, const render::Letterbox& lb);
  // S6 shots / timelines of the present models (resident registry files).
  const CamBank* resident_cam_bank(const std::string& name, bool sequence) const;
  // OC_FX_OBJECTS / OC_FX_UNITS dev logs (pack or idle).
  void fx_dev_logs();
  // Screen colour layers (ops 0x2B / 0x2C).
  void fx_draw_screen(const render::Frame& frame, const render::Letterbox& lb);
  // GPU side of one pack: sprite sheets + the effect meshes' texture atlases (`sets`: one per atlas, null = skipped; untextured faces use
  // `white_`), the meshes on the GPU for the stage pipeline (`stage`, null without meshes; `parts` = mesh name -> StagePart index) and the
  // sprite type 20 objects: the pack's type-0x0B Mdl records (summon creatures ...), posed by their own motion.
  struct FxGpu {
    std::unique_ptr<effects::GpuEffects> sprites;
    std::vector<std::unique_ptr<render::Texture>> textures;
    std::vector<render::TexRef> sets;
    std::unordered_map<std::string, int> parts;
    std::unique_ptr<render::StageMesh> stage;
    struct Model {
      assets::ModelAsset asset;
      std::unique_ptr<render::MeshModel> gpu;
      UnitPose pose;
      int clip = -1;
      // effects::FxModels::PackDrive: asset clip index of streamed motion file n once decoded (-1 = not loaded, -2 = failed).
      std::array<int, 4> motion_clip{{-1, -1, -1, -1}};
      // Where its two texture pages are cut from the pack's VRAM (none = the textures are not the VRAM's: HD art).
      std::optional<FxModelPage> page;
    };
    std::map<std::string, std::unique_ptr<Model>> models;
    // A model was given its battle model's cdrom2 mesh + texture (fx_hd_counterpart), or a texture mod can replace its models' tiles
    // or the atlases of its overlay's packets: rebuilt on an art switch.
    bool art_dependent = false;
    // render::texture_registry::generation() the mesh tiles were composed for.
    unsigned tile_gen = 0;
    FxGpu() = default;
    FxGpu(const FxGpu&) = delete;
    FxGpu& operator=(const FxGpu&) = delete;
  };
  FxGpu* fx_gpu_for(const std::shared_ptr<const FxPack>& pack);
  // A pack model read and decoded (fx_read_models, on any thread): its entry name, the page its name binds (none = HD art: the stem's
  // cdrom2 mesh + texture) and the asset. A model on its own pages also has its texture mods resolved and its texture uploads prepared
  // there (`prepared`, under the texture registry's `generation`). fx_make_models gives each its GPU copy and pose on the render thread.
  struct FxModelRead {
    std::string name;
    std::optional<FxModelPage> page;
    std::string stem;
    assets::ModelAsset asset;
    render::ModelUploads uploads;
    unsigned generation = 0;
    bool prepared = false;
  };
  // One pack's FxGpu built in steps: the pack read, the sprite bank, the sprite sheets (in slices of the budget), the mesh bake, the mesh
  // textures (in slices), the mesh buffers, the HD mesh index (in slices), the model read, the models and the overlay's atlases (in slices).
  // fx_gpu_step runs one step (true = finished: the result is in fx_gpu_, or `failed`). The pack read and the model read run on a worker
  // thread: a step only looks whether its job is done, unless `wait` (the pack is needed now) makes it wait for it.
  struct FxGpuBuild {
    enum class Step { Pack, Sprites, SpriteSheets, Meshes, MeshTextures, MeshBuffers, HdIndex, ModelRead, Models, OverlayAtlases, Done };
    // The pack's fx_gpu_ key (FxPack::gpu_key): an effect id, a charge pack's, or a named element pack's, which comes with `pack` set.
    int eid = -1;
    std::shared_ptr<const FxPack> pack;
    std::unique_ptr<FxGpu> gpu;
    effects::EffectBank bank;
    effects::GpuEffects::Which sheets = effects::GpuEffects::Which::All;
    render::StageCreateJob mesh_job;
    std::future<std::shared_ptr<FxPack>> pack_job;
    std::future<std::vector<FxModelRead>> model_job;
    Step step = Step::Pack;
    bool failed = false, wait = false;
  };
  bool fx_gpu_step(FxGpuBuild& build, double budget_ms);
  // A bespoke overlay's atlas `index` (a texture per mesh texture of the pack, empty where it has no usable image), appended to gpu's
  // textures and sets.
  void fx_make_overlay_atlas(FxGpu& gpu, const assets::StageAsset& st, size_t index);
  // battle.prd's meshes (once per scene).
  FxGpu* fx_gpu_resident(const FxResident* resident);
  // The mods' tile replacements of a mesh asset (render/stage_tiles.h): applied before its GPU copy is made (`fresh`), and again, with the object
  // textures re-uploaded, when the mod overlay changed since.
  void fx_apply_mesh_tiles(FxGpu& gpu, assets::StageAsset& asset, bool fresh);
  // Sprite type 20: the pack's type-0x0B models, read in `hd` art (no state of the view is written: a worker thread runs it), then made.
  std::vector<FxModelRead> fx_read_models(const FxPack& pack, bool hd) const;
  void fx_make_models(FxGpu& gpu, std::vector<FxModelRead>& reads);
  // HD art: when the pack Mdl `mdl` is a byte copy of a battle model's disc mesh (S1) + skeleton (S2) and its texture page (8 bpp at halfword
  // (img_x, img_y), CLUT row (clut_x, clut_y)) holds that model's disc .ltd / .ltc main image + CLUT row 0, and the model has a cdrom2 (HD)
  // variant: `out_mdl` = mdl with the cdrom2 S1, `out_vram` = vram with the cdrom2 image + CLUT written at the same place. Returns the stem.
  // Reads the HD mesh index as it stands (the build's HdIndex step completes it first).
  std::string fx_hd_counterpart(ByteSpan mdl, const import::Vram& vram, int img_x, int img_y, int clut_x, int clut_y, Bytes& out_mdl,
                                import::Vram& out_vram) const;
  // FNV-1a of the disc S1 -> battle model stems with a cdrom2 .obj, built once per session by fx_hd_mesh_index, one file at a time until
  // about `budget_ms` of wall time is used (true = complete); fx_hd_mesh_files_ = the files still to read, the last one next.
  std::unordered_map<u64, std::vector<std::string>> fx_hd_mesh_index_;
  bool fx_hd_mesh_indexed_ = false;
  std::optional<std::vector<std::string>> fx_hd_mesh_files_;
  bool fx_hd_mesh_index(double budget_ms = 1e9);
  void fx_draw_models(const render::Frame& frame, const render::Letterbox& lb, FxGpu& gpu,
                      const std::vector<effects::EmitterSystem::MeshInstance>& inst);
  // A PC's weapon mesh is registered under the two-digit character number ("02" = Guile, "19" = Glenn, "37" = Sneff, "39" = Doc: the names
  // the weapon techs' mesh sprites use). The present PC whose equipped weapon mesh `name` denotes, or -1.
  int fx_weapon_mesh_unit(std::string_view name) const;
  // Mesh sprites (type 14) that resolved to a PC's weapon: drawn rigidly at the object's placement, like the pack models.
  void fx_draw_weapon_meshes(const render::Frame& frame, const render::Letterbox& lb,
                             const std::vector<std::pair<int, const effects::EmitterSystem::MeshInstance*>>& inst);
  // At the pack's registration a type-0x19 entry 'tech' / 'tec1'..'tec5' becomes the external clip set of the caster with that acting-list
  // index, any other name that of every caster and target. Dropped at the pack end.
  void fx_hang_clip_packs(const FxPack& pack);
  // One pack clip entry on one unit.
  bool fx_hang_clip(int eid, const std::string& name, const Bytes& data, int unit);
  // An overlay (kamei / lasbos ops 0x101 / 0x102) replaces the battle stage: -1 frees it, 0..99 bg_NN, 100 battle/bg/kamei, kStageSlot + e slot e.
  void fx_swap_stage(int stage);
  void fx_drop_clip_packs();
  // Effect mesh objects drawn in the last frame (trace).
  size_t fx_mesh_instances_ = 0;
  // unload_scene.
  void fx_reset_scene();

  // ui (battle_view_ui.cpp)
  enum class Tgt { Enemy, EnemyAll, Ally, AllyAll, Self };
  Tgt target_mode(int cell) const;
  void enter_target(Tgt mode);
  std::vector<int> target_candidates() const;
  // Index into `targets` where the target cursor starts (the PC's remembered target, by the pending command's target order).
  int target_start(const std::vector<int>& targets) const;
  // The `targets_` index a left (-1) / right (+1) press moves the target cursor to (bhud::target_step).
  int target_step(int dir) const;
  void build_command_ui();
  void build_element_ui();
  // The element menu's description window with Detail panel tweaks, its rows from x `text_x`.
  void element_description(int id, float text_x);
  // Dopplegang (element 238): the creature pick list and the form change. open_dopple: element 238 confirmed on the active PC's grid builds
  // the list and opens the window; apply_form: Battle::transform + the unit's model / scripts / idle (form < 0: back to the character);
  // apply_pip_form: Pip's form change (the unit's kind byte is new: rebind its model).
  void open_dopple();
  void build_dopple_ui();
  void apply_form(int unit, int form);
  void apply_pip_form(int unit);
  // Party swap (battle::BattleOptions::party_swap): the command menu's Swap row (above Run Away) opens the list of the characters that can come in. The
  // action: the leaving model hops back (its return script, S5 entry 3, to a stand point kSwapBack behind its spot) while it fades out
  // (kSwapFadeOut ticks); then the newcomer's model is bound in the slot kSwapRunFrom behind its spot and runs in (clip 3, the run clip of
  // the flee script) over kSwapRunIn ticks while it fades in as the spawn script does, and stands idle there.
  void open_swap();
  void build_swap_ui();
  void bind_swapped_unit(int unit);
  static constexpr int kSwapFadeOut = 24, kSwapRunIn = 30, kSwapCap = 120;
  static constexpr float kSwapBack = 3000.0f, kSwapRunFrom = 1800.0f;
  // Camera case 8 on the pack's act0 model (slot A).
  bool pa_ref_point(int attach, std::array<float, 3>& point, float& yaw) const;
  // battle_view_trail.cpp: the blink state of a unit whose model changed.
  void trail_eye_reset(int unit);
  // The hensin overlay's form phases.
  void fx_form_phase(int phase);
  // An overlay writes a unit's idle-pose word; a unit at idle restarts its idle script.
  void fx_set_pose(int unit, int pose);
  void build_result_ui();
  void auto_pick();
  void auto_pick_heuristic();
  void auto_chain();

  // hud
  void build_hud();
  void keep_cast_header();
  void build_camera_overlay();
  // Plain HUD text (dev overlay, the standalone result / game-over stub): RDE battle font (slot 2) at 0.42 x scale_mul, canvas units.
  void add_text(const std::string& text, float x, float y, u32 color, int align = 0, float scale_mul = 1.0f);
  void add_rect(float x, float y, float w, float h, u32 color);
  // The element colour icon of colour index `colour` (0..5) centred on canvas (cx, cy), `size` wide; `light` (0..255) dims it. Always drawn: the
  // callers decide whether the symbols or the enemy-colour assist ask for it.
  void add_icon(int colour, float cx, float cy, float size, int light = 255);
  // The icon of an element colour at PS1 position (x, y) of an element name plate, while the symbols are on.
  void add_plate_symbol(int colour, float x, float y, int light = 255);
  // One icon per slot of the drawn field ring, right of the ring, while the symbols are on.
  void build_ring_symbols();
  void add_panel(float x, float y, float w, float h);
  // The PS1 battle window: black fill, 1 px white line, chamfered top-right / bottom-left.
  void add_box(float x, float y, float w, float h, bool fill = true);
  void add_bar(float x, float y, float w, float h, float frac, u32 fill);
  // A grid minimap plate at canvas (x, y): colour set 0..6 as add_name_plate, anything else the empty plate. HD art draws menuelem_N
  // stretched to w x h, Classic art and disc mode the PS1 sheet's plate at its own size.
  void add_plate(int plate_colour, float x, float y, float w, float h, u32 tint = 0xFFFFFFFFu);
  // An element name plate (120 x 16 PS1 px from PS1 (x, y)): colour set 0..6 (green white black red yellow blue, all colours), the
  // greyed set when `used`; frames 1..3 steady, 4..10 the slide.
  void add_name_plate(bool used, int plate_colour, int frame, float x, float y, u8 opacity = 255);
  struct Tex;
  void add_img(const Tex& tex, float x, float y, float w, float h, float u0 = 0, float v0 = 0, float u1 = 1, float v1 = 1, u32 tint = 0xFFFFFFFFu, int blend = 0);
  // The red diamond menu cursor with its top-left at canvas (x, y): the 9 x 8 diamond and the 7 x 8 turned one alternate every 16 ticks.
  void add_menu_cursor(float x, float y);
  // RDE battle text list entry at PS1 draw coordinates (x, y), sx = 4, sy = 960 / 216: `flags` = style | 0x10000 (JP font) | 0x20000 (non-JP
  // font); `colour` = PS1 colour word 0x00BBGGRR. Picks the font slot, multiplier, shrink rule and colour helper of the style. Both art
  // modes: only the font files differ (ui::font::FontSet small_ / large_).
  void btext(int flags, const std::u32string& text, float x, float y, u32 colour);
  // A btext style's font slot and size multiplier (style 0xB8's first-entry shrink aside) and whether the font is the JP one.
  struct BtextFont {
    int slot;
    float mul;
    bool jp;
  };
  BtextFont btext_font(int flags) const;
  // The PS1 width of one line of `text` in a btext style without a shrink rule, in the RDE fonts.
  float btext_width(int flags, const std::u32string& text);
  // Canvas units.
  void add_text_op(int slot, std::u32string text, float x, float y, const ui::font::Ink& ink, float scale, int align);
  // cmnmes XLAT of a JP key in the current language.
  std::u32string xlat(const char* jp, const char32_t* fallback);
  // An element or tech name in the current language (sysmes group 0x17), else the built-in table's.
  std::string element_name(int id);
  // HIT% menu cursor after each hit (option "Battle attack select: Auto").
  void chain_auto_cursor();
  size_t op_count() const;
  // WideHudEdges: ops_[from..] -> edge group (-1 left, 1 right, 2 pinned) + extra canvas shift.
  void set_group(size_t from, int grp, float shift = 0.0f);
  // The battle window skin (battle_04.tim 'win1'): outer rect in canvas units.
  void add_skin_box(float x, float y, float w, float h);
  // Target cursor, info window and the camera-mode hint (Ui::Target; the Dopplegang list: no hint).
  void build_target_ui(bool cam_hint = true);
  bool enemy_colour_shown(const battle::Unit& unit) const;
  void build_message_window(const std::vector<std::pair<std::u32string, u32>>& lines);
  void load_hud_art(const vfs::Vfs& vfs);
  // battle_view_ps1hud.cpp: disc mode (no RDE `hd` archive) draws the PS1's own battle HUD sheets at the PS1's coordinates.
  void load_ps1_hud(const vfs::Vfs& vfs);
  // Decodes battle.prd's HUD sheets into sheet_frames_ and the two atlases (both data sources; RDE's Classic art draws the element grid
  // minimap from them).
  std::optional<import::HudArt> load_ps1_sheets(const vfs::Vfs& vfs);
  // Frame `frame` (1-based) of HUD sheet `type` (import::kHudSheetNames, type = 4 x index) with its origin at PS1 (x, y). `colour` = PS1
  // colour word (0x80 per channel = unchanged); `mode` 0 opaque, 1..4 the semi-transparent texels blended as (B + F) / 2, B + F, B - F,
  // B + F / 4, the others opaque.
  void add_sheet(int type, int frame, float x, float y, u32 colour = 0x808080, int mode = 0);
  // The same frame with its picture's top-left corner at PS1 (left, top).
  void add_sheet_at(int type, int frame, float left, float top, u32 colour = 0x808080, int mode = 0);
  // A w x h rectangle of a frame's picture at (dx, dy) from the frame's origin, opaque, its top-left at PS1 (left, top).
  void add_sheet_cut(int type, int frame, int dx, int dy, int w, int h, float left, float top);
  // A name in the battle font (sheet 0x04 glyph frames) from PS1 (x, y), at most `max_glyphs` glyphs; returns the pen's end x.
  float add_sheet_name(std::u32string_view text, float x, float y, u32 colour = 0x808080, int max_glyphs = 6);
  // The battle-font glyph frame of a character (0 = none).
  int sheet_glyph(char32_t ch) const;
  void ps1_field_ring();
  void ps1_party_panels();
  // The target info window of unit `unit`, or of a side when `side` (the side label) is not empty.
  void ps1_target_info(int unit, const std::u32string& side);
  // [Cheats] EnemyHpBars: whether `unit` gets a bar, in the target window / over the enemy (the mode, the placement and the defeated query).
  bool enemy_hp_bar_on(int unit, bool over_enemy) const;
  // The bar of an enemy: a black frame, a dark track and the fill, `width` PS1 px wide at PS1 (x, y) 4 rows high.
  void add_enemy_hp_bar(int unit, float x, float y, float width);
  // A bar's fill from canvas (left, top) on a track `track` PS1 px wide and 2 rows high: `fill` px in `colour`; with [Game] BarChangeFlash
  // the moving edge is `edge_offset` px from the fill and the part between them is drawn in red (a loss) or green (a gain).
  void add_bar_fill(float left, float top, float track, float fill, float edge_offset, u32 colour);
  // [Game] PartyHpBars: the HP bar of party unit `unit` on its panel at PS1 (px, py).
  void add_party_hp_bar(int unit, float px, float py);
  // [Game] PartyHpBars: the frame ops from `from` on of the panel at PS1 row py grown up by `lift` rows (three bands, the middle stretched).
  void stretch_panel_frame(size_t from, float py, float lift);
  // The stamina bar of party unit `unit` on its panel at PS1 (px, py).
  void add_stamina_bar(int unit, float px, float py);
  // How far the moving edge of unit `unit`'s HP flash is from its shown HP, in px of a `track` px bar (0 without BarChangeFlash).
  float hp_flash_offset(int unit, float track) const;
  // [Game] BarChangeFlash: the flashes follow the shown HP and stamina, once a tick before the HUD is built.
  void follow_bar_flashes();
  // The unit's flashes start again from its next value without a change (a battle start, a party swap).
  void reset_bar_flashes(int unit);
  // The thin bars over the living, shown enemies (and their numbers).
  void build_enemy_hp_bars();
  void rebuild_ring();
  // The field ring of the presented action (the rules run ahead of the replay) and the cell shift that walks the drawn ring toward it.
  std::array<int, 3> presented_ring() const;
  void step_ring();
  // The drawn ring has reached the presented ring: the next action group waits for the shift.
  bool ring_settled() const;
  void build_party_panels();
  // The status plate column of one unit (status_plates.h): the right column for the active PC, the left one for the target cursor unit.
  void build_status_plates(int unit_index, bool right);
  // The same column for a status word (party swap's list: a benched character's).
  void build_status_plate_column(u32 lo, bool right);
  void build_field_ring();
  // The element-trap block under the field ring, for the presented action (like the ring).
  battle::TrapHud presented_trap() const;
  void build_element_trap();
  // The star count beside the field ring while the drawn ring is one colour.
  void build_star_count();
  void build_colour_row();
  void replay(const render::Frame& frame, const render::Letterbox& lb, float alpha);
  // draw_ui is replaying into the PS1-resolution target (replay derives the picture rectangle from `lb`).
  bool ui_pass_ = false;
  void nine_slice(render::TexRef set, float tw, float th, float x, float y, float w, float h, float corner_src, float corner_dst, u32 color);

  render::GpuContext* ctx_ = nullptr;
  const vfs::Vfs* vfs_ = nullptr;
  render::SpriteBatch* sprites_ = nullptr;
  render::MeshPipeline* meshes_ = nullptr;
  render::CharacterShading character_shading_;
  bool spell_lights_shown_ = false, spell_rim_ = false, cast_tint_ = false;
  // [Shaders] CastGlow: each unit's glow (0..1, eased per tick) and its element colour.
  std::array<float, battle::kUnits> cast_glow_{};
  std::array<std::array<float, 3>, battle::kUnits> cast_glow_rgb_{};
  void cast_glow_tick();
  // The character shading of unit `unit`'s draws this frame: the base, the spell colour on the rim, the unit's cast glow.
  render::CharacterShading unit_shading(int unit) const;
  const data::GameTables* tables_ = nullptr;
  audio::Mixer* mixer_ = nullptr;
  bool hd_ = true;
  // set_texture_filter: -1 = by art mode.
  int linear_filter_ = -1;
  bool ready_ = false;
  // auto_: command picks; auto_confirm_: pages / windows confirm themselves.
  bool auto_ = false, auto_confirm_ = false;
  bool cursor_memory_ = false, auto_accuracy_ = true;
  // Per-PC last command-menu row (kept with the option) and last confirmed target (3 at battle start): the next ring opens on it.
  int top_mem_[battle::kPcSlots] = {};
  int tgt_mem_[battle::kPcSlots] = {3, 3, 3};
  // Element list slide: state 0 idle, 1 plates sliding in, 3 sliding out, 4 out (the next level's plates load); idx = the index into the
  // x / frame tables, dir = 1 after Right, shown = the level whose plates are on screen (-1 = menu closed), age = ticks in the state.
  int elem_state_ = 0, elem_idx_ = 0, elem_dir_ = 1, elem_shown_ = -1, elem_age_ = 0, elem_x_ = 8;
  // The chosen plate floating to (8, 22) while the target is picked (cast_header.h); hdr_on_ = the command is an Element in target
  // selection / waiting for its action start; hdr_row_ = level of the chosen cell (the %+d label).
  bseq_hdr::FloatHeader hdr_;
  bool hdr_on_ = false;
  int hdr_row_ = 0;
  int hdr_cell_ = -1;
  // One tick of the slide machine; false = the menu takes no input this tick.
  bool elem_slide_step(int level);
  int debug_ui_ = 0;

  render::StagePipeline stage_pipe_;
  // [Shaders] Ssao / DepthOfField (set_post_fx); created when first used. post_fx_focus_ = the eased camera z in focus (< 0 = none yet),
  // post_fx_amount_ = the eased share of the blur (0 while no unit is in the picture), post_fx_tick_ = the tick they were eased to.
  render::PostFx post_fx_;
  bool ssao_ = false, dof_ = false;
  float post_fx_focus_ = -1.0f;
  float post_fx_amount_ = 0.0f;
  int post_fx_tick_ = 0;
  float post_fx_ao_range_ = 0.0f, post_fx_focus_range_ = 1.0f, post_fx_blur_strength_ = 1.0f;
  // The post-processing of the picture drawn so far (stage, units, weapons): the view depth, the passes and their result over it.
  void draw_post_fx(const render::Frame& frame, const render::Letterbox& lb, const render::Rect& scissor, const render::Mat4& view_proj,
                    const render::Mat4& view);
  // [Enhancements] Lighting; created when first used.
  render::ShadowPipeline shadow_pipe_;
  bool shadow_pipe_failed_ = false;
  // Per unit, the last for the pseudo-actor: the eased part of its shadow that is the spell's (render::spell_shadow_share) and the eased slope of that shadow.
  struct ShadowLean {
    float share = 0, slope_x = 0, slope_z = 0;
  };
  std::array<ShadowLean, battle::kUnits + 1> shadow_lean_{};
  // tick_count_ of the last easing step.
  int shadow_tick_ = -1;
  std::vector<StageScene::ShadowCaster> shadow_casters_;
  // The stage's object scripts + mesh instances (stage_scene.h).
  StageScene stage_scene_;
  Cam cam_;
  float clear_[3] = {0.05f, 0.05f, 0.08f};
  BattleCamera camera_;
  // Stage + battle.prd cameras / sequences.
  CamBank bank_;
  BattleAudio audio_;
  bool boss_scene_ = false, field_battle_ = true;
  // StartOptions::intro_live of the battle running.
  bool intro_live_ = false;
  // PCs not yet placed while a held intro (timeline op 0x73) runs.
  std::array<bool, battle::kUnits> unplaced_{};
  // Battle id word > 0x1FF: the stage's 'boss' timeline instead of a random bti*.
  bool direct_id_ = true;
  // StartOptions::flags of the running battle.
  int start_flags_ = 0;
  struct LoadJob {
    int scene = -1;
    std::vector<battle::PartyMember> party;
    StartOptions opt;
    int step = 0;
    bool done = false, failed = false, has_prd = false, block = false, wait = false, again = false, stage_begun = false;
    // battle/bg/bg_NN.
    std::string base;
    Bytes prd, ctd;
    // The shared effect sheets being uploaded in slices (the library step).
    effects::EffectBank fx_bank;
    std::shared_ptr<effects::GpuEffects> fx_lib;
    double ms = 0;
    std::chrono::steady_clock::time_point t0;
  };
  std::unique_ptr<LoadJob> load_;
  void run_load_step(LoadJob& job);
  bool finish_start();

  // rules
  std::unique_ptr<battle::GameRng> rng_;
  // The Rand op of the spawn scripts (their opening wait): own stream, seeded with the battle seed.
  mutable std::minstd_rand spawn_rng_;
  // The scene's .pac scripts drive the enemies (loader set in init).
  battle::pac::ScriptedBrain brain_;
  std::unique_ptr<battle::Battle> battle_;
  ModelCache model_cache_;
  int scene_id_ = 0;
  std::array<Visual, battle::kUnits> vis_{};
  std::vector<Pop> pops_;
  // Floating text: a label lives kFloatTicks ticks. Over the unit it is centred on the unit's number anchor, one row above each earlier
  // live label of that unit; a panel line (`panel`) is flown at the unit's panel (panel_line_*).
  static constexpr float kFloatTicks = 60.0f;
  struct FloatLabel {
    std::u32string text;
    int unit = -1, ax = 0, ay = 0, row = 0;
    int tone = 0, number = 0;
    bool panel = false;
    // Flown as a number (Pop kind 4, or a panel line's pops): kept here only so a repeat of it is not shown twice.
    bool popped = false;
    float age = 0;
  };
  std::vector<FloatLabel> float_labels_;
  std::array<u8, bfloat::kKindCount> float_text_{};
  // The tones' colours, 0x00BBGGRR (the addon's colour settings; bfloat::kToneColour by default).
  std::array<u32, bfloat::kToneCount> float_tone_ = bfloat::kToneColour;
  // Any kind on (the rules record TextEvents): off, the view floats nothing and keeps every status message.
  bool float_any_ = false;
  bool hide_status_messages_ = false;
  bool hide_steal_messages_ = false;
  bool hide_seal_messages_ = false;
  bool hide_guard_messages_ = false;
  // The events whose action-end texts wait for the action to finish.
  std::vector<battle::ActionEvent> float_after_;
  std::deque<LogLine> log_;

  // action playback
  std::deque<std::vector<battle::ActionEvent>> queue_;
  Act act_;
  std::vector<Pending> pending_;
  // The attack-hand toggle starts at 1 with the battle overlay: the first attack plays hand 0 ("_s00").
  int hand_toggle_ = 1;
  int intro_ticks_ = 0;
  // Ticks the intro timelines / stage emitters run while the battle loads behind the field transition (a field battle's `bti*` is cut when the
  // first PC's load ends, about 98 ticks in).
  static constexpr int kBtlinitLoadTicks = 98;
  // The party intro timeline waiting for the load to end (pli_after_load_, a field battle) or for the bti* intro to end (scripted / held).
  std::string pli_pending_;
  bool pli_after_load_ = false;
  // The stage intro timeline picked at the start, until start_stage_intro runs it.
  std::string intro_pending_;
  bool intro_started_ = false;
  void start_stage_intro(bool preroll);
  enum class Finish { None, Victory, Wiped, Fled } finish_ = Finish::None;
  // A wipe: 14 + 14 idle frames, then the fade to black over 0x3C ticks.
  static constexpr int kWipeIdle = 28, kWipeFade = 0x3C;
  // A wipe by an action that landed Frozen: the battle runs this many ticks more before it ends.
  static constexpr int kFrozenWipeHold = 0x78;
  // Running away: the battle loop ends right after the Run confirm and `bto0` starts after the 14 + 14 teardown frames, 31 ticks after the
  // confirm; the party's run scripts play on meanwhile. kFledFade = the fade of a stage without `bto0`.
  static constexpr int kRunTicks = 1, kOutroDelay = 28, kFledFade = 60, kOutroCap = 600;
  // Running away with pilfered loot: the escape waits kLootDropWait more ticks; the system window (btmes row 5) opens kLootDropMsg ticks into it.
  static constexpr int kLootDropWait = 80, kLootDropMsg = 40;
  bool fled_outro_ = false;
  int finish_ticks_ = 0;
  // Victory music: the song change to the victory song is requested this many ticks after the win (BattleAudio::change_song).
  static constexpr int kVictorySongChange = 43;
  // The victory song still to start (-1 = none).
  int victory_song_ = -1;

  // ui
  Ui ui_ = Ui::Intro;
  int active_pc_ = -1;
  // With a companion, the hit stack belongs to one PC and switching characters clears it.
  void assign_active_pc(int pc);
  // SFX 0x16 owed when the command menu opens again after nobody could act.
  bool menu_chime_ = true;
  int top_cursor_ = 0, chain_cursor_ = 0, cell_ = 0, target_cursor_ = 0;
  int companion_row_ = -1;
  int companion_retarget_ = -1;
  mutable std::array<float, battle::kUnits> companion_sx_{};
  mutable std::array<bool, battle::kUnits> companion_sx_ok_{};
  bool companion_ok_ = false;
  bool companion_active_ = false;
  // The HIT% visit's stamina budget (Battle::hit_budget), taken while the top menu runs; each accepted strength pick takes its cost.
  int hit_budget_ = 0;
  // The HIT% box stays up from the target confirm through the run-up and every hit it starts, while the menu waits (Ui::Wait): it is drawn
  // and its cursor moves. A strength pick taken while a hit runs waits in hit_queue_ (at most kHitQueue picks) and starts when that hit's
  // action ends; the waiting picks are dropped when the PC's turn ends first.
  static constexpr size_t kHitQueue = 4;
  bool hit_box_ = false;
  std::vector<int> hit_queue_;
  // Leaving the HIT% menu: the PC the top menu reopens on once the leaving PC is home (-1 = menu_pc_after); pass_switch_ = it was a switch
  // key, so the menu entry starts again with SFX 0x16.
  int pass_pc_ = -1;
  bool pass_switch_ = false;
  // The Dopplegang pick list: -1 = the character's own form (entry 0), then the pool slots ascending. dop_cur_ = cursor entry (2 per row),
  // dop_top_ = first visible row (6 rows show), dop_max_ = the first-row clamp 1 + ceil((n8 - 11) / 2) with the BYTE creature count n8 (>= 0),
  // dop_named_ = inline names the text renderer has finished (the scroll gate), dop_typing_ / dop_left_ = the renderer's position: the entry
  // being uploaded and its glyphs still to go, dop_len_ = glyphs per entry (the names as drawn).
  std::vector<int> dop_list_;
  int dop_cur_ = 0, dop_top_ = 0;
  // The party swap list: the character ids that can come in (battle::Battle::swap_candidates) and the cursor row.
  std::vector<int> swap_list_;
  int swap_cur_ = 0;
  // The swap list's first shown row: it moves only when the cursor would leave the window.
  int swap_top_ = 0;
  int dop_max_ = 0;
  int dop_named_ = 0;
  int dop_typing_ = 0, dop_left_ = 0;
  std::vector<int> dop_len_;
  // Entry k's name (the caster's, or sysmes 0x19 of the slot).
  std::u32string dop_name(int index);
  // One frame of the text renderer over the list text.
  void dop_type_step();
  // The picked Dopplegang form (-2 none, -1 own), applied by the hensin overlay's swap phase or at the action's end; pending_evolve_unit_ =
  // Pip's form change waiting for the tumaru overlay's swap op (or the action's end).
  int pending_form_ = -2, pending_form_unit_ = -1;
  int pending_evolve_unit_ = -1;
  // The unit whose form swap the action's end shows again (the swap keeps it hidden behind the pack's stand-in figure); -1 none.
  int form_show_unit_ = -1;
  // active_pc_ stands at engaged_target_ and picks hits from the percentage menu; engaged_after_cast_ = an element was cast from the
  // engaged spot: return afterwards; engage_arrive_ = the approach act is running.
  bool engaged_ = false;
  int engaged_target_ = -1;
  // An enemy action ran while the PC stood at its target: its next attack selects the approach shot again.
  bool engage_interrupted_ = false;
  bool engaged_after_cast_ = false;
  bool engage_arrive_ = false;
  std::vector<int> chain_;
  battle::Command pending_cmd_;
  std::vector<int> targets_;
  Tgt tgt_mode_ = Tgt::Enemy;
  bool finished_ = false;
  std::vector<std::string> route_events_;
  bool paused_ = false;
  // The OC_ROUTE_ELEM / OC_DEV_VAR dev hooks ran.
  bool route_elem_done_ = false;
  // set_route_trace's sink and clock (null = off).
  std::vector<std::string>* rtrace_ = nullptr;
  const u64* rtrace_tick_ = nullptr;
  std::string trace_table_name(const bseq::Table* table) const;
  void trace_seq(std::string_view seq, const assets::SeqCmd& cmd);
  // Harness actions begun since start() (debug_actions).
  int debug_actions_ = 0;
  bool dev_var_done_ = false;
  // The host shows BattleResults after a victory (set_external_results).
  bool external_results_ = false;
  // Actor and kind of the last command the player confirmed (which PC the menu reopens on).
  int last_actor_ = -1;
  battle::Command::Kind last_kind_ = battle::Command::Kind::Attack;
  // Last Element grid cell / resolved element id (companion cast plate); -1 when the last command was not an Element.
  int last_cell_ = -1;
  int last_element_id_ = -1;
  // sysmes.txt (element descriptions), bound to the vfs in init().
  import::LangTables lang_tables_;
  DiscIndex discs_;
  import::Lang lang_ = import::Lang::En;
  // Occupied cells of one grid level (row) of the acting PC, slot order.
  std::vector<int> level_slots(int level) const;
  // Menu-time facing, the L1 / R1 PC switch, the DYNAMIC-camera translucency (battle_view_action.cpp).
  void sync_menu_facing();
  // Top command menu or attack target ring: +1 next / -1 previous PC that can act (plays SFX 0x16, the ring SFX 6); with nobody else the
  // menu re-enters on the same PC. Always restarts the menu entry and the PC's idle.
  void switch_active_pc(int dir);
  // The PC a switch key passes the menu to: +1 next / -1 previous that can act, the active PC itself when nobody else can.
  int switch_target(int dir) const;
  // The menu entry: whenever the command menu reaches a PC (battle start, the end of a PC's turn, L1 / R1, a PC that can act again, the end
  // of enemy actions) its window grows for kEntryGrowTicks ticks, drawn as the white outline. On the first tick after that with no action
  // running the menu state steps on, and on the next tick the top menu takes over: from then on it takes cursor moves and confirms and ends
  // the PC's guard, L1 / R1 one tick later. Input before that is dropped. An enemy action closes the window and the entry starts again after
  // it. A cancelled HIT% menu returns to the top menu without a new entry. entry_pc_ = the PC whose window opens or is open (-1 none);
  // entry_age_ = ticks grown; entry_ready_ = the menu state stepped on; entry_live_ = ticks since the top menu took over (-1 = not yet);
  // entry_chime_ = SFX 0x16 owed when the entry starts again after enemy actions. turn_open_ = a PC's command is still running: its end
  // starts the entry of the next menu PC.
  static constexpr int kEntryGrowTicks = 18;
  int entry_pc_ = -1, entry_age_ = 0, entry_live_ = -1;
  bool entry_ready_ = false, entry_chime_ = false;
  bool turn_open_ = false;
  void begin_menu_entry(int pc);
  void tick_menu_entry();
  // An enemy action runs or is next in line.
  bool enemy_turn_pending() const;
  // The PC's command turn has ended (its own action and return are over; enemy actions may follow).
  bool turn_over() const;
  bool menu_live() const { return ui_ == Ui::Top && entry_pc_ >= 0 && entry_pc_ == active_pc_ && entry_live_ >= 0; }
  // The growing command window outline while the entry runs.
  void build_entry_outline();
  // The HIT% pick meter left of the command box (battle_view_meter.cpp): one bar per recorded strength pick, stacked from the bottom,
  // red until its hit has ended, then grey, its left edge pulsing. The record outlives a visit the menu stays on (Cross, an enemy action
  // in between) and is cleared by a menu re-entry or once it holds more than kMeterSteps stamina steps when a pick is added.
  static constexpr int kMeterSteps = 7;
  std::vector<int> meter_picks_;
  int meter_done_ = 0;
  int meter_pulse_ = 0;
  bool meter_pulse_up_ = true;
  // A hit that left the stamina below 10 closed the HIT% box: the meter stays through the return hop until the menu passes on.
  bool meter_tail_ = false;
  // The saved target: the PC whose visit an action of another unit interrupted (saved_pc_, -1 none) and the unit it attacked. While
  // saved_ok_ (the target was still on the field at the interruption) the PC's next top menu runs Attack on that target by itself;
  // once a leave key of the HIT% menu has cleared it, that PC's top menu clears the meter's record instead.
  int saved_pc_ = -1, saved_target_ = -1;
  bool saved_ok_ = false;
  void save_interrupted_target();
  bool resume_saved_attack();
  void saved_target_action_start();
  void saved_target_kill_end(int unit);
  bool hit_meter_shown() const;
  void hit_meter_pick(int strength);
  void hit_meter_clear();
  // A menu re-entry: the record and the saved target go.
  void hit_meter_reenter();
  void hit_meter_action_end(int actor);
  void hit_meter_drop_waiting();
  void tick_hit_meter();
  void build_hit_meter();
  // Every unit but the cursor unit while the DYNAMIC target camera is on.
  bool dynamic_translucent(int unit) const;
  Ui menu_face_ui_ = Ui::Intro;
  int menu_face_pc_ = -2, tgt_face_unit_ = -2;
  // Target selection camera mode: false NORMAL (zen0), true DYNAMIC.
  bool cam_dynamic_ = false;
  // Menu camera state: the PC orbited last tick (-1 = none, the next orbit pose is a cut), the target the DYNAMIC glide aims at (-1 = none),
  // the NORMAL glide to zen0 started for this target menu.
  int orbit_pc_ = -1, dyn_target_ = -1;
  bool menu_glide_ = false;
  // A battle-script cutscene (op 2C) takes the orbit's PC away until a command menu opens again; the begin event takes effect after the
  // next menu camera pass (the camera of the tick the action ended runs before the script resumes).
  bool orbit_blocked_ = false, orbit_block_next_ = false;
  // The orbit angle counter: +2 every video frame from the battle start, except while a PC's element command runs (from its cast phase to
  // the end of its group), so the orbit after a cast resumes where it stopped.
  int orbit_clock_ = 0;
  bool orbit_held_ = false;
  // The command menu's steps after a party element command: the ring step (at least kCastHandover - kCastHandoverTail ticks, longer while
  // the drawn ring still shifts), then kCastHandoverTail ticks (the units' facing goes home, the menu resets) before the next queued action.
  // Ticks left, set by end_group, counted down while no action runs. The menu does not pass or reopen before they have run out.
  int cast_handover_ = 0;
  // The PC whose element command ended last (-1 = none): the pack's last shot holds through the hand-over steps, and a menu passing to
  // another PC keeps it until that PC's top menu takes over; the orbit round the same PC starts with the hand-over's end.
  int cast_hold_pc_ = -1;
  static constexpr int kCastHandover = 10, kCastHandoverTail = 3;
  float time_ = 0;
  int auto_delay_ = 0;
  // Driver heuristic state (OC_BATTLE_AUTO_HEURISTICS).
  int auto_pc_ = -1, auto_target_ = -1, auto_step_ = 0;
  int tick_count_ = 0;
  // Video frames (60 Hz) since the view started, counting the frames fx_slow_skip() swallows (tick_count_ = game ticks, which a pack's slow
  // motion, ops 0x56 / 0x79, makes fewer): the time base of the reference captures (run frames) and of the OC_FX_* dev logs. dev_logged_frame_
  // = the last frame those logs were written for (fx_draw can run more than once per frame).
  int frame_count_ = 0, dev_logged_frame_ = -1;
  float result_age_ = 0;

  // timing
  platform::FixedStep stepper_;
  // The DRAW interpolation between the last two game ticks (fx_slow_alpha: spread over a slowed pack's gap); tick_alpha_ = the stepper's own
  // remainder, alpha_ during the ticks, so game logic that reads alpha_ is unchanged by the slow spread.
  float alpha_ = 0;
  float tick_alpha_ = 0;

  // text + panel art
  render::TextBatch text_;
  // RDE's 14 font slots; classic (original art) = the small_font_* files.
  ui::font::FontSet fonts_;
  // Keyboard glyphs after a key press, pad glyphs after pad input.
  bool kb_mode_ = false;
  // Detail panel tweaks: the element menu's description window, scrolled by line.
  ui::DescriptionOptions desc_;
  ui::ScrollText desc_text_;
  ui::ScrollKeys scroll_keys_;
  struct Tex {
    render::Texture tex;
    render::TexRef set;
    float w = 1, h = 1;
  };
  Tex white_, win_base_, win_frame_;
  // The Floating text labels' pictures (kLabelSlots slots of kLabelSlotH rows, init_label_art).
  Tex label_atlas_;
  // The captured field frame of the transition.
  Tex trans_;
  std::vector<u8> trans_px_;
  u32 trans_w_ = 0, trans_h_ = 0;
  bool trans_wait_ = false, trans_run_ = false;
  float trans_t_ = 0;
  // Battle start after the warp: white fade-in (the miya "fade" emitter), -1 = none.
  int white_ticks_ = -1;
  void free_transition();
  // HUD art: waku panel base / frame / active frame, gauge cells gg-1 / gg-2, field frame, damage digits, cursor frames, the field ring,
  // the HIT% caption leader (osak), pad / key glyph atlases, the camera icon, the element list plate (win4), the target info window
  // (waku-03), the red cursor diamonds (battle_11), the status icons (battle_34), the window skin halves (battle_04 STP / opaque texels) and
  // the script window's page / end cursor (battle_86, 8 x 16 PS1 px cells), the menu's scroll arrows (menutim_31, Detail panel tweaks), the
  // seven Chrono Cross colour row dots (16 x 16) and the party panel's colour status corners (waku-04..09, one per colour index).
  enum HudTex { kHWakuBase, kHWaku, kHWakuAct, kHGg1, kHGg2, kHField, kHDigits, kHCursor, kHRing, kHOsak, kHPad, kHCam, kHWin4Base, kHWin4Frame,
                kHWaku03, kHKeys, kHDiamond, kHStatus, kHSkinSemi, kHSkinOpaque, kHPageCur, kHRoll, kHColourDot, kHWakuColour = kHColourDot + 7,
                kHCount = kHWakuColour + 6 };
  std::array<Tex, kHCount> hud_;
  // 12 cell masks, 208x112 each (elementfield/a01..a12.bmp).
  std::vector<u8> ring_masks_;
  // The drawn ring: 12 cells, 4 per slot (oldest slot first); ring_feed_ holds the cells still to shift in at the newest end, ring_tick_ the
  // tick of the last shift.
  std::array<int, 12> ring_cells_{};
  std::array<int, 12> ring_feed_{};
  int ring_feed_count_ = 0, ring_tick_ = 0;
  bool ring_cells_set_ = false;
  // An action presented since the last shift repainted the whole ring: the next shift feeds all 12 cells.
  bool ring_repaint_seen_ = false;
  // The Chrono Cross colour row as last shown (colour + 1 per dot, 0 = empty).
  std::array<u8, 7> colour_row_{};
  std::array<int, 12> ring_key_{-2, -2, -2, -2, -2, -2, -2, -2, -2, -2, -2, -2};
  // The all-colours cell's picture, 208x112 RGB (elementfield/battle_88.bmp); empty when missing.
  std::vector<u8> ring_rainbow_;
  // The element-trap block's colour marks (5 x 5 PS1 px, cut from the disc's battle sprite sheet 'etra'), by colour index green .. blue.
  std::array<Tex, 6> trap_marks_;
  // Damage digit ink ranges in battle_33.tim (HD px) + the "miss!" word as entry 10.
  std::vector<std::pair<int, int>> digit_x_;
  // battle_08_93: the item-like (record type 5) cast-header plate (120 x 16).
  Tex eplate_item_;
  // Element-list name plates battle_08_<T>_<n> / battle_76_<T>_<n> (120 x 16): [used * 70 + colour * 10 + frame - 1], frames 1..3 steady, 4..10 the slide.
  std::array<Tex, 140> eplate_;
  // menu/menuelem/menuelem_1..8 (empty, blue, green, black, red, white, yellow, rainbow), the minimap plates in HD art.
  std::array<Tex, 8> plates_;
  // Every frame of the PS1 HUD sheets packed into two nearest-sampled atlases, the texels with the semi-transparency bit and the others;
  // sheet_frames_[type / 4][frame - 1] = a frame's picture (offset from its origin and size in PS1 px, atlas UVs). Disc mode draws the
  // whole HUD from them, RDE data only the minimap plates in Classic art.
  bool ps1_hud_ = false;
  std::vector<std::vector<SheetFrame>> sheet_frames_;
  Tex sheet_semi_, sheet_opaque_;
  std::array<u8, 512> name_advance_{};
  import::JpGlyphs glyph_codes_;
  render::Sampler linear_, nearest_;

  // element effects
  Debug dbg_;
  BattleFxLibrary fxlib_;
  bool fxlib_ready_ = false;
  // The effect library's first init (fnd tables, particle.prd, battle.prd resident packs: ~16 ms) on a worker during the swirl.
  std::future<bool> fxlib_job_;
  std::unique_ptr<BattleFxRun> fx_;
  std::shared_ptr<const FxPack> fx_pack_;
  // The pack's pseudo-actor: the type-0x14 `act0` model of the running pack (ghost1's Dragon Rider dragon = the pack's type-0x0B `act0` Mdl;
  // oomono2 / jigoku's creature = model N of file group 0xE) with its own anmseq VM (the S5 entry 0 / the pack's type-0x1A `act0` table), pose,
  // mover and draw. Hidden until its script shows it; bound to the pack's lifetime (fx_end). `registered` = slot A holds the pack's act0 Mdl
  // but no overlay of ours runs its script (camera case 8 only); `own_table` = the model's S5 block (ghost1; the group-0xE class runs
  // FxPack::tables["act0"]); `handle` / `own_pose` = a group 0xE model and its pose; `fm` = the pack's own model (ghost1); `rx` / `rz` = the
  // SetRot x / z rotations (radians), ramped by `xz` (RotateT: 12.12 fixed angles stepped by (diff << 12) / n per tick); `abr` = -1 off, else
  // the ABR mode; `shadow` = the anmseq Shadow op set the drop shadow bit; `height` = model extent (computed on first use): the shadow's grey
  // fades with it.
  struct PseudoActor {
    bool on = false, hidden = true;
    bool registered = false;
    bseq::Vm vm;
    bseq::Table own_table;
    std::shared_ptr<ModelHandle> handle;
    UnitPose own_pose;
    FxGpu::Model* fm = nullptr;
    UnitPose* pose = nullptr;
    const assets::ModelAsset* asset = nullptr;
    const render::MeshModel* gpu = nullptr;
    float x = 0, z = 0, y = 0, px = 0, pz = 0, py = 0;
    float face_x = 0, face_z = -1, pface_x = 0, pface_z = -1;
    float rx = 0, rz = 0;
    struct XzRamp {
      int left = 0;
      int cur[2] = {0, 0}, step[2] = {0, 0};
    } xz;
    Visual::Move move;
    Visual::Turn turn;
    float scale[3] = {1, 1, 1}, scale_to[3] = {1, 1, 1}, scale_step[3] = {0, 0, 0};
    int scale_left = 0;
    int rgb[3] = {128, 128, 128};
    int abr = -1;
    struct Fade {
      bool on = false, plain = false;
      int left = 0, cur[3]{}, step[3]{}, to[3]{};
    } fade;
    bool shadow = false;
    float height = -1;
    int ticks = 0;
  } pa_;
  void pa_begin(const std::shared_ptr<const FxPack>& pack);
  void fx_queue_hits(bool number);
  void pa_tick();
  void pa_event(const bseq::Event& event);
  void pa_draw(const render::Frame& frame, const render::Letterbox& lb);
  // Model -> world, as pa_draw.
  render::Mat4 pa_matrix(float alpha) const;
  // FxModels::pseudo_attach (caster[-1] = the act0 model).
  bool pa_attach(int point, effects::Vec3& out);
  FxFrame fx_frame_;
  SpellLights spell_;
  std::map<int, std::unique_ptr<FxGpu>> fx_gpu_;
  // The unfinished prefetch builds (fx_prefetch_open), stepped in order.
  std::deque<FxGpuBuild> fx_prefetch_;
  // The resident library sheets, uploaded once per scene and shared by every pack's GpuEffects.
  std::shared_ptr<effects::GpuEffects> fx_lib_gpu_;
  const void* fx_lib_key_ = nullptr;
  render::ParticleBatch particles_;
  // The previous bank stays alive: the camera may still point into it.
  std::unique_ptr<CamBank> fx_cam_, fx_cam_old_;
  const CamBank* fx_prev_bank_ = nullptr;
  std::vector<bool> fx_fired_;
  // Units whose anmseq a pack sequence op (0x43 / 0x45 / 0x4F ...) armed during the pack start (fx_->start); the stock hosts' init tail comes
  // BEFORE those ops in retail and its arm is simply overwritten, so it must not re-arm them (fx_begin). fx_starting_ = inside fx_->start.
  std::vector<int> fx_armed_at_start_;
  bool fx_starting_ = false;
  std::array<bool, battle::kUnits> fx_hidden_{};
  // Presentation-side ghost word: the pac VM clears its ghost flag the moment the door script runs (synchronously, before the cast is
  // replayed), but retail's clears when the action ends. `ghost_view_` is set with the VM's flag and cleared only once no action is being
  // presented (fx_tick), so the unit stays undrawn until the pack's own ghost draws it.
  std::array<bool, battle::kUnits> ghost_view_{};
  // FxModel::conceal: a pack hid the model, drawn again only when the action is over.
  std::array<bool, battle::kUnits> fx_conceal_{};
  // battle_view_script.cpp: a set still waiting behind a Barrier in the script stream has not happened yet.
  bool ghosted(int unit) const;
  // A script-ghosted unit (brain_.hidden) a pack's entry has revealed: drawn until the script's ghost op clears it.
  std::array<bool, battle::kUnits> entry_shown_{};
  int fx_casts_ = 0, fx_shake_x_ = 0, fx_shake_y_ = 0;
  bool fx_faded_ = false;
  std::string fx_sound_key_;
  // The casting monster's own camera timeline (S6 'mag<k>') may start: only with a charge instance (colour action).
  bool model_cam_ = false;
  // Ticks since the charge's op 0x41; the pack shows kHandOverDelay ticks later (the hand-over runs at the top of the next 20 Hz pass).
  int fx_hand_wait_ = 0;
  static constexpr int kHandOverDelay = 3;
  // A cast is in its charge; the charge's op 0x41 was seen.
  bool fx_charge_ = false, fx_ready_ = false;
  // Ticks from the command confirm to the charge start.
  static constexpr int kCastLead = 12;
  // GTE depth cue state (battle effects op 0x2D ramps it, a pack start resets it): far colour in vertex-colour units (0x80 = neutral) and the
  // near / far range in world units. fog_raw_ = the stored values (the ramp space); fog_cur_ = what the GTE holds: SetFogNearFar leaves the
  // depth-queue factors untouched unless far - near >= 100, so a ramp to equal near / far freezes the last valid pair and fogs everything.
  struct Fog {
    float r = 128, g = 128, b = 128, near = 16384, far = 20480;
  } fog_cur_, fog_from_, fog_to_, fog_raw_;
  int fog_left_ = 0, fog_total_ = 0;
  // A sprite pass of this frame already ran (the HUD pass resumes it).
  bool fog_pass_ = false;
  // Depth-cue switch: op 0x24 on (and every actor gets the depth-cued renderer), op 0x6C off; off by default (battle start / effect start /
  // reset). Ops 0x49 / 0x4A / 0x4B give all / targets / casters back the plain renderer. Fog ramps (0x2D) show only while it is on.
  bool fx_fog_on_ = false;
  // Ticks until the stage lens flare returns after a pack's end hook.
  int fx_lens_wait_ = 0;
  // The stage fx_swap_stage loaded: its first sound entry (type 0x16) and its camera shot names (type 0x0C), in pack order.
  std::string fx_stage_sound_;
  std::vector<std::string> fx_stage_shots_;
  std::array<bool, battle::kUnits> fx_unit_fog_{};
  // Screen colour layers (sequence ops 0x2B / 0x2C): a full-screen quad (0,0)-(0x160,0x110) in effect-OT slot 5 (layer 0) / 6 (layer 1) while
  // its colour is not black; mode 0 opaque, 1..4 = ABR mode - 1.
  struct ScreenColour {
    float cur[3]{}, from[3]{}, to[3]{};
    int mode = 0, elapsed = 0, ticks = 0;
    bool ramping = false;
  };
  std::array<ScreenColour, 2> fx_screen_{};
  // Set at the battle main loop start; the first command-camera pass with no shot / timeline fades both screen colour layers to 0 over 10
  // ticks and clears it - what ends an intro's held colour (bg_41 `pli0` (255, 226, 156) additive).
  bool fx_screen_menu_clear_ = false;
  // Anmseq op 0x52: one more full-screen quad per op, colour from -> to over `ticks`, drawn with the effects under the HUD; mode 0 opaque,
  // else ABR mode - 1. Several can run at once.
  std::vector<ScreenColour> anm_screen_;
  void fx_screen_colour(int layer, const assets::SeqCmd& cmd);
  void fx_screen_tick();
  static void fx_screen_tick_layer(ScreenColour& screen);
  // Hide bits 0x1 / 0x100 set by the visibility ops; fx_hidden_ = any set.
  std::array<u16, battle::kUnits> fx_hide_bits_{};
  void fx_hide(const std::vector<int>& units, u16 bit, bool on);
  // 0 everyone, 1 the action's targets, 2 its casters.
  std::vector<int> fx_units(int which) const;
  // Per-unit model state set by stock sequence ops: colour (op 0x58; 0x80 = neutral), the shadow bit (ops 0x74 / 0x75), sideways facing
  // (op 0x76: yaw -0x400 / 0x400 by the side's x sign).
  struct FxUnitState {
    float rgb[3]{128, 128, 128}, from[3]{128, 128, 128}, to[3]{128, 128, 128};
    int elapsed = 0, ticks = 0;
    bool ramping = false, tinted = false;
  };
  std::array<FxUnitState, battle::kUnits> fx_unit_{};
  // The unit drop shadow bit is MODEL state that lives for the whole battle: set at model init, anmseq op 0x22 / 0x21 (S5 entry 8 of ki /
  // q_con2 / sakana / fate / tokikui: the unit's appearance) and pack ops 0x74 / 0x75 clear / set it; the effect start hook saves it per unit
  // and the end hook writes the saved bit back. shadow_off_ = the bit is clear; the saved copy starts clear too.
  std::array<bool, battle::kUnits> shadow_off_{}, shadow_saved_off_{};
  // The effect start hook: shadow_saved_off_ := shadow_off_; the end hook: shadow_off_ := shadow_saved_off_.
  void fx_hook_start();
  void fx_hook_end();
  // PS1 lit model path. The lit bit: sequence ops 0x61 / 0x62 (targets), 0x63 / 0x64 (casters), 0x68 / 0x69 (everyone) - not hide bits: the
  // model draw skips a model on the hidden bit only and takes the lit packer on the lit / semi bits. The light slots (written by the packs'
  // type-17 light objects, intensities zeroed by op 0x66) and the back colour (op 0x65 ramp, a pack's type-0x24 entry) are globals on the
  // PS1 and persist across packs within the battle.
  std::array<bool, battle::kUnits> fx_lit_{};
  // The anmseq light ramp walks the acting and target lists, not every unit.
  void fx_lit_lists(bool on) {
    for (const std::vector<int>* list : {&anchor_actors_, &anchor_targets_})
      for (const int unit : *list)
        if (unit >= 0 && unit < battle::kUnits) fx_lit_[static_cast<size_t>(unit)] = on;
  }
  effects::LightTable fx_lights_;
  struct FxAmbient {
    int cur[3]{0, 0, 0}, from[3]{0, 0, 0}, to[3]{0, 0, 0};
    int elapsed = 0, ticks = 0;
    bool ramping = false;
    // [Enhancements] Lighting: the same ramp as a stage multiplier (/ 128). Neutral (128) until a pack's op 0x65 first runs: the PS1 back
    // colour starts at 0 = "no pack lighting", which must not black the stage out, so the first ramp starts from 128 instead of 0. Only op
    // 0x65 moves it (not the anmseq 0x5E flash). Packs that end on a dark back colour (Fire Pillar, Magma Burst) never ramp it back: once
    // no effect run is live the multiplier eases to neutral, and every battle starts neutral.
    bool touched = false;
    float scur[3]{128, 128, 128}, sfrom[3]{128, 128, 128}, sto[3]{128, 128, 128};
  } fx_ambient_;
  void fx_ambient_set(int r, int g, int b, int ticks);
  void fx_ambient_tick();
  void fx_ambient_release();
  void fx_ambient_stage_reset();
  void fx_spell_run_begin();
  // [Enhancements] SpellLights (battle_view_fx_lights.cpp).
  void fx_spell_light_tick();
  void fx_light_params(int unit, const render::Mat4& model, render::MeshPipeline::DrawParams& dp) const;
  // Slow motion (sequence ops 0x56 / 0x79): one game tick per N video frames. 0x79 (and 0x56 with s16 @+10 != 0) sets N = byte @+8 (< 2 =
  // normal); 0x56 with s16 @+10 == 0 sets the catch-up limit X = byte @+8 (used while N < 2), taken here as N = X. Both clear when the next
  // pack starts.
  int fx_slow_n_ = 0, fx_slow_x_ = 0, fx_slow_phase_ = 0;
  // Screen copy warp (sequence ops 0x3E on / 0x3F off / 0x40 ramp; drawn after the scene and the effects): the frame drawn so far is drawn
  // again over itself in 80-pixel strips, each vertex (x - 160, y - 112) * 4 rotated by `ang`, moved by `tr` (+ 0x1000 in z), projected with
  // H 0x400 about (160, 112) + `off`, colour-modulated by `rgb` (0x80 = neutral) and blended semi-transparently with ABR `abr`. Identity = the
  // frame unchanged; the packs zoom (tr z < 0), turn and tint it.
  struct Warp {
    bool on = false;
    float rgb[3]{128, 128, 128}, ang[3]{}, tr[3]{}, off[2]{};
    int abr = 0;
    struct Ramp {
      float from[11]{}, to[11]{};
      int elapsed = 0, ticks = 0;
      bool on = false;
    } ramp;
  } fx_warp_;
  void fx_warp_op(const assets::SeqCmd& cmd);
  void fx_warp_tick();
  // The scene goes into fx_warp_rt_ (false = warp off); fx_warp_end: the copy + the warped strips onto `frame`.
  bool fx_warp_begin(const render::Frame& frame);
  bool fx_warp_ensure(u32 w, u32 h);
  void fx_warp_end(const render::Frame& frame, const render::Letterbox& lb);
  render::RenderTarget fx_warp_rt_;
  render::TexRef fx_warp_set_;
  render::Frame fx_warp_frame_{};
  // An overlay's camera cross-fade (effects::FxModels::CrossView): `cam` is the second camera task; while `on` the scene is drawn twice, the
  // second time from `cam` into fx_cross_rt_, and composited (fx_cross_draw). `ticks` = ticks since its shot was cut to key 0.
  // `next` = a second camera replaced before it stopped: it stays in the camera list behind the battle camera and takes over at the next promote.
  struct Cross {
    BattleCamera cam, next;
    std::string shot, next_shot;
    int serial = 0, ticks = 0, next_ticks = 0, alpha = 0, fill = 0;
    bool on = false, next_on = false;
  } fx_cross_;
  void fx_cross_tick();
  bool fx_cross_draw(const render::Frame& frame, const render::Letterbox& lb, bool sprites_resume);
  void fx_show_living();
  // The full-screen tint of an overlay (effects::FxModels::Tint), over the finished picture.
  void fx_tint_draw(const render::Frame& frame, const render::Letterbox& lb);
  render::RenderTarget fx_cross_rt_;
  render::TexRef fx_cross_set_;
  render::Frame fx_cross_frame_{};
  // The camera apply_camera() reads (null = camera_): the cross-fade's second pass.
  const BattleCamera* draw_camera_ = nullptr;
  // An overlay's frame copy (FxModels::capture): the picture as drawn up to the request's ordering-table slot, copied every frame while the
  // request stands; the mesh faces on the copy's page sample it (fx_draw). Made at most kCopyPixelsPerPs1 pixels per PS1 pixel.
  static constexpr float kCopyPixelsPerPs1 = 8.0f;
  bool fx_copy_ensure(const render::Frame& frame, const render::Letterbox& lb);
  render::RenderTarget fx_copy_rt_;
  render::TexRef fx_copy_set_;
  // The strips sample the PREVIOUS output (RDE's 4x renderer reads the last presented frame, not this frame's pixels): out(n) = scene(n)
  // blended with the warped out(n - 1). Two persistent targets, one step per game tick.
  render::RenderTarget fx_acc_rt_[2];
  render::TexRef fx_acc_set_[2] = {};
  int fx_acc_cur_ = 0, fx_acc_tick_ = -1;
  bool fx_acc_have_ = false;
  bool fx_acc_ensure(const render::Frame& frame);
  bool fx_acc_ensure_one(int i, u32 w, u32 h);
  // The field's last output (host-owned); the previous output of the hand-over ticks. hand_tick_ = ticks since the battle became visible, -1
  // = no hand-over blend; kHandTicks = length of the field -> battle blend (fx_warp_end).
  render::TexRef hand_carry_;
  static constexpr int kHandTicks = 40;
  int hand_tick_ = -1;
  bool hand_active() const { return hand_tick_ >= 0 && hand_carry_; }
  // The RDE hand-over is the PS1 strip pass, once per 15 Hz update: out = scene, then the previous output over it as one strip rectangle
  // scaled by the bracket's zoom (clock rde_m0_ + tick) about the GTE centre (160, 120), blended at kHandKeep (the base's decay per tick);
  // outside the shrunk copy only the live scene shows. Ends at the `fade` cut (battle tick kStartFadeEnd). fx_acc_adv_ = the last hand-over
  // tick finished an update (the next tick writes the other target).
  bool rde_hand_ = false;
  bool fx_acc_adv_ = true;
  int rde_m0_ = 0;
  static constexpr float kHandKeep = 0.971f;
  // A particle pass already ran this frame (later ones resume its vertex data).
  bool fx_particle_pass_ = false;
  void draw_scene_3d(const render::Frame& frame, const render::Letterbox& lb, bool sprites_resume);
  // True: this 60 Hz tick is not a game tick; fx_slow_alpha: draw alpha over the video frames between two game ticks of a slowed pack.
  bool fx_slow_skip();
  float fx_slow_alpha(float alpha) const;
  // Stage emitters of a name on / off (ops 0x26 / 0x27 / 0x36-0x3D / 0x5F / 0x60).
  void fx_stage_layer(std::string_view name, bool on, bool any_duration);
  // Op 0x7B, cleared by op 0x60 and at the battle start: the gate ops 0x5F / 0x60 act only while set, and while it is set an element
  // cast does not duck the music and the effect end does not restore it (a pack's own music fade stays where it put the music).
  bool fx_bti_gate_ = false;
  // ---- battle-script presentation requests (pac_vm.h Event; battle_view_script.cpp script_event)
  // Event message window (ops E0 / E2 / 62): the btel_<lang>.csv row (remapped battle id << 16 | message), one {bpage} chunk per page (UTF-8,
  // tags kept), revealed up to its next {wait(n)}. `waits` = {wait(n)} steps done (cumulative over the message), `wait_left` = frames left of
  // the running one; `wend` = frames left before the window closes by itself ({wend(n)}), -1 = none; `unit` = the script's unit
  // ({playwork(0)}); (x, y) = the window rect origin and `ty` the text y (PS1 px); `cells` / `lines` = 12-px cells, 16-px lines; `open` = 0
  // closed, > 0 frames since the open (grows from the centre), -k closing; `item` = {itemwork(0)}: the stolen item / element name (system
  // message window, Pilfer); `sys` = the system message plate (text at (32, 144)): closes by itself, after the action. The system plate is a
  // fixed 256 x 10 rect whatever the text with no grow step: the skin box snaps on and off, no outline frames.
  struct ScriptMsg {
    std::vector<std::string> pages;
    size_t page = 0;
    int waits = 0, wait_left = -1;
    int wend = -1;
    int unit = -1;
    float x = 0, y = 0, ty = 0;
    int cells = 1, lines = 1;
    int open = 0;
    int logged_page = -1;
    int speaker = -1;
    std::string item;
    bool sys = false;
    float rect_w() const { return sys ? 256.0f : static_cast<float>(cells * 12 & ~3); }
    float rect_h() const { return sys ? 10.0f : static_cast<float>((lines << 4) & 0xFFF0); }
    int grow_frames(int step) const {
      if (sys) return 1;
      const int half = std::max(static_cast<int>(rect_w()), static_cast<int>(rect_h())) / 2;
      return std::max(1, (half + step - 1) / step);
    }
  };
  // `text` = a btmes row instead of a btel one (sys); item = {itemwork(0)}.
  struct ScriptMsgReq {
    int unit = -1, msg = 0;
    bool has_pos = false;
    int x = 0, y = 0;
    std::string text, item;
    bool sys = false;
  };
  // The event window (E0 / E2) and the system message plate: two windows, open and drawn independently. The plate holds nothing: the
  // next command confirm or action start closes it, and the battle's end takes it down.
  ScriptMsg smsg_;
  ScriptMsg plate_;
  // Pilfer's result: shown when the action ends.
  ScriptMsgReq sys_req_;
  bool sys_pending_ = false;
  // Frozen newly landed in an ended action; cleared when an element action starts. A wipe while it is set runs wipe_hold_ more ticks
  // (the Frozen plate up, no command menu) before the battle ends.
  bool froze_ = false;
  int wipe_hold_ = 0;
  // Ops 2C .. 38 (script cut scene): the party panels, ring and command box are not drawn.
  bool hud_off_ = false;
  // Op 39 with 0: the per-frame HUD (panels, ring, command box) is not drawn until the script sets it again.
  bool hud_script_off_ = false;
  bool select_held_ = false;
  bool autohide_cast_ = false;
  bool party_hp_bars_ = false, bar_flash_ = false;
  // [Game] PartyHpBars: the rows a party panel grows up by to make room for its HP bar.
  static constexpr float kHpBarLift = 6.0f;
  // The panel rows (from the panel's y) that bound the band stretched to grow it: below its slanted corner, above the HP bar's row.
  static constexpr float kPanelSplitTop = 10.0f, kPanelSplitBottom = 22.0f;
  // [Game] BarChangeFlash: the change flash of each unit's HP bars (on the shown HP) and of each party panel's stamina bar (on its fill).
  std::array<bhud::BarFlash, battle::kUnits> hp_flash_{};
  std::array<bhud::BarFlash, battle::kPcSlots> stamina_flash_{};
  bool hide_battle_ui_ = false;
  std::function<bool(int)> enemy_defeated_ = [](int) { return false; };
  // The event window's message for the dialogue log, sent when the window has closed (set_story_log).
  std::function<void(save::DialogueEntry)> story_log_;
  save::DialogueEntry story_entry_;
  bool story_pending_ = false;
  bool hud_hidden_ = false;
  // Set by set_control_camera.
  std::optional<CamPose> control_pose_;
  bool hide_units_ = false;
  // ops_ range of this frame's cast header, and the frame the current cast began (-1 = no cast).
  size_t cast_header_from_ = 0, cast_header_to_ = 0;
  int cast_began_ = -1;
  bool keep_intro_layer_ = false;
  // The intro has ended and the outro has not yet brought the `bti0` layer back.
  bool intro_layer_cut_ = false;
  // Behind speed_allowed().
  bool speed_gate_ = false;
  // Op 62: a window position for the next window only.
  bool smsg_pos_set_ = false;
  int smsg_pos_x_ = 0, smsg_pos_y_ = 0;
  // Ops 7A / 86: entry 0 of the acting list (camera refs of script-started shots), -1 = none.
  int script_actor_ = -1;
  void script_event(const battle::pac::Event& event);
  void smsg_open(const ScriptMsgReq& req);
  void smsg_tick();
  void tick_window(ScriptMsg& msg);
  void story_begin(const ScriptMsg& msg, const std::string& actor);
  void build_window(const ScriptMsg& msg);
  // True while a message window owns the confirm button.
  bool smsg_input(bool ok);
  // Battle-script stream. The scripts run synchronously inside the rules (ScriptedBrain), so everything they said arrives as one ordered
  // list of pac::Event with virtual-time stamps; the view replays it as the retail VM would have run it live: events are released in order,
  // paced by the 2D delays (vt gaps), E0 waits while a window is open, E2 waits until the window has closed (the button), Barrier events
  // (2C / 65 / 66 / A4 / 2A) wait until the action executor (queue_ + act_) has finished everything queued before them, and a queued attack
  // (ActionEvent::script_seq) starts only once its queue_attack event was released. Attacks keep running while later windows open (the
  // executor never looks at window 4). script_gap_ = ticks left before the front event is due (-1 = not looked at yet); script_passed_ =
  // events with seq < this were released (the gate of ActionEvent::script_seq); script_stall_ = ticks the front Barrier has waited (watchdog).
  std::deque<battle::pac::Event> script_stream_;
  u32 script_prev_vt_ = 0;
  int script_gap_ = -1;
  int script_passed_ = 0;
  int script_stall_ = 0;
  // Set when an approach (1) or return (2) script starts, cleared when any unit's script ends on op 0x3E: an A6 (Killed) waits for it. The
  // engine can also stop or replace that script before its end (a phase timeout, the end-of-action cleanup): that clears it too, as the
  // op that would have cleared it never runs. move_wait_unit_ = the unit whose script set it.
  int move_wait_ = 0;
  int move_wait_unit_ = -1;
  bool holds_move_wait(int unit) const;
  void cut_script(int unit);
  void script_pump();
  bool script_barrier_clear(const battle::pac::Event& event) const;
  bool script_gated(const battle::ActionEvent& event) const { return event.script_seq >= 0 && event.script_seq >= script_passed_; }
  bool script_busy() const { return !script_stream_.empty() || smsg_.open != 0; }
  void build_script_msg();

  // ---- versus (battle_view_versus.cpp)
  // Each game shows its own player's party in units 0..2: the game that plays side B swaps units 0..2 with 3..5 between the rules and
  // everything the view keeps (models, menus, targets, events, commands). rules_unit maps either way (identity outside such a battle).
  int rules_unit(int unit) const { return versus_flip_ && unit >= 0 && unit < battle::kPlayerUnits ? (unit + battle::kPcSlots) % battle::kPlayerUnits : unit; }
  const battle::Unit& bunit(int unit) const { return battle_->unit(rules_unit(unit)); }
  battle::Unit& bunit_mut(int unit) { return battle_->unit_mut(rules_unit(unit)); }
  // In a versus battle no menu opens while the other side owes its Dopplegang pick: its command comes first.
  bool can_act(int unit) const { return battle_->can_act(rules_unit(unit)) && (!versus_ || battle_->acting_side() == versus_side_); }
  bool untargetable(int unit) const { return battle_->untargetable(rules_unit(unit)); }
  bool element_usable(int unit, int cell) const { return battle_->element_usable(rules_unit(unit), cell); }
  bool element_greyed(int unit, int cell) const { return battle_->element_greyed(rules_unit(unit), cell); }
  int cell_element(int unit, int cell) const { return battle_->cell_element(rules_unit(unit), cell); }
  bool death_pending(int unit) const { return battle_->death_pending(rules_unit(unit)); }
  int hit_budget(int unit) const { return battle_->hit_budget(rules_unit(unit)); }
  int hit_chance_shown_for(int unit, int target, int strength) const { return battle_->hit_chance_shown_for(rules_unit(unit), rules_unit(target), strength); }
  int auto_hit_level(int unit, int target, bool fallback_weak) const { return battle_->auto_hit_level(rules_unit(unit), rules_unit(target), fallback_weak); }
  // The element colour as cast by `actor`'s side.
  u8 element_colour(int id, int actor) const { return battle_->element_colour(id, versus_ ? battle::side_of(rules_unit(actor)) : 0); }
  // The units that can be character models of the near side's menus and blinks: the party, in a versus battle both parties.
  int player_slots() const { return versus_ ? battle::kPlayerUnits : battle::kPcSlots; }
  // The party's side: in a versus battle this game's party (units 0..2), the other party being the enemies' side.
  bool near_side(int unit) const { return versus_ ? unit < battle::kPcSlots : bunit(unit).pc; }
  // A command in view units, as the rules take it.
  battle::Command rules_command(battle::Command cmd) const;
  bool validate_command(const battle::Command& cmd) const { return battle_->validate(rules_command(cmd)); }
  // Applies a command of this game's player (view units): in a versus battle it also goes to the link, with the state hash.
  bool apply_command(const battle::Command& cmd, std::string* why);
  // Battle::open_menu / open_element_menu for the active PC; in a versus battle the Focus / ElementMenu commands.
  void open_menu_now();
  void open_element_menu_now();
  // A command in rules units (`local`: this game's player gave it) applied to a versus battle.
  bool versus_apply(const battle::Command& cmd, bool local, std::string* why = nullptr);
  // The rules' events in view units.
  void map_event(battle::ActionEvent& event) const;
  battle::TrapHud view_trap(battle::TrapHud trap) const;
  // The battle's outcome as this game's player sees it (Victory = this side won, Wiped = it lost or drew; Stalled = no result).
  battle::Outcome presented_outcome() const;
  // Once per update while the view is idle: the link's state, the turn timer, the other side's commands and the auto player's.
  void versus_pump(int ticks, bool idle);
  // Battle::start_versus from the setup, and the versus state of the view; false when a side cannot fight.
  bool start_versus_rules(const VersusSetup& setup);
  // The Run confirm.
  void build_versus_hud();
  void build_versus_plate();
  // Widths in PS1 px of a line in the window text (style 0x83) and in the menu text (style 2), in this game's language.
  float window_text_width(const std::u32string& text);
  float menu_text_width(const std::u32string& text);
  // The finish ends the view at once, or shows the plate first in a versus battle.
  void finish_or_plate();
  // An attack chain of a versus battle that no menu of this game engaged (the other side's, or this side's random player's) keeps its
  // attacker at the target after its hits, as the HIT% menu keeps the engaged PC: stay_holds = the chain can still go on, stay_continues =
  // `event` is its next hit; end_stay sends the attacker home.
  bool stay_holds() const;
  bool stay_continues(const battle::ActionEvent& event) const;
  void end_stay();
  // The run-up of an engage this game's menus did not give (view units).
  void stage_engage(int unit, int target);
  // The camera while the other side acts (menu_camera's versus part); true = it owns the camera this tick.
  bool versus_wide_shot();
  // The wide pose has been taken in this wait.
  bool versus_wide_ = false;
  // The attacker standing at its target (view units, -1 = none) and whether a Focus or End Turn has ended its chain since.
  int stay_unit_ = -1, stay_target_ = -1;
  bool stay_left_ = false;
  bool versus_ = false, versus_flip_ = false;
  int versus_side_ = 0;
  VersusLink* versus_link_ = nullptr;
  // The random legal player of this game's side (set_auto in a versus battle), made on first use.
  std::unique_ptr<LocalVersusOpponent> versus_auto_;
  battle::VersusBrain versus_brain_;
  u32 versus_seed_ = 0;
  // Commands applied (both sides), the PC the last Focus named (-1 = none since the last action), the turn side last seen, ticks of the
  // local turn's clock, ticks the view has been idle, and a command of the other side held until the running one is shown.
  u32 versus_seq_ = 0;
  int versus_focus_ = -1, versus_turn_seen_ = -1, versus_turn_ticks_ = 0, versus_idle_ = 0;
  // The other side's time while it acts: the turn and acting side it was counted for, its idle ticks and all its ticks.
  int versus_other_turn_seen_ = -1, versus_acting_seen_ = -1, versus_other_ticks_ = 0, versus_other_wall_ = 0;
  std::optional<battle::Command> versus_held_, versus_auto_held_;
  // The plate has been shown in this battle.
  bool versus_plate_shown_ = false;
  // Run asks first: the prompt is open, and its cursor (0 = yes).
  bool versus_run_ask_ = false;
  int versus_run_cursor_ = 1;
  VersusResult versus_result_ = VersusResult::None;
  std::string versus_opponent_;
  int versus_stars_ = 0;
  // A turn lasts 60 s; the other side's actions start this many idle ticks apart.
  // The wide shot while the other side acts waits this many idle ticks (longer than the gap between its actions).
  static constexpr int kVersusTurnTicks = 60 * 60, kVersusActionGap = 20, kVersusWideIdle = 45;
  // The other side may take its 60 s plus 15 s for the network before it counts as conceding, and no turn of it may take more than 5
  // minutes with its actions shown.
  static constexpr int kVersusOtherGraceTicks = 15 * 60, kVersusOtherTurnCapTicks = 5 * 60 * 60;
  std::vector<Op> ops_;
  std::vector<render::Mat4> palette_;
};

}  // namespace oc::game
