#pragma once
// opencross.ini: tiny INI reader/writer plus the typed engine settings stored in it.
#include <cstdint>
#include <filesystem>
#include <cstdlib>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "platform/paths.h"

namespace oc::platform {

// Sections of key=value pairs, in file order. ';' and '#' start comment lines. Comments are not preserved on save.
class Ini {
 public:
  bool parse(std::string_view text);
  std::string serialize() const;
  std::string get(std::string_view section, std::string_view key, std::string_view fallback = {}) const;
  void set(std::string_view section, std::string_view key, std::string_view value);
  // All key=value pairs of one section, in file order.
  std::vector<std::pair<std::string, std::string>> entries(std::string_view section) const;
  // The section names, in file order.
  std::vector<std::string> section_names() const;

 private:
  struct Entry {
    std::string key, value;
  };
  struct Section {
    std::string name;
    std::vector<Entry> entries;
  };
  std::vector<Section> sections_;
};

// [Video] ArtMode: hd | original | modded (= HD art + the mods in <GameDir>\mods).
enum class ArtMode { Hd, Original, Modded };
// Every mode but Original draws RDE's HD assets (Modded = HD + the mod overlay in the VFS). The PS1 discs have no HD assets: there
// Modded is the original art + the mod overlay.
inline bool art_is_hd(ArtMode mode) { return mode != ArtMode::Original && !disc_mode(); }

// The aspect ratios the Display section offers, and whether a w x h size has one (3.5 % tolerance: 16:10 = 8:5, 21:9 takes the
// 2560 x 1080 (64:27) and 3440 x 1440 (43:18) ultrawides, 32:9 the 3840 x 1080 / 5120 x 1440 super-ultrawides).
// "System" = no filter: the Resolution list is the display's own modes (phones, TVs, streaming devices with odd shapes).
inline constexpr const char* kAspects[] = {"4:3", "16:10", "16:9", "21:9", "32:9", "System"};
inline bool aspect_matches(const std::string& aspect, int w, int h) {
  const size_t colon = aspect.find(':');
  if (colon == std::string::npos || h <= 0) return true;
  const double want = std::atof(aspect.c_str()) / std::atof(aspect.c_str() + colon + 1);
  const double have = static_cast<double>(w) / h;
  return want > 0 && have > want * 0.965 && have < want * 1.035;
}

// [Mods] one line per mod folder, in priority order (first wins): <folder name>=<1|0>,<modded|sd|hd|all> (enabled, load on).
struct ModSetting {
  std::string name;
  bool enabled = true;
  std::string load_on = "modded";
};

// [Paths] Source: where the game data comes from. auto = an RDE install when one is found, else the player's PS1 discs; rde and
// disc force one. The ini words in that order.
enum class DataSource { Auto, Rde, Disc };
inline constexpr const char* kDataSourceNames[] = {"auto", "rde", "disc"};
// [Disc] Region: the PS1 build played when discs of both regions are found; "" = not chosen yet.
inline constexpr const char* kDiscRegionNames[] = {"", "jp", "usa"};

// [Video] WindowMode: windowed (fixed size Width x Height, not user-resizable), borderless (desktop-size fullscreen window on Display),
// exclusive (fullscreen with the display mode closest to Width x Height).
enum class WindowMode { Windowed, Borderless, Exclusive };
// [Video] Filter*: texture sampling of the 3D content (field actors, title scene) per art mode.
enum class TexFilter { Nearest, Bilinear };
// [Shaders] Characters: the shading style of the characters (render/mesh_pipeline.h CharacterShading); the ini words in that order.
enum class CharacterShader { Off, Realistic, Toon, Cel, Matcap };
inline constexpr const char* kCharacterShaderNames[] = {"off", "realistic", "toon", "cel", "matcap"};
// [Shaders] Fullscreen: the main filter over the whole finished picture (render/screen_pass.h); the ini words in that order.
enum class FullscreenShader { Off, Crt, Composite };
inline constexpr const char* kFullscreenShaderNames[] = {"off", "crt", "composite"};
// [Shaders] CrtMask: the CRT's phosphor layout; the ini words in that order.
enum class CrtMask { Classic, ApertureGrille, ShadowMask };
inline constexpr const char* kCrtMaskNames[] = {"classic", "aperture", "shadow"};
// [Shaders] Matcap / Grade: the built-in looks (a mod's own matcaps and LUTs go by their file names).
inline constexpr const char* kBuiltinMatcaps[] = {"clay", "metal", "ink"};
inline constexpr const char* kBuiltinGrades[] = {"off", "film", "warm", "cold", "faded"};

// [Multiplayer] Server: the public master server or one the player runs on their own machine.
enum class MultiplayerServer { Master, Other };
inline constexpr const char* kMultiplayerServerNames[] = {"master", "other"};
// [Multiplayer] Chat: always = the last lines stay on screen; new = a line shows for a while after it arrives, then fades; hidden = the
// chat shows only while typing.
enum class ChatDisplay { Always, New, Hidden };
inline constexpr const char* kChatDisplayNames[] = {"always", "new", "hidden"};

// The public multiplayer server, [Multiplayer] Server=master.
inline constexpr const char* kMasterUrl = "wss://opencross-multiplayer.sphy.workers.dev/ws";

// [Multiplayer] (Esc overlay "Multiplayer" tab): presence and chat with other players, off by default.
struct MultiplayerSettings {
  bool enabled = false;
  MultiplayerServer server = MultiplayerServer::Master;
  // The address used with Server=other: a server run on this machine, or anyone's own.
  std::string server_url = "ws://127.0.0.1:8787/ws";
  // Empty = the Steam display name (the Steam connection's, else the one stored on this machine), else "Player".
  std::string name;
  // 32 lower-case hex digits, made the first time multiplayer is enabled.
  std::string player_id;
  // The server's admin token: set by hand in the ini only; the server then marks this player's chat lines as an admin's.
  std::string admin_token;
  bool show_players = true;
  int max_parties = 8;
  bool translucent = false;
  bool show_labels = true;
  bool chat_bubbles = true;
  // Global chat is neither shown nor sent: only room chat and private lines.
  bool hide_global_chat = false;
  ChatDisplay chat = ChatDisplay::New;
  bool mute_hides_party = true;
  // Other players may challenge this one to a battle (sent to the server as the `pvp` flag).
  bool challenges = true;
  // Player ids (pid) whose chat, and with mute_hides_party whose parties, are hidden.
  std::vector<std::string> muted;
  std::string url() const { return server == MultiplayerServer::Other ? server_url : std::string(kMasterUrl); }
};

// [Cheats] (Esc overlay "Cheats" tab; the enemy HP bar and enemy colour settings are on the "QoL" tab): every toggle off by default,
// never locks saving. platform::cheats() is the live set (bound to Config::cheats by main) so the rule code in the lower layers can read
// it. The three RDE toggles are session-only (Config::clear_session_toggles).
//   no_encounters      RDE "encounters off" (F3 / L3): ordinary field battles are won without being fought
//   battle_boost       RDE battle boost (F4 / R3): damage to the party cancelled, negative status cleared, element gauge full
//   auto_battle        RDE auto-battle (F5 / L3 + R3): the party plays itself
//   god_mode           hits on the party do no damage; KO revived, HP refilled, negative status cleared
//   no_clip            the leader ignores the walk mesh and the solid entities
//   max_stamina        PC stamina never drops
//   free_elements      element casts cost no gauge and consume no stack copy
//   always_hit         every PC weapon attack hits
//   max_money          G is kept at the maximum
//   shop_all_elements  element shops sell every sellable element
//   shop_all_weapons   the smith lists every craftable weapon / armour / accessory
//   run_speed          field walk / run speed x2
//   always_loot        every PC steal lands (which item it takes is the rare-loot roll's)
//   no_craft_cost      the forge (Zappa) builds without using materials or gold
//   instant_growth     a won fight grants the stat growth of a full star and raises each grown member to a typical record for the star count
//   shared_growth      a won fight's growth also reaches the bench and the knocked-out members
//   summon_any_time    a party summon can be cast whatever colours the field ring holds
//   more_summons       a summon placed in the grid editor keeps its stock copy, and a summon cast does not use up its cell
//   gold_percent       fight gold times this percent (0..400)
//   rare_loot          rare drop and rare steal chance multiplier (1..10 in steps of 0.5; 10 = always the rare one, steals never miss)
//   enemy_hp_percent, damage_taken_percent, damage_dealt_percent   difficulty scalings (25..400)
//   difficulty_bosses_only   the three difficulty scalings apply in boss fights only
//   enemy_hp_mode      enemy HP bars in battle: off, only for enemy kinds already defeated, or always
//   enemy_hp_numbers   the bars come with the HP numbers
//   enemy_hp_place     where the bars are drawn: the target window, over the enemies, or both
//   enemy_colours      the target window shows each enemy's innate colour icon: never, for the enemies already defeated (the collection),
//                      or always
enum class EnemyHpMode { Off, Defeated, Always };
enum class EnemyHpPlace { Window, Enemies, Both };
inline constexpr const char* kEnemyHpModeNames[] = {"off", "defeated", "always"};
inline constexpr const char* kEnemyHpPlaceNames[] = {"window", "enemies", "both"};
enum class EnemyColours { Off, Defeated, Always };
inline constexpr const char* kEnemyColourNames[] = {"off", "defeated", "always"};
inline constexpr const char* kRecordsHintNames[] = {"off", "hints", "full"};
struct Cheats {
  bool no_encounters = false;
  bool battle_boost = false;
  bool auto_battle = false;
  bool god_mode = false;
  bool no_clip = false;
  bool max_stamina = false;
  bool free_elements = false;
  bool always_hit = false;
  bool max_money = false;
  bool shop_all_elements = false;
  bool shop_all_weapons = false;
  bool run_speed = false;
  bool always_loot = false;
  bool no_craft_cost = false;
  bool instant_growth = false;
  bool shared_growth = false;
  bool summon_any_time = false;
  bool more_summons = false;
  EnemyColours enemy_colours = EnemyColours::Off;
  int gold_percent = 100;
  float rare_loot = 1.0f;
  int enemy_hp_percent = 100;
  int damage_taken_percent = 100;
  int damage_dealt_percent = 100;
  bool difficulty_bosses_only = false;
  EnemyHpMode enemy_hp_mode = EnemyHpMode::Off;
  bool enemy_hp_numbers = false;
  EnemyHpPlace enemy_hp_place = EnemyHpPlace::Window;
};
// The live cheat set (a default all-off one until bind_cheats is called).
const Cheats& cheats();
void bind_cheats(const Cheats* set);

// The typed settings of opencross.ini. Each member's ini section / key and meaning:
//   [Paths]  GameDir / SaveDir (empty = auto-discover), SaveFile: file name inside SaveDir (routes use a scratch copy, never the user's).
//            Source: DataSource. Disc1 / Disc2: the player's PS1 disc images; DiscDir: a folder searched for them (empty = not set).
//   [Disc]   Region: kDiscRegionNames, the build to play when both regions' discs are found (an unknown word reads as "").
//   [Video]  Aspect: the aspect ratio the Resolution list is filtered by (kAspects; an ini without the key takes the shape of its stored size).
//            Width / Height: window size (windowed) or the exclusive fullscreen mode. WindowMode (legacy Fullscreen=1 reads as borderless).
//            Display: monitor index (0 = primary / first). VSync. Driver: the graphics backend (auto | vulkan | direct3d12; changes apply on restart). FrameCap: frames per second limit when VSync is off (0 = unlimited).
//            Filter: nearest | bilinear for the 3D model textures, every art mode (an old FilterHD key migrates; Filter wins);
//            FilterRooms (room background tiles) and FilterEffects (field effect sprites) are the same choice for the other categories.
//            WideEdgeFade: widescreen only, fade the room picture's cut edge into black over this many layer pixels (0 = off).
//            FovDeg: horizontal field of view in degrees of the 4:3 picture (battle, title sea); 35 = the PS1's own (H 512:
//            2 atan(160 / 512) = 34.7); 30..110, larger = wider.
//            WideHud ("Wide Menus/HUD", widescreen only, default full): default = the battle HUD, the main menu and the shops on the 4:3 canvas, 16:9 = spread to a
//            16:9 frame's width, full = spread to the window's edges (stored as the kWideHudNames word; old `WideHudEdges=1` reads as full).
//            Widescreen (F7 toggles): the field, world map, battle and the title's 3D sea fill the window's own width (any shape wider
//            than 4:3; render::wide_extra_for); menus, dialogue, the title logo / menu and movies stay 4:3. Off = 4:3 with black bars.
//            ArtMode (see the enum). Retro look, every art mode, drawn at the PS1's resolution and scaled up with sharp pixels:
//            Ps1ResGraphics = the field picture, battle 3D and title sea at 320 x 224; Ps1ResUi = the menus / shops / title menu / name entry /
//            Continue / party screens at their PS1 overlay's display size (512x448, 640x448, ...), the battle HUD / menus / results, the pause
//            screen and the field dialogue windows in a 320(+2e) x 240 picture; the PS1 disc textures of the menus are used only in classic art.
//            LegacyFieldModels (Retro look): field characters keep their field models; off = they are drawn with their Status-screen
//            model, posed by their field model (game/menu_rig.h).
//            RenderScale: the 3D pictures (field picture, battle 3D, title sea, world map) are drawn into an off-screen target at this
//            multiple of the output resolution (above 1 = supersampled, area-filtered down; below 1 = bilinear up) and composited under
//            the 2D / UI drawn at output resolution; with Ps1ResGraphics the multiple of the PS1 320 x 224 target instead (2 = 640 x 448); one of
//            kRenderScales (snapped on load). Ps1Jitter: GTE integer vertex snapping + affine texture mapping in the 3D pipelines
//            (render/ps1_jitter.h).
//            Msaa: multisample antialiasing samples of the window-resolution pictures (1 = off, 2, 4, 8; lowered to what the GPU
//            supports); the PS1-resolution passes stay aliased. Anisotropy: anisotropic filtering level of the bilinear textures of the
//            3D models and stages (1 = off, 2, 4, 8, 16).
//   [Game]   FastMode / SlowMode (RDE's speed toggles; exclusive; hotkeys F2 / F1 (platform/keymap.h),
//            pad RT / LT; session-only, see clear_session_toggles): the field and battle loops run FastRate x faster (0 = RDE's: 4x in
//            the field, 2x in battle; 2..5 = that many times; FixedStep caps at 5 ticks per frame) or at SlowRate percent (10..90,
//            default RDE's 50); menus, shops, movies and play time keep normal speed. Both are off in room 386 and the battles launched
//            from it. AutoSave: RDE's auto-save (card 1 slot 0) on every location change.
//            Language: en fr it de es jp (dialogue text). Portraits: 2021 or 1999 (RDE face art set).
//   [Mods]   one line per mod folder (ModSetting; folders not listed get the defaults, Esc overlay "Mods" tab). DumpStages / DumpTitle /
//            DumpRooms / DumpModels / DumpEffects: which categories the Mods tab "Dump all textures" button writes (battle stage + title 3D
//            scenes; room 3D meshes + models; battle / field unit models; effect sprite sheets + effect meshes - large, off by default).
//   [Features] the player's settings of the engine features mods turn on: <Feature>.<Setting>=<value> (core/features.h), winning over
//            every mod's mod.ini; kept as written, read at launch.
//   [Jukebox] the player's song titles for the Extras jukebox: Name<N>[.<language>]=<title> (core/song_titles.h), winning over every
//            mod's mod.ini [Jukebox]; kept as written, read at launch.
//   [Enhancements] (all independent of the Ps1Res settings) Lighting: key light on the
//            models, bright spell effects light the battle units and stage, units cast real shadows (field and battle) and the battle floor darkens
//            smoothly per vertex. EdgeBlend: cross-fades the faces along the texture seams of
//            the stage / title meshes, any art mode.
//            AutoHideCastHud: the battle HUD / menus / windows are hidden during element, tech and summon casts (as pad Select held), except the cast header for its first 2 seconds.
//            HideFeatureIcons: the play-time feature icons (auto battle, battle boost, encounters off, slow, fast) are not drawn; the toggles work as before.
//            EquipCompare: the blacksmith and the trading post show what the highlighted piece of gear would change for each character.
//            RetainBattleScenery: the battle stage's intro-only layer (bg_00's sea, fish and birds, dust, smoke ...) stays for the whole battle.
//            FullPrecisionEffects: effect sprites keep the light the PS1 loses to rounding (as RDE); faint glows pulse harder.
//            ElementSymbols: each of the six element colours gets a themed icon wherever the game shows the colour.
//   [Shaders] (opt-in, off by default, any art mode) Characters: kCharacterShaderNames, the shading of the field actors, the battle units
//            and their weapons and the status screen's model (render/mesh_pipeline.h CharacterShading); Matcap: the matcap style's look (a
//            built-in or a mod's shaders/matcaps/<name>.png); StyleStrength 0..1: how much of the style's shading shows; Outlines: a dark
//            outline; OutlineWidth 0..4: its width factor; OutlineDepth: thinner outlines on characters small on screen; Rim: a rim light;
//            RimStrength 0..1: its strength; SpellRim: in battle the rim takes the running spell's light colour; CastGlow: a caster glows in
//            its element's colour.
//            Fullscreen: kFullscreenShaderNames, the main filter of the final full-frame pass, ImGui excluded (render/screen_pass.h; the
//            old [Video] Crt=1 reads as crt); CrtMask (kCrtMaskNames), CrtCurvature, CrtGlow: the crt filter's options. Grade: a colour
//            grade (kBuiltinGrades or a mod's shaders/luts/<name>.png). Ssao / DepthOfField: ambient occlusion / depth of field on the battle
//            3D picture, under the effect sprites, HUD and menus (render/post_fx.h; not with [Video] Ps1ResGraphics).
//   [Audio]  Master / Music / Sfx: bus gains 0..1. Voices: play the voice lines of the mods' voices folders.
//            VoiceVolume 0..100 (the voice bus gain, times Master). BgmSource: remastered (RDE HCA files) or original (PS1 AKAO sequences).
//   [Multiplayer] (MultiplayerSettings) Enabled: connect to the multiplayer server (never in --config or OC_QUIET runs). Server:
//            master | other: kMasterUrl, or the address in ServerUrl. Name: the name others see (empty = the Steam
//            persona name, else Player). PlayerId: the install's random id (made on first enable). ShowPlayers / MaxParties (1..32) /
//            Translucent / ShowLabels: how remote parties are drawn. ChatBubbles: room chat lines also show over the speaker's party.
//            HideGlobalChat: the chat shows only room and private lines and sends only to the room.
//            Chat: kChatDisplayNames. MuteHidesParty: a muted player's party is
//            hidden too. Challenges: other players may challenge this one to a battle. Muted: comma list of the muted players' pids. AdminToken:
//            the server's admin token (ini only, no setting); the server marks this player's chat as an admin's.
//   [Debug]  Room: jump straight to this field room; empty = start at the title. Flow: title | name | slots | opening | field (field = no
//            flow, uses Room or alu_a01f); empty = title unless Room is set. Seed: seeds every RNG (field, battle, effects) for
//            reproducible runs; 0 = unseeded battles / effects. Screenshot: save the first rendered frame to screenshot.png next to the
//            exe; ScreenshotTick: its tick (-1 = 40, or AutoActionTick + 90 with AutoWalk); ExitAfterScreenshot: quit once it is written.
//            AutoWalk: walk the player to the nearest talkable NPC and press the action key at AutoActionTick; AutoTarget: entity index to
//            walk to (-1 = nearest NPC with an ON_ACTION script); AutoConfirm: press confirm every N ticks while a dialogue is open
//            (0 = never); AutoTeleport: put the player next to the target at once instead of walking. Log: write opencross.log next to
//            the exe (Debug tab checkbox; --config runs and Debug builds always log). Panels: show the field debug panels (F8 toggles).
//            Entrance: ROOM_PARAM (entrance record) the debug room is entered with. SweepTicks: load every room in turn, run it for N
//            ticks, log failures, then exit (0 = off); SweepTalk: with SweepTicks, also start every entity's ON_ACTION / ON_COLLISION for
//            N ticks (softlock hunt). ShowMessage: open this dialogue message of the debug room at tick 30 (-1 = off); ShowChoice: make
//            lines 0..N the in-window choices (-1 = plain message); ShowChoiceFirst: the first choice line (E1 operand high nibble);
//            ShowFace: force this portrait (face) id on the message (-1 = the scripts' own); ShowFlags: its window flags (the dialog op's
//            flag byte; 0x800 / 0x1000 put the portrait right / left). Script: route file of timed inputs / commands
//            (src/game/route_script.h); the run exits when it ends; ScriptSpeed: simulation ticks per rendered frame while it runs.
//            Control: with Script, another program drives the run through stdin / stdout (seek to a tick, frames out, restart; the
//            protocol is in docs/formats/routes.md); the run then waits for commands instead of running on and exiting.
//            ControlDepth: with Control, each frame comes with its depth image (<frame file>.depth); the field is then drawn straight into
//            the frame (no PS1-resolution graphics, render scale 1, no MSAA, no full-screen shader or grade).
//            Record: write the real session's inputs to this file (replayable); Replay: replay a recorded session (room / entrance come
//            from the file). Battle: start directly in a battle with this encounter scene id (-1 = off); BattleAuto: the battle plays
//            itself (first ready PC: Attack -> fierce on the first enemy).
//   [Ui]     SettingsX / Y / W / H: the Esc settings window's position / size in UNSCALED logical units (window pixels / ImGui UI scale),
//            -1 = default placement; SettingsTab: the last tab's name, empty = General.
struct Config {
  std::string game_dir;
  std::string save_dir;
  std::string save_file = "save.dat";
  DataSource source = DataSource::Auto;
  std::string disc1;
  std::string disc2;
  std::string disc_dir;
  std::string disc_region;
  // [Disc] ArtMode: the art mode of disc mode, original | modded ([Video] ArtMode stays the RDE install's).
  ArtMode disc_art_mode = ArtMode::Original;
  std::string aspect = "4:3";
  int width = 1280;
  int height = 960;
  WindowMode window_mode = WindowMode::Windowed;
  int display = 0;
  bool vsync = true;
  // SDL GPU driver name; empty = SDL's choice.
  std::string gpu_driver;
  int frame_cap = 0;
  TexFilter filter = TexFilter::Bilinear;
  TexFilter filter_rooms = TexFilter::Nearest;
  TexFilter filter_effects = TexFilter::Bilinear;
  int wide_edge_fade = 4;
  int fov_deg = 35;
  int wide_hud = 2;
  static constexpr const char* kWideHudNames[] = {"default", "16:9", "full"};
  bool fast_mode = false;
  bool slow_mode = false;
  bool auto_save = true;
  // [Game] CameraRelative: field movement follows the camera (up = away from it on the floor) instead of the room's control yaw.
  bool camera_relative = false;
  // [Game] PadShortcuts: RDE's pad shortcuts (LT slow, RT fast, L3 no encounters, R3 battle boost, L3 + R3 auto battle). Off: the
  // pad's triggers and stick clicks switch none of them (the keyboard keys and the LT + L3 settings chord still work).
  bool pad_shortcuts = true;
  // [Game] AutoAdvance: a fully shown message waiting for confirm (no choice, no number entry) goes on by itself after a reading
  // pause; AutoAdvanceDelay scales the pause, in percent.
  bool auto_advance = false;
  // [Game] RetryBattle: a wipe that would end the game offers Retry / Retry after changes / Give up.
  bool retry_battle = false;
  // [Game] PartyHpBars: each party panel of the battle HUD gets an HP bar (QoL tab, Battle).
  bool party_hp_bars = false;
  // [Game] BarChangeFlash: the battle HP and stamina bars show a loss in red and a gain in green before they settle (QoL tab, Battle).
  bool bar_change_flash = false;
  int auto_advance_delay = 100;
  // [Game] GridPresets: the element grid editor's third label pair, Save Preset / Load Preset (three slots per character).
  bool grid_presets = false;
  int fast_rate = 0;
  int slow_rate = 50;
  bool widescreen = false;
  ArtMode art_mode = ArtMode::Hd;
  std::vector<ModSetting> mods;
  std::vector<std::pair<std::string, std::string>> features;
  std::vector<std::pair<std::string, std::string>> jukebox;
  bool dump_stages = true, dump_title = true, dump_rooms = true, dump_models = true, dump_weapons = true, dump_effects = false;
  // [Mods] DumpModelSource: the models at their 1x size instead of RDE's 4x images.
  bool dump_model_source = false;
  bool ps1_res_graphics = false;
  bool ps1_res_ui = false;
  float render_scale = 1.0f;
  static constexpr float kRenderScales[] = {0.5f, 0.75f, 1.0f, 1.5f, 2.0f, 3.0f, 4.0f};
  bool ps1_jitter = false;
  bool lighting = false;
  bool edge_blend = false;
  bool autohide_cast_hud = false;
  // [CrossWalk] DualScreenHandshake: set after the first companion power-on. A later power press
  // may turn DualScreenCompanion back on, but does not turn Dual Screen Astral FMV back on.
  bool dual_screen_handshake = false;
  bool hide_feature_icons = false;
  bool equip_compare = false;
  bool retain_battle_scenery = false;
  bool full_precision_effects = false;
  bool element_symbols = false;
  bool legacy_field_models = true;
  CharacterShader character_shader = CharacterShader::Off;
  std::string matcap = "clay";
  float style_strength = 1.0f;
  bool outlines = false;
  float outline_width = 1.0f;
  bool outline_depth = true;
  bool rim = false;
  float rim_strength = 1.0f;
  bool spell_rim = false;
  bool cast_glow = false;
  FullscreenShader fullscreen_shader = FullscreenShader::Off;
  CrtMask crt_mask = CrtMask::Classic;
  bool crt_curvature = false;
  bool crt_glow = false;
  std::string grade = "off";
  bool ssao = false;
  // Past this many times the focus distance the AO fades out; 0 = no limit.
  float ssao_range = 2.0f;
  bool depth_of_field = false;
  // The sharp band's width and the blur radius, factors.
  float dof_focus_range = 1.0f;
  float dof_strength = 1.0f;
  int msaa = 1;
  static constexpr int kMsaaLevels[] = {1, 2, 4, 8};
  int anisotropy = 1;
  static constexpr int kAnisotropyLevels[] = {1, 2, 4, 8, 16};
  float master = 1.0f;
  float music = 1.0f;
  float sfx = 1.0f;
  bool voices = true;
  int voice_volume = 100;
  // [Audio] MusicResume: a song cut off less than 5 minutes ago continues where it stopped when the game starts it again.
  bool music_resume = false;
  std::string debug_room;
  std::string debug_flow;
  std::uint32_t debug_seed = 0;
  bool debug_screenshot = false;
  bool debug_autowalk = false;
  int debug_action_tick = 200;
  int debug_auto_target = -1;
  int debug_screenshot_tick = -1;
  std::string language = "en";
  std::string portraits = "2021";
  std::string bgm_source = "remastered";
  bool debug_exit_after_screenshot = false;
  bool debug_log = false;
  bool steam = false;
  // [Game] Achievements: OpenCross's own achievement set.
  bool achievements = false;
  // [Game] HideAchievementNotices: no unlock popup or toast, for OpenCross's achievements and Steam's alike.
  bool hide_achievement_notices = false;
  // [Game] OpenCrossMenu: the OpenCross row of the main menu (Chronicle, Extras, Dialogue log) and everything they record: the
  // collection file (enemies met and beaten, characters, elements and key items had, the Extras unlocks), the dialogue log, the
  // room-script scan. On in the player's ini (use_player_defaults).
  bool opencross_menu = false;
  // [Game] RecordsShowAll: the record pages show every entry as met, defeated and with all its loot received.
  bool records_show_all = false;
  // [Game] RecordsHints: what the record pages tell of chances still open (kRecordsHintNames: off, hints, full).
  int records_hints = 0;
  // [Game] ExtrasUnlockAll: the Extras pages show everything as unlocked.
  bool extras_unlock_all = false;
  bool debug_panels = false;
  int debug_entrance = 0;
  int debug_auto_confirm = 0;
  bool debug_control = false;
  bool debug_control_depth = false;
  // [Debug] DraftDir: a mod folder outside the game's mods folder, loaded first (vfs::ModManager::scan `draft`).
  std::string debug_draft_dir;
  bool debug_auto_teleport = false;
  int debug_sweep_ticks = 0;
  int debug_sweep_talk = 0;
  int debug_show_message = -1;
  int debug_show_choice = -1;
  int debug_show_choice_first = 0;
  int debug_show_face = -1;
  int debug_show_flags = 0;
  std::string debug_script;
  // [Debug] ScriptMods: a scripted run keeps the enabled mods (and their mod.ini features), to test a mod's rooms and features.
  bool debug_script_mods = false;
  int debug_script_speed = 2;
  std::string debug_record;
  std::string debug_replay;
  int debug_battle = -1;
  bool debug_battle_auto = false;
  // [Debug] Showcase / ShowcaseStage: the Battle= scene shows every playable character on stage bg_NN (-1 = the
  // scene's own) with the free camera on.
  bool debug_showcase = false;
  int debug_showcase_stage = -1;
  // [Debug] BattleParty / BattleField: the Battle= scene's party (character ids, slot 0 first; empty = 0, 1, 22) and battlefield
  // (stage bg_NN; -1 = ShowcaseStage, else the scene's own). Read only, like Control.
  std::string debug_battle_party;
  int debug_battle_field = -1;
  // [Debug] BattleIntroLive: the Battle= scene's stage intro (`bti*`) plays live for the load's ticks before the party intro cuts it, as
  // the game shows it under the field's hand-over (without one the load fast-forwards it): an editor's stage preview. Read only.
  bool debug_battle_intro_live = false;
  // [Debug] HoldScripts: a controlled run's room stops running scripts after its INIT (FieldWorld::set_hold_scripts): effects and
  // background animation go on, no cutscene starts. Also a `plan` key.
  bool debug_hold_scripts = false;
  // [Debug] ForceBranches: `<pc>:<to>,...` (decimal script addresses): in a controlled run, after the instruction at <pc> runs the record
  // goes on at <to> (FieldVM::set_forced_branches): an editor's run of one way of a test. Also a `plan` key; empty = none.
  std::string debug_force_branches;
  // [Debug] SkipBattles: in a controlled run, a battle the field asks for (A3 / C9) is not fought: after the encounter's hand-over it ends
  // at once with a result (0 won, 1 lost, 2 fled; the field comes back as from a losable fight) and the scene goes on. A list `r,r,...`:
  // the run's nth skipped battle takes the nth result, later ones the last. Empty or -1 = fought.
  // An editor's scene preview: the scene around a fight or a movie plays out. Also `plan` keys.
  std::vector<int> debug_skip_battles;
  // [Debug] SkipMovies: a movie the field asks for (7E / D4) is over at once.
  bool debug_skip_movies = false;
  // [Debug] SkipMenus: a screen a script opens (a save point's menu, a shop, name entry; one a route's `request` opens too) closes at
  // once, as when the player backs out of it; the scene goes on. Also a `plan` key.
  bool debug_skip_menus = false;

