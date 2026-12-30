#pragma once
// Immutable CompanionSnapshot DTOs for CrossWalk Protocol v1 (deep copies only; never engine pointers).
#include <cstdint>
#include <optional>
#include <string>
#include <vector>

namespace oc::crosswalk {

inline constexpr int kProtocolVersion = 1;
inline constexpr const char* kDefaultBindHost = "127.0.0.1";

enum class Health { Ok, Degraded, Unavailable };

struct StatsSnap {
  int atk = 0;
  int def = 0;
  int hit = 0;
  int evd = 0;
  int mag = 0;
  int mdef = 0;
};

struct EquipmentSnap {
  int weapon = 0;
  int armour = 0;
  int accessories[3] = {0, 0, 0};
  std::string weapon_name;
  std::string armour_name;
  std::string accessory_names[3];
};

// Bag / element-stock row for Status ELEM / EQUIP panes (read-only).
struct StockItemSnap {
  int id = 0;
  int qty = 0;
  std::string name;
  int colour_index = -1;
  std::string colour;
  // attack/healing/… or weapon/armour/accessory/material
  std::string kind;
  // Gear eligibility bits (ItemInfo::equip_lo / equip_hi); −1 = unknown / N/A (elements, key items).
  int equip_lo = -1;
  int equip_hi = -1;
  // Joined waa_spec lines (equip description); empty when unknown.
  std::string desc;
  // GearRec combat terms for client-side equip compare fallback (−1 = N/A).
  int power = -1;
  int mag = -1;
  int acc = -1;
  int flags = -1;
  // Element bag: native allocation level (1-based) + window byte for companion window_ok.
  int native_level = -1;
  int window_byte = -1;
};

struct GridCellSnap {
  int row = 0;
  int col = 0;
  int element_id = 0;
  int qty = 0;
  bool locked = false;
  // battle: Unit::used (spent / empty stack); party grids leave false
  bool used = false;
  // battle: sealed or summon-blocked
  bool greyed = false;
  // display label including +/-X when applicable
  std::string name;
  // table name without level offset
  std::string base_name;
  // 0..5 plate colour, 7 = multi/Chrono Cross, -1 none
  int colour_index = -1;
  // green/white/black/red/yellow/blue/multi/none
  std::string colour;
  // row - (nativeLevel-1), clamped display magnitude used in name
  int level_delta = 0;
  // attack/summon/support/healing/consumable/trap/tech/other — for viewer symbol endpoints
  std::string kind;
};

struct PartyMemberSnap {
  int slot = 0;
  int char_id = -1;
  std::string name;
  int hp = 0;
  int max_hp = 0;
  // Gear-modified combat figures (ATK / HIT% / DEF / EVD% / M.ATT / M.DEF).
  std::optional<StatsSnap> stats;
  // Raw SaveChar figures shown on party cards as STR / ACC / MAG / RES / AGI / M.RES.
  std::optional<StatsSnap> base_stats;
  std::optional<int> stamina_recovery;
  // colour bit from GameState::innate
  std::optional<int> innate_colour;
  std::optional<int> innate_colour_index;
  std::string innate_colour_name;
  std::optional<EquipmentSnap> equipment;
  std::vector<GridCellSnap> grid;
  std::vector<std::string> status_persist;
  std::optional<int> model_id;
  // ome.txt profile lines (Age / From / Height …), up to 7.
  std::vector<std::string> profile;
};

// Inactive recruited character available for party SWAP and the companion roster pane.
struct RosterMemberSnap {
  int char_id = -1;
  std::string name;
  int hp = 0;
  int max_hp = 0;
  std::optional<StatsSnap> stats;
  std::optional<StatsSnap> base_stats;
  std::optional<int> stamina_recovery;
  std::optional<int> innate_colour;
  std::optional<int> innate_colour_index;
  std::string innate_colour_name;
  std::optional<EquipmentSnap> equipment;
  std::vector<GridCellSnap> grid;
  std::vector<std::string> status_persist;
  std::optional<int> model_id;
  std::vector<std::string> profile;
};

struct LocationSnap {
  int room_id = -1;
  int prev_room_id = -1;
  std::string room_stem;
  int scenario = -1;
  // Save-file caption from savetbl (story progression), e.g. "An Ancient Fort -".
  std::string location_name;
  std::string location_name2;
  // Current map / place name for the live room (area_name, or Home/Another/"World Map" on wld_*).
  std::string map_name;
  // data::world_of(room_stem): true=Home, false=Another. Omitted when stem has no world letter.
  // Updates as soon as the post–world-cross room loads (not deferred to the next wld_* visit).
  std::optional<bool> home_world;
  // Prophet / Melchior talk done (scenario >= 0x34). Until then companion hides the emblem and
  // labels wld_* as "World Map". Omitted when scenario unknown → companion shows labels.
  std::optional<bool> world_labels_unlocked;
};

struct BattleUnitSnap {
  int index = 0;
  bool present = false;
  bool pc = false;
  int src_id = 0;
  std::string name;
  int hp = 0;
  int max_hp = 0;
  StatsSnap stats;
  int stamina = 0;
  // current element level index (−1 = none); display Lv = gauge + 1
  int gauge = -1;
  // deepest usable grid row (−1 = none)
  int gauge_max = -1;
  int countdown = 0;
  std::vector<std::string> status;
  // colour bit
  int innate = 0;
  int innate_colour_index = -1;
  std::string innate_colour_name;
  bool guard = false;
  std::optional<int> form;
  std::vector<GridCellSnap> grid;
  // Enemy HP Feature ([Cheats] EnemyHpBars): companion shows HP when true (defeated-only vs always).
  bool hp_shown = false;
  bool previously_defeated = false;
  // Stage ring home X (larger = further right); companion sorts foe cards left→right.
  float home_x = 0.0f;
  // Enemy letter 1=A, 2=B… (0 = none). Companion appends "-A" like the battle HUD.
  int letter = 0;
  // Sex nibble of Unit::gender >> 14: 1=male, 2=female, 0=unknown.
  int sex = 0;
  // Script-/FX-hidden (off-stage until summoned). Companion hides enemy cards while true.
  bool hidden = false;
  // Top-screen HP damage/heal number currently flying for this unit (gate companion card HP / floaters).
  bool hp_float_visible = false;
  // In-game bestiary card (Chronicle): met / defeated gates.
  bool bestiary_met = false;
  bool bestiary_defeated = false;
  // Record max HP / gold when known (defeated); companion still gates display.
  int bestiary_max_hp = 0;
  int bestiary_gold = 0;
  // Base record stats (atk, hit, mag, def, evd, mdef) when defeated.
  StatsSnap bestiary_stats;
  bool bestiary_stats_known = false;
  // Drop / rare drop / steal / rare steal names; empty string = unknown (???); "-" = empty slot once defeated.
  std::string drop;
  std::string rare_drop;
  std::string steal;
  std::string rare_steal;
  bool drop_known = false;
  bool rare_drop_known = false;
  bool steal_known = false;
  bool rare_steal_known = false;
  // comma list or "-" / empty→???
  std::string weak_status;
  bool weak_status_known = false;
  // Doppelgang: 0 unknown, 1 "Can copy", 2 "Copied" (pool), −1 uncopyable ("-").
  int doppelgang = 0;
  std::vector<std::string> locations;
  bool locations_known = false;
};

struct BattleGrowthSnap {
  int stars = 0;
  int progress = 0;
  int counter = 0;
};

struct BattleMenuSwapSnap {
  int char_id = 0;
  std::string name;
  int hp = 0;
  int max_hp = 0;
  int colour_index = -1;
};

// The in-game command menu as the engine shows it (companion mirrors it; absent = companion shows nothing extra).
struct BattleMenuSnap {
  // none | top | target | hit | element | swap
  std::string state = "none";
  int pc = -1;
  int cursor = 0;
  std::vector<std::string> rows;
  std::vector<int> row_dim;
  std::string target_mode;
  int target = -1;
  std::vector<int> targets;
  std::string pending;
  int pending_cell = -1;
  int hit_pct[3] = {0, 0, 0};
  int hit_dim[3] = {0, 0, 0};
  int hit_yellow[3] = {0, 0, 0};
  int hit_rows = 4;
  bool hit_element_dim = false;
  bool hit_swap_dim = false;
  // HIT% pick meter: strength 0..2 per bar; done count are grey (ended).
  std::vector<int> hit_meter_picks;
  int hit_meter_done = 0;
  std::vector<std::string> cell_modes;
  std::vector<BattleMenuSwapSnap> swap;
  int swap_cursor = 0;
};

struct BattleSnap {
  int scene_id = -1;
  std::string outcome = "ongoing";
  std::optional<bool> versus;
  std::optional<std::string> turn_side;
  std::optional<std::string> acting_side;
  // acting PC party slot (0..2); −1 unknown
  int active_index = -1;
  std::vector<BattleUnitSnap> units;
  std::vector<std::vector<GridCellSnap>> party_grids_live;
  BattleGrowthSnap growth;
  // Companion battle menu battlefield plate (blurred/darkened). Empty = companion uses local starter.
  std::string backdrop_url;
  // The field as it was when the battle began.
  std::string field_backdrop_url;
  // Optional cast takeover (party or enemy element/tech). Empty fx/name = none. colour -1 = unknown.
  std::string cast_fx;
  std::string cast_name;
  int cast_colour = -1;
  int cast_element_id = -1;
  bool cast_enemy = false;
  // Mirror of [Cheats] EnemyHpBars / EnemyHpNumbers for companion foe cards.
  // off | defeated | always
  std::string enemy_hp_mode;
  bool enemy_hp_numbers = false;
  std::optional<BattleMenuSnap> menu;
};

struct FieldEffectSnap {
  int ring[3] = {-1, -1, -1};
  std::string ring_names[3];
  bool colour_row_shown = false;
  int summon_stars_left = 0;
  // Battle::field_state() & 3: 0 = none, 1 = Diminish, 2 = Magnify.
  int power_mod = 0;
};

// Post-battle results companion (PowerUp / Spoils / Boost).
struct ResultsMemberSnap {
  int slot = -1;
  int char_id = -1;
  std::string name;
  bool present = true;
  // false = bench / inactive with growth
  bool active = true;
  bool ko = false;
  bool has_gain = false;
  int hp = 0;
  int max_hp = 0;
  // Order matches BattleResults: maxHP, ATK, DEF, HIT, EVD, MAG, MDEF.
  int stats[7] = {};
  int gains[7] = {};
};

struct ResultsDropSnap {
  bool element = false;
  int id = 0;
  int colour_index = -1;
  std::string colour;
  std::string name;
  // element kind or item kind label
  std::string kind;
};

struct ResultsHealSnap {
  int id = 0;
  int count = 0;
  std::string name;
  int colour_index = -1;
  std::string colour;
};

struct ResultsSnap {
  // powerup | boost | spoils | exit | other
  std::string screen;
  // raw BattleResults::Phase name
  std::string phase;
  int gold = 0;
  bool star_up = false;
  bool star_page = false;
  int star = 0;
  int counter = 0;
  // index into gainList / current PowerUp focus
  int cur = 0;
  // −1 when not on heal menu
  int heal_cursor = -1;
  std::vector<int> gain_list;
  std::vector<ResultsMemberSnap> active;
  std::vector<ResultsMemberSnap> inactive;
  std::vector<ResultsDropSnap> drops;
  // available on Boost menu
  std::vector<ResultsHealSnap> healers;
  // consumed after heal confirm
  std::vector<ResultsHealSnap> used;
  // Live header art when published; companion falls back to local park PNG.
  std::string header_url;
};

struct CompanionSnapshot {
  int protocol_version = kProtocolVersion;
  std::string engine_version;
  std::string engine_commit;
  std::uint64_t sequence = 0;
  std::optional<std::uint64_t> sim_ticks;
  std::vector<std::string> capabilities;
  std::string mode = "booting";
  Health health = Health::Unavailable;
  std::string language;
  // Live OpenCross Enhancements → Element colour symbols (config.element_symbols).
  bool element_symbols = false;
  std::optional<LocationSnap> location;
  std::vector<PartyMemberSnap> party_members;
  std::optional<int> gold;
  std::optional<int> stars;
  std::optional<int> stars_total;
  std::optional<int> play_seconds;
  std::vector<int> key_items;
  // id+name (+ optional art via /assets/keyitem)
  std::vector<StockItemSnap> key_item_details;
  // Field key-item display order as 1-based ids (permutation from field.prg); empty = ascending.
  std::vector<int> key_item_order;
  // Customize options word
  std::optional<int> options;
  // GameState::skin 0..14
  std::optional<int> window_skin;
  // SaveSlot::frames owned-skin bitmask
  std::optional<int> window_frames;
  std::optional<bool> ng_plus;
  // available recruits not in the active trio
  std::vector<RosterMemberSnap> roster;
  // bag elements for ELEM inventory
  std::vector<StockItemSnap> element_stock;
  // bag gear for EQUIP replacements
  std::vector<StockItemSnap> item_stock;
  // Party Swap (OpenCross feature kPartySwap): companion Swap button / roster filter.
  std::optional<bool> party_swap_enabled;
  // key item 1
  std::optional<bool> has_tele_porter;
  // Reserve setting (0 = everyone outside party)
  std::optional<int> party_swap_reserve;
  // non-empty: mandatory party / cutscene, Swap and the Tele-Porter refuse
  std::optional<std::string> party_swap_blocked;
  // when Reserve > 0: only these are swap-in candidates
  std::vector<int> reserve_char_ids;
  // Live [Cheats] toggles (RDE set + common OpenCross toggles) for companion buttons.
  std::optional<bool> cheat_no_encounters;
  std::optional<bool> cheat_battle_boost;
  std::optional<bool> cheat_auto_battle;
  std::optional<bool> cheat_god_mode;
  std::optional<bool> cheat_max_stamina;
  std::optional<bool> cheat_free_elements;
  std::optional<bool> cheat_no_clip;
  std::optional<bool> cheat_always_hit;
  // RDE [Game] FastMode / SlowMode (session speed toggles; exclusive).
  std::optional<bool> cheat_fast_mode;
  std::optional<bool> cheat_slow_mode;
  // Stat Boosts mode: 0 Active Party Only, 1 Active + Swapped, 2 Active Plus Reserve, 3 Full roster growth and heals.
  std::optional<int> cheat_stat_boosts;
  // CrossWalk HP Bars: party feature and [Cheats] EnemyHpBars, published outside battle too.
  std::optional<bool> player_hp_bars;
  std::string enemy_hp_mode;
  // Live audio bus gains (0..1) + pad rumble multiplier (0..3, step 0.5).
  std::optional<float> audio_master;
  std::optional<float> audio_music;
  std::optional<float> audio_sfx;
  std::optional<float> audio_ambience;
  std::optional<float> audio_menu_sfx;
  std::optional<int> audio_voice;
  std::optional<float> audio_rumble_intensity;
  // Live Remaster↔PS1 art + BGM mirrors (HD/SD companion toggle).
  // "hd" | "original" | "modded"
  std::string art_mode;
  // "remastered" | "original"
  std::string bgm_source;
  // CrossWalk Battle UI: "both" | "top" | "bottom".
  std::string battle_ui;
  // Dual Screen Companion feature.
  std::optional<bool> dual_screen_companion;
  std::optional<bool> dual_screen_astral_fmv;
  std::optional<bool> dual_screen_handshake;
  std::optional<bool> companion_connected;
  std::optional<bool> dual_screen_active;
  // QuickSave mod present (companion floppy gates on this).
  std::optional<bool> quick_save_enabled;
  // Player features for the companion's settings list, and the settings it lists under each.
  struct FeatureSettingSnap {
    std::string key;
    std::string label;
    int value = 0, min = 0, max = 1;
    std::vector<std::string> choices;
  };
  struct FeatureSnap {
    std::string section;
    std::string label;
    bool enabled = false;
    std::vector<FeatureSettingSnap> settings;
  };
  std::vector<FeatureSnap> features;
  // Start-pause: companion matches OpenCross pause tint 1:1; inputs disabled while true.
  std::optional<bool> start_paused;
  std::optional<float> pause_tint_r;
  std::optional<float> pause_tint_g;
  std::optional<float> pause_tint_b;
  // Companion boot / attract chrome sync.
  // loading | logo | attract | prompt | titleIdle | fading | field
  std::string title_phase;
  // The open movie (movie.dat member base name) and its clock in seconds; empty while none plays.
  std::string movie_name;
  double movie_seconds = 0.0;
  // Dual Screen Astral FMV session; absent while inactive.
  struct AstralLabSnap {
    bool active = false;
    bool playing = false;
    bool paused = false;
    // engine start scheduled (predictive companion offset)
    bool pending = false;
    // Customize lab theatre (companion may restore lab pane)
    bool lab = false;
    // field Opassa hanyo dual-FMV (cinema takeover, no lab pane)
    bool live = false;
    bool fade_both = true;
    bool dual_screen = true;
    // past handoff: top draw suppressed, audio continues
    bool blank_top = false;
    int offset_hundredths = 0;
    int transition_ms = 0;
    int fade_ms = 600;
    double handoff_sec = 8.0;
    // movie_player.clock() while playing
    double seconds = 0.0;
    // "top" | "bottom"
    std::string screen;
    // base name (a08hanyo / b08hanyo)
    std::string movie;
    // /api/v1/assets/fmv?id=astral
    std::string fmv_url;
    // loose mp4/mkv when VFS has one; else empty → companion uses frame PNG
    std::string video_url;
  };
  std::optional<AstralLabSnap> astral_lab;
  // Newest-last dialogue log lines for companion LOG pane (capped).
  struct DialogueLineSnap {
    // "line" | "divider"
    std::string kind;
    int face = -1;
    std::string speaker;
    std::string text;
    std::string area;
    int play_seconds = 0;
  };
  std::vector<DialogueLineSnap> dialogue_log;
  // The passcodes the player has learned, in the game's language.
  std::vector<std::string> learned_passcodes;
  std::optional<BattleSnap> battle;
  std::optional<FieldEffectSnap> field_effect;
  std::optional<ResultsSnap> results;
};

inline const char* health_name(Health h) {
  switch (h) {
    case Health::Ok: return "ok";
    case Health::Degraded: return "degraded";
    case Health::Unavailable: return "unavailable";
  }
  return "unavailable";
}

std::string snapshot_json(const CompanionSnapshot& snap);
std::string info_json(const CompanionSnapshot& snap, const std::string& bind);
std::string health_json(const CompanionSnapshot& snap, bool enabled, const std::string& bind);

}  // namespace oc::crosswalk