  Cheats cheats;
  MultiplayerSettings multiplayer;
  // [Guide] Enabled: the guide overlay (its settings row, the hotkey); Url: the guide it shows (empty = none picked).
  bool guide_enabled = false;
  std::string guide_url;
  // [CrossWalk] local companion HTTP+SSE (Protocol v1). Enabled opens the listener in a --config run too; a player run always listens.
  bool crosswalk_enabled = false;
  int crosswalk_port = 18766;
  int crosswalk_interval_ms = 250;
  int settings_x = -1, settings_y = -1, settings_w = -1, settings_h = -1;
  std::string settings_tab;

  // load() returns false when the file is missing or unreadable (defaults stay in place).
  bool load(const std::filesystem::path& file);
  // save() never writes RDE's five play-time toggles (FastMode, SlowMode, NoEncounters, BattleBoost, AutoBattle).
  bool save(const std::filesystem::path& file) const;
  // The sections and keys save() writes.
  Ini to_ini() const;
  // Switches those five off: RDE starts every launch with them off. load() still reads them (a --config ini for tests).
  void clear_session_toggles();
  // The player's own ini (not a --config one) reads a missing key with the player's defaults: the Graphics tab's enhancements on the HD
  // models in fields, RenderScale 2, OpenCross's achievements on and achievement notices hidden, the OpenCross menu row on. Called before
  // load(); a --config ini keeps the faithful member defaults.
  void use_player_defaults();
};

// First launch (no opencross.ini): the [Game] Language the OS asks for: en fr it de es -> the same, ja -> jp, anything else en.
// `codes` are SDL_GetPreferredLocales() language codes in preference order ("en", "ja", "pt"...); the first supported one wins.
std::string language_from_locales(const std::vector<std::string>& codes);
// SDL_GetPreferredLocales() mapped by language_from_locales (SDL must be initialised); "en" when the OS reports nothing.
std::string detect_os_language();
// [Debug] SkipBattles' value: `r,r,...` results (0..2) in battle order; empty, -1 or nothing valid = none (the battles are fought).
std::vector<int> parse_skip_battles(const std::string& text);

}  // namespace oc::platform
