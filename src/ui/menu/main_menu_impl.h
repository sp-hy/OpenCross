#pragma once
// Internals of the main menu shared by its screen files: the text colours, the in-executable screen strings, the per-frame input and
// draw-command types, and the full MainMenu::Impl declaration. The setup and input live in main_menu.cpp, the drawing primitives in
// main_menu_draw.cpp, and each screen (main list / status, elements, equip / key items, settings, save) in its own main_menu_*.cpp.
#include <array>
#include <chrono>
#include <functional>
#include <map>
#include <optional>
#include <string>
#include <vector>

#include "data/char_name.h"
#include "import/ps1_font.h"
#include "platform/keymap.h"
#include "ui/lowres.h"
#include "ui/menu/main_menu.h"
#include "ui/menu/menu_common.h"
#include "ui/menu/use_flow.h"
#include "ui/ps1_font.h"
#include "ui/scroll_text.h"

namespace oc::ui {

using namespace menudraw;

namespace mainmenu {

const u32 kText = rgb(206, 197, 197), kName = rgb(164, 164, 164), kSel = rgb(192, 120, 0), kGold = rgb(255, 214, 102);

// Screen strings kept in the executable rather than in lang.dat (main list, Use / Allocate picker, screen titles), columns EN FR IT DE ES JP.
struct Str6 {
  const char* by_lang[6];
};
// The OpenCross row's label (main_menu_opencross.cpp).
extern const Str6 kOpenCrossLabel;

// The menutest text styles: the font slot, the scale multiplier and the canvas-px nudges (dx / dy are added after scaling) of a list
// entry with `flags` (bits 0-7 = style; bit 16 = force JP, bit 17 = force non-JP) for the global language (0 en, 1 fr, 2 it, 3 de, 4 es,
// 5 jp). The effective language picks the default slot (kb for JP, else bn) and the slot of styles 2 / 3 / 7 (ik for JP); the per-language
// styles 0x64-0x67 use the global language's slot. Only the styles the menu screens use are listed; others get the default slot at 0.7.
struct MtStyle {
  int slot;
  float mul, dx, dy;
};
MtStyle mt_style(u32 flags, int lang_index);

struct Nav {
  bool up = false, down = false, left = false, right = false, ok = false, cancel = false, tri = false, sq = false, l1 = false,
       r1 = false;
  // Held this update (no repeat): the four directions and L2 / R2 (keyboard SlowSpeed / FastSpeed, pad triggers past half way).
  bool held_up = false, held_down = false, held_left = false, held_right = false, l2 = false, r2 = false;
  // The keyboard's PageUp / PageDown / Home / End (the scrolling pages).
  bool page_up = false, page_down = false, home = false, end = false;
  // A description box's scroll step (ScrollKeys): -1 a line up, +1 down.
  int scroll = 0;
};

struct Cmd {
  // Icon: an element colour icon centred on (x, y), w canvas units wide; `icon` is its colour index and `light` its brightness (0..255).
  enum Kind : u8 { Rect, Img, Text, Icon } kind = Rect;
  render::TexRef set = {};
  float x = 0, y = 0, w = 0, h = 0, u0 = 0, v0 = 0, u1 = 1, v1 = 1;
  int icon = 0, light = 255;
  u32 color = kWhite;
  std::u32string text;
  render::FaceId face = render::kNoFace;
  float scale = 1;
  // Added to the picture (the PS1's B + F semi-transparency) instead of alpha-blended.
  bool add = false;
};

// One box of the save / load grid. The boxes follow the card's DIRECTORY order (one box per block of every CHRONOnn file) and a box shows
// the file number of its entry, so box k is not file k on a card whose files are not in number order. `slot` = the CHRONOnn number of the
// box's file, `block` its memory-card block, `scenario` the story progression the location caption is keyed by, `flags` the summary's two
// flag bits (bit 0 = a cleared save).
struct SavePrev {
  bool used = false;
  int slot = -1;
  std::array<u8, 3> party{};
  u32 frames = 0, gold = 0;
  int stars = 0;
  int block = 0;
  u32 scenario = 0;
  u8 flags = 0;
  // The block failed the checksum: it previews, but a load shows the corrupted message.
  bool corrupted = false;
  // The leader's name in that game.
  std::u32string leader;
};

enum class GridPrompt { None, RemoveAll, AutoAllocate, FillBlanks, Sort, PresetSave, PresetLoad, PresetReport };

// What a member card shows (MainMenu::Impl::card_body): a character's record, or an enemy's. `known` false = the numbers are not revealed;
// grid_character = the character whose grid minimap the card carries (-1 none). wide_hp = the HP row holds up to five digits a side
// (an enemy's), in fixed columns.
struct CardValues {
  std::u32string name;
  int cur_hp = 0, max_hp = 0;
  bool hp_low = false;
  bool wide_hp = false;
  // Known HP that means nothing (a record above the unit HP cap): "???" for both numbers.
  bool hp_unknown = false;
  int innate = 0;
  // ATK, HIT, MAG, DEF, EVD, MDEF (the captions STR. ACC. MAG. RES. AGI. M.RES).
  std::array<int, 6> stats{};
  int stamina = 0;
  bool known = true;
  int grid_character = -1;
};

}  // namespace mainmenu

using namespace mainmenu;

// ================================================================================================================
struct MainMenu::Impl {
  // ---- services
  render::GpuContext* ctx = nullptr;
  const vfs::Vfs* vfs = nullptr;
  render::SpriteBatch* sprites = nullptr;
  render::TextBatch* text = nullptr;
  const data::GameTables* tables = nullptr;
  const MenuRules* rules = nullptr;
  import::Lang lang = import::Lang::En;
  import::LangTables lt;
  // Menu text faces of the current art mode: labels = slot 4 bn_70 (`face_gn`, `gn` is its glyph table), numbers / JP = slot 0 kb_70,
  // JP labels = slot 9 ik_70; original art swaps only the font files (large_ -> small_).
  font::FontSet fonts;
  std::shared_ptr<const import::SpriteFont> gn;
  render::FaceId face_gn = render::kNoFace, face_kb = render::kNoFace, face_ik = render::kNoFace;
  // Art mode the faces above belong to.
  int fonts_mode = -1;
  TexCache texs;
  Tex* cursor_tex = nullptr;
  // [Video] Ps1ResUi: the screen drawn at the PS1 display size and scaled up.
  LowRes lowres;
  bool ready = false;
  std::function<void(int)> sfx_fn;
  std::function<void(int, u32)> sfx_layer_fn;
  save::SaveDat* save_dat = nullptr;
  save::OcSaves* page = nullptr;
  std::filesystem::path save_out;

  // ---- state
  GameState* gs = nullptr;
  ArtMode mode = ArtMode::Hd;
  std::string portrait_set = "2021";
  MenuScreen screen = MenuScreen::Main;
  bool closed = true, can_save = true;
  // The retried battle's menu (open_limited): only Elements, Equip and Items of the main list can be chosen.
  bool limited = false;
  bool main_row_open(int entry) const { return !limited || (entry >= 1 && entry <= 3); }
  // Debug tab tools were used: the save screen shows a warning (saving itself stays allowed).
  bool save_locked = false;
  int frames = 0;
  // Screen transitions, in ticks. Open (a screen opened from the main list or the Use / Allocate list): the screen fades linearly to
  // black over kOpenFade ticks while the member cards slide right and, on the way to a character screen, the other portraits drop and the
  // chosen one moves to the first slot. Back (a screen left for the main list): the screen fades over kBackFade ticks and stays black.
  // Both last kTransitionTicks; the next tick cuts to the new screen at full brightness. The menu takes no input meanwhile.
  enum class Transition { None, Open, Back };
  static constexpr int kOpenFade = 30, kBackFade = 8, kTransitionTicks = 32;
  Transition transition = Transition::None;
  int transition_t = 0, back_cursor = 0;
  bool back_to_pick = false, portraits_away = false;
  MenuScreen open_target = MenuScreen::Main;
  // Last-used input device: false = gamepad glyphs, true = keyboard glyphs.
  bool kb_mode = false;
  // pick_for: 0 status, 1 grid, 2 equip.
  int main_cur = 0, mem_cur = 0, sub = 0, pick_cur = 0, pick_for = 0;
  int member = 0;
  int choice_cur = 0;
  // Status: the profile panel (shown first) or the equipment frames.
  bool profile = true;
  // Roster list of all 44 characters, opened by moving left past the first member while picking: it slides in, runs, slides out.
  // roster_ask = the Triangle "remove all" prompt (Grid / Equip picks), roster_no = its cursor (0 Yes, 1 No). A character picked
  // from it stands in for party slot 0 (`stand_in`) until the screen it opened is left.
  enum class Roster { Off, In, On, Out };
  static constexpr int kRosterRows = 17, kRosterSlide = 20;
  Roster roster = Roster::Off;
  int roster_anim = 0, roster_top = 0, roster_row = 0, roster_no = 0;
  bool roster_ask = false;
  int stand_in = -1;
  // elements: use
  UseFlow use;
  // elements: grid. focus 0 = the stock list, 1 = the grid row of `cell_row`. List rows 0 / 1 are Remove All / Remove, or with
  // `label_page` 1 (Right on the list) Auto Allocate / Fill Blanks, or with 2 (only while the grid presets are on) Save Preset / Load
  // Preset. An element (or Remove) picked in the list first waits for a cell
  // (`pick_element`); a cell picked first waits for an element or Remove from the list (`pick_cell`), or, taken back onto the grid, for a
  // cell to swap with (`swapping`, from swap_row / swap_col). `prompt` is the question in the description panel, `prompt_cur` its
  // choice. list_dim / grid_dim: that half has lost its highlight.
  int focus = 0, list_cur = 0, list_scroll = 0, cell_row = 0, cell_col = 0, swap_row = -1, swap_col = -1, prompt_cur = 0;
  int label_page = 0;
  bool pick_element = false, pick_cell = false, swapping = false, list_dim = false, grid_dim = false;
  GridPrompt prompt = GridPrompt::None;
  // Grid timing in menu frames (`frames`): input waits until grid_unlock; the cell names of the shown row reappear one per frame from
  // labels_from; a row change slides the old row out and the new one in from slide_from (slide_dir +1 = out to the left, slide_row =
  // the row sliding out).
  int grid_unlock = 0, labels_from = -100, slide_from = -100, slide_dir = 0, slide_row = 0;
  // equip
  int eslot = 0, eq_cur = 0, eq_scroll = 0;
  bool eq_list = false;
  // Detail panel tweaks (feature kDetailedDescriptions): the description boxes of the equipment and Elements screens, scrolled by line.
  DescriptionOptions desc;
  ScrollText eq_text, el_text;
  ScrollKeys scroll_keys;
  // key items / settings / save
  int ki_cur = 0, ki_scroll = 0;
  int set_cur = 0;
  bool skin_pick = false;
  // Played from the discs: the Vibration Function and stick rows are live only with a pad that has motors / any pad (update_settings).
  bool vibration_live = true, stick_live = true;
  // The Controller assignment page: 0 closed, 2 field pair, 3 battle pair; pad_cur = its cursor row, pad_l2 / pad_r2 the trigger
  // state of the last update.
  int pad_state = 0, pad_cur = 0;
  bool pad_l2 = false, pad_r2 = false;
  // save_cur: save grid cursor, slot - 1 (slots 1..14); top_cur: Save / Load choice (0 save, 1 load);
  // save_phase: 0 = Save / Load choice, 1 = slot grid / page list, 2 = save choice, 3 = "No save data" message, or with
  // card_msg_corrupt the "Save data in Slot n is corrupted." message (since frame card_msg_start), 4 = saving (the file is written;
  // the progress screen holds input until the chimes, then the Save / Load choice, or the save choice in save_only mode); save_card: the choice (0 = the OpenCross page, 1 = Slot 1, 2 = Slot 2); load_mode: the grid is the Load tab;
  // load_cur: load grid cursor, slot 0..14 (0 = the auto-save); page_cur / page_top: the page's cursor row (= file number, 0 = its
  // auto-save) and first visible row.
  int save_cur = 0;
  int top_cur = 0;
  int save_phase = 0;
  int save_card = 1;
  int page_cur = 1, page_top = 0;
  // The page's cursor row and first visible row as last left, for the rest of the session: [0] Save, [1] Load (cur -1 = not visited).
  struct PageMemory {
    int cur = -1, top = 0;
  };
  std::array<PageMemory, 2> page_memory{};
  int card_msg_start = 0;
  bool card_msg_corrupt = false;
  bool load_mode = false;
  // Opened by open_save_list: the save choice is the first screen and its Cancel closes the menu.
  bool save_only = false;
  int load_cur = 0;
  bool save_confirm = false;
  bool load_pending = false;
  // A file was written since open().
  bool saved = false;
  // load_card: 0 = the OpenCross page, 1 / 2 = the memory cards.
  int load_card = 1, load_slot = 0, load_block = 0;
  int confirm_cur = 1;
  // dial needle: current angle, the settled selection, the 0..10 easing step, the list the angle belongs to
  int hand_angle = 0, hand_settled = 0, hand_step = 0, hand_list = -1;
  std::array<SavePrev, 15> prev{};
  // With quick_save_slot the rows are the auto-save and the Quick Save (save_layout::page_file_of_row), then files 1..100.
  std::array<SavePrev, save::kOcFiles + 2> page_prev{};
  bool quick_save_slot = false;
  bool quick_save_first = false;
  // transient message
  std::string msg;
  int msg_frames = 0;
  // Frames from a save's confirm until its chimes play and the saving screen ends (0 = none pending).
  static constexpr int kSaveChimeDelay = 22;
  int chime_frames = 0;
  // Card saves: the file number the saving screen draws on the cursor box (-1 = none); the grid keeps the boxes read before the write
  // until the saving screen ends.
  int saving_file = -1;
  DirectionRepeat<4> repeat;

  // ---- drawing
  float zoom = 1, ox = 0, oy = 0;
  // T / TP text scale at rel 1 (bn_70).
  static constexpr float base = 0.36f;
  // List rows (item / key item names, the Customize rows): RDE's 0.35 text scale, pen 1.6 PS1 px left of the row's x.
  static constexpr float kRowRel = 0.97f, kRowDx = -1.6f;
  std::vector<Cmd> cmds;
  // Button glyphs / key caps of the screen being built: drawn after everything else, over the frame borders.
  std::vector<Cmd> key_caps;
  // Frames / dots handed to the text layout audit (render::TextBatch::audit_obstacle), canvas units.
  struct AuditBox {
    float x, y, w, h;
    std::string label;
  };
  std::vector<AuditBox> audit_boxes;
  std::map<int, std::u32string> name_cache;
  const std::map<int, std::u32string>* custom_names = nullptr;
  MainMenu::SavedNameLookup saved_name;
  MainMenu::PreviewNameLookup preview_name;

  // Portrait folder of the faces, slot icons and playtim portraits: original art = 1999, HD art = the [Game] Portraits choice.
  std::string face_set() const { return mode == ArtMode::Hd ? portrait_set : std::string("1999"); }

  // Defined in main_menu.cpp.
  bool init(render::GpuContext& context, const vfs::Vfs& files, render::SpriteBatch& sprite_batch, render::TextBatch& text_batch,
            const data::GameTables& game_tables, import::Lang language);
  void select_fonts();
  void shutdown();
  std::string menu_str(u32 addr, const char* fallback);
  // char_name: a party member's name in the open game. default_char_name: the language's name of the id. saved_leader: the leader of a saved game.
  std::u32string char_name(int id);
  std::u32string default_char_name(int id);
  std::u32string saved_leader(const save::SaveSlot& data, const std::map<int, std::u32string>& ext_names);
  std::u32string item_name(int id);
  std::u32string element_name(int id);
  std::u32string key_item_name(int id);
  std::string table_row(std::string_view table, int key);

  // ===================================================== party helpers
  std::vector<int> party() const {
    std::vector<int> members = gs->party();
    if (stand_in >= 0) {
      if (members.empty()) members.push_back(stand_in);
      else members[0] = stand_in;
    }
    return members;
  }
  // Status-screen model and its camera: turning by itself until Triangle hands the camera to the pad (model_cam_manual), then square cycles
  // the poses 0..2. Entering the screen and L1 / R1 start it again.
  MenuModelView* model_view = nullptr;
  bool model_wanted = false;
  MenuCamera model_cam;
  // model_cam before the last model tick.
  MenuCamera model_cam_prev;
  bool model_cam_manual = false;
  int model_pose = 0;
  u32 model_session = 0;
  // cmds index where the parchment ends: the Status model (shadow, body, weapons, effects) is drawn there, under the frames, text, compass
  // swirls, key caps and legend (retail: the PS1 frame holds only the parchment and the 3D model; RDE draws the UI over it).
  size_t model_layer = 0;
  // 60 Hz menu frames spent on the Status screen; the model logic (camera, pose, blink, effects) ticks on every second one.
  int model_frames = 0;
  std::chrono::steady_clock::time_point model_clock{};

  // Defined in main_menu.cpp.
  int cur_char() const;
  void cycle_member(int step);
  void sfx(int id);
  void begin_saving(const std::string& line);
  void end_saving();
  void say(const std::string& message_text, int duration_frames = 150);
  Nav poll(const platform::Input& in);
  void open(GameState& state, bool allow_save);
  // enter / back_to_main go through the screen transition where one applies; show / land_on_main switch at once.
  void enter(MenuScreen target);
  void show(MenuScreen target);
  // to_pick: land on the member pick again (cursor on the member just used) instead of the plain list.
  void back_to_main(int cursor, bool to_pick = false);
  void land_on_main(int cursor, bool to_pick);
  // The member pick for Allocate: the Use / Allocate list stays on screen beside it.
  bool allocate_pick() const { return screen == MenuScreen::Main && sub == 1 && pick_for == 1; }

  // Defined in main_menu_save.cpp.
  void load_previews();

  // Defined in main_menu.cpp.
  void update(const platform::Input& in, int ticks);
  static int table_angle(int list, int sel);

  // Defined in main_menu_save.cpp.
  static int save_list_angle(int sel);

  // Defined in main_menu.cpp.
  void hand_tick(int list, int sel, int target);

  static int wrap(int value, int count) { return count <= 0 ? 0 : ((value % count) + count) % count; }

  // Defined in main_menu.cpp.
  void scroll_to(int cur, int& scroll, int rows);
  int party_pick_start() const { return std::min(member, std::max(0, static_cast<int>(party().size()) - 1)); }

  // Defined in main_menu_main.cpp.
  const char* main_label(int row) const;
  void update_main(const Nav& nav);
  void update_roster(const Nav& nav);
  void update_status(const Nav& nav);
  // Menu models run to 0x32 (the weapon packs to 0x31).
  static constexpr int kLastMenuModel = 0x32;
  // The body of a character (data::character_body) and what it picks up to `last` (data::menu_form).
  int body(int character) const;
  int model_number(int character, int last = data::kLastFormBody) const;
  // The weapon part the character holds and the constructs its gear hides.
  void model_gear(int character, MenuModelSlot& slot) const;
  void restart_model();
  void step_model_camera(const Nav& nav, int ticks);
  void update_choice(const Nav& nav);

  // Defined in main_menu_elements.cpp.
  static constexpr u32 kLayerSoundMask = 0x80;
  void update_use(const Nav& nav);
  std::vector<int> grid_list() const;
  int list_element(int index) const;
  int held_element() const;
  int deepest_open_row(int character) const;
  bool element_dim(int character, int id) const;
  void grid_reset();
  void lock_grid(int ticks);
  int slide_offset(int& shown_row) const;
  void to_grid(int row, int lock_ticks, bool rebuild_labels);
  void to_list();
  void move_cell_row(int step);
  void move_cell_col(int step);
  void list_changed();
  void apply_to_cell();
  void update_grid_prompt(const Nav& nav);
  int label_pages() const { return preset_store ? 3 : 2; }
  void update_grid_list(const Nav& nav);
  void update_grid_cells(const Nav& nav);
  void update_grid(const Nav& nav);

  // Defined in main_menu_equip.cpp.
  void update_equip(const Nav& nav);
  void update_keyitems(const Nav& nav);

  // Defined in main_menu_settings.cpp.
  void update_settings(const Nav& nav, const platform::Input& in);

  // Defined in main_menu_save.cpp.
  void update_save(const Nav& nav);
  void do_load();
  void do_save();

  // ===================================================== draw primitives (canvas units)
  // Drawing DSL (all positions are emitted into `cmds` and drawn by draw_view): rect / box_outline / Img = canvas rectangles and sprites;
  // T = canvas-unit text; PX / PY map PS1 px to the canvas; Frame = a panel shape at PS1 (x, y); TP / TPfit = text with its top-left at
  // PS1 (x, y), optionally shrunk to a width; HT / HL / HN / HS = ink-box text (bn label / kb number / menutest style) at PS1 px;
  // Digits = a right-aligned number field. Widescreen groups: with [Video] Widescreen the menus use a widened canvas (x from -canvas_s
  // to 1280 + canvas_s, the window's width) and every primitive adds the current group's shift (Left -wide_s, Right +wide_s, Centre
  // none); wide_s ([Video] WideHud) is at most canvas_s, both are 0 at 4:3.
  enum Group { Left = -1, Right = 1, Centre = 2 };
  float wide_s = 0.0f, canvas_s = 0.0f, gdx = 0.0f;
  // Canvas units the backdrop and the fades cover beyond each side: canvas_s in the PS1-resolution pass, otherwise the window's whole
  // widened frame (the fractional rest of its edge column included).
  float reach = 0.0f;
  // Horizontal clip of sprites and rectangles (canvas x, before the group shift); text is not clipped.
  float sprite_clip_left = -1e9f, sprite_clip_right = 1e9f;
  // Set by set_wide_columns.
  float wide_cols = 0.0f, canvas_cols = 0.0f;
  void group(Group which) { gdx = which == Left ? -wide_s : which == Right ? wide_s : 0.0f; }

  // Defined in main_menu_draw.cpp.
  void emit(Cmd&& cmd);
  void rect(float x, float y, float w, float h, u32 colour);
  void box_outline(float x, float y, float w, float h, float thickness, u32 colour);
  void Img(const Tex* tex, float x, float y, float w, float h, float u0 = 0, float v0 = 0, float u1 = 1, float v1 = 1, u32 colour = kWhite);
  void pick_face(const std::u32string& str, float rel, render::FaceId& face, float& scale) const;
  float tw(const std::u32string& str, float rel = 1);
  void T(float x, float y, const std::u32string& str, u32 colour = kText, float rel = 1);
  void T(float x, float y, std::string_view str, u32 colour = kText, float rel = 1) { T(x, y, utf32(str), colour, rel); }

  // Defined in main_menu_draw.cpp.
  void cursor(float x, float y);

  // ---- PS1 pixel space: the menu overlay draws on a 512 x 448 display mapped onto the 1280 x 960 canvas (canvas X = 2.5 x, canvas
  // Y = y * 960 / 448); the Save / Load screen runs on the 640-wide mode (X = 2.0 x).
  float xscale = 2.5f;
  float PX(float x) const { return x * xscale; }
  static float PY(float y) { return y * (960.0f / 448.0f); }

  // Defined in main_menu_draw.cpp.
  static u32 grey(int ps1_level);
  void Frame(int frame, float x, float y, u32 colour = kWhite, float* out_w = nullptr, float* out_h = nullptr, bool large = false,
             float height = 0);
  void TP(float x, float y, const std::u32string& str, u32 colour = kText, float rel = 1);
  void TP(float x, float y, std::string_view str, u32 colour = kText, float rel = 1) { TP(x, y, utf32(str), colour, rel); }
  // Played from the discs: text from a PS1 text point (x, y), placed as the overlay's text routine places it.
  void PT(float x, float y, const std::u32string& str, u32 colour = kText);
  // Text width in PS1 px.
  float twp(const std::u32string& str, float rel = 1) { return tw(str, rel) / xscale; }

  // Defined in main_menu_draw.cpp.
  void Digits(float x, float y, const std::string& number, float advance, u32 colour = kText);
  void Count(float x, float y, int count, u32 colour = kText);
  // The element list's count field: the PS1's x 453 with the PS1 font; the HD digits reach further right, so they start 7 px left
  // and end midway between the row plate and the list frame.
  float element_count_x() const { return ps1_text() ? 453.0f : 446.0f; }
  u32 ps1_colour(u32 bgr, int a = 255) const;
  // Colours ps1_colour gave for a channel over 0x80 -> the part over 1.0, which disc-mode text adds in a second copy.
  mutable std::map<u32, u32> colour_boosts;
  void message(float x, float y);
  const Tex* portrait(int form);
  void build();

  const char* S6(const Str6& strings) const { return strings.by_lang[static_cast<int>(lang)]; }
  bool jp() const { return lang == import::Lang::Jp; }
  int lang_index() const { return std::clamp(static_cast<int>(lang), 0, 5); }

  // Defined in main_menu_draw.cpp.
  render::FaceId slot_face(int slot) const;
  void HS(u32 flags, float x, float y, const std::u32string& str, u32 colour = kText, float key_dx = 0, float key_dy = 0, bool right = false);
  // Per-language offset table entry relative to English.
  static float dl(const float (&table)[6], int lang_idx) { return table[lang_idx] - table[0]; }

  // Defined in main_menu_draw.cpp.
  std::string cm(std::string_view key);
  void background();

  // ---- menu text: labels = bn_70 (face_gn), numbers = kb_70, both placed by their INK box: x = left edge (or right edge with
  // `right`), y = cap top, in PS1 px. Same in both art modes.
  bool hd_ink() const { return face_gn != render::kNoFace && face_kb != render::kNoFace; }
  // Played from the PS1 discs (no spritefonts) every face is the disc's menu font, drawn at one font pixel per PS1 pixel and placed by
  // its own ink box (font::ps1_ink).
  bool ps1_text() const { return fonts.ps1(); }
  float ps1_scale() const { return xscale / render::TextBatch::kPs1PixelScale; }
  // The face draws the given disc menu font (the console font of the JP menus, the USA menu sheet).
  bool font_build(render::FaceId face, import::Ps1Font::Build build) const {
    const import::Ps1Font* font = text->ps1_font(face);
    return font && font->build() == build;
  }

  // Defined in main_menu_draw.cpp.
  bool glyphs_ok(const std::u32string& str) const;
  void HT(render::FaceId face, float x, float y, const std::u32string& str, u32 colour, float scale, bool right = false);
  void HL(float x, float y, const std::u32string& str, u32 colour = kText, float scale = 0.3125f, bool right = false);
  void HN(float right_x, float y, const std::string& number, u32 colour = kText, float scale = 0.275f);
  void Disc(float cx, float cy, float radius, u32 colour);
  // The element colour icon of a colour index (0..5) centred on canvas (cx, cy), `size` canvas units wide, while the symbols are on; `light`
  // dims it like the plate it sits on. Not drawn where it would cross the sprite clip.
  void symbol(int colour, float cx, float cy, float size, int light = 255);
  // The member card's innate colour mark centred on canvas (cx, cy): the colour disc, or with the symbols on the colour's icon.
  void innate_mark(float cx, float cy, int innate);
  void StarGlyph(float x, float y, float mul, float dy, u32 colour = kText);
  // Img() draws additively while set (the disc's semi-transparent compass meshes).
  bool img_add = false;
  // Played from the discs: frame `frame` of the menu sheet with its origin at PS1 (x, y), and a number as sheet digits right-aligned on the
  // units slot at x (big: frames 9..18, 12 px apart; small: frames 21..30, 8 px apart).
  void Sprite(int frame, float x, float y, u32 colour = kWhite);
  void SpriteNumber(int value, float x, float y, bool big, u32 colour = kWhite);
  void Seg(float x0, float y0, float x1, float y1, float thickness, u32 colour);
  void leader_raw(float start_x, float y, float bend_x, float end_x, u32 colour);
  void leader(int entry, float x_ink, float cap_y, u32 colour);

  // The dial needle (handle.png turned by `angle`, 4096 = 2 pi; menu/hand.h) centred on the pivot at PS1 (pivot_x, pivot_y).
  NeedleTexture needle_tex;

  // Defined in main_menu_draw.cpp.
  void Hand(float pivot_x, float pivot_y, int angle, float brightness = 1.0f);

  // Defined in main_menu_main.cpp.
  void clock_dial();

  // Defined in main_menu_save.cpp.
  void save_dial();

  // Defined in main_menu_main.cpp.
  float list_maxw(int list_id, int lang_idx);
  static float list_dx(int list_id, int lang_idx, int entry);
  void list_and_bar(int list_id, int sel, bool bar = true);

  // Defined in main_menu_draw.cpp.
  void bar_and_title(int title_index, bool bar = true);
  void screen_title(const std::u32string& title);
  std::string stars_logged;

  // Defined in main_menu_main.cpp.
  void mini_grid(int character, float x, float y);

  // Defined in main_menu_draw.cpp.
  std::u32string capt(std::string_view key, const char* fallback);
  // Caption colour (light grey-blue, like the sheet art).
  static constexpr u32 kCap = 0xFFD8D8E8u;

  // Defined in main_menu_equip.cpp.
  void CapL(u32 flags, float left_x, float y, std::string_view key, const char* fallback, float key_dx, float key_dy, float maxw);

  // Defined in main_menu_draw.cpp.
  void notch_caption(float frame_x, float frame_y, int kind);

  // Defined in main_menu_main.cpp.
  void card_hd(float card_x, float card_y, int character, bool stats, bool stamina, int group_id = 7);
  void card_body(float card_x, float card_y, const CardValues& values, bool stats, bool stamina, int group_id);
  void member_card(int character, float x, float y);
  void build_main();
  void build_roster();
  void roster_line(int character, float cap);
  void status_panel(int character, float panel_x, float panel_y);
  std::vector<std::u32string> profile_lines(int character);
  void build_status();
  void camera_legend();

  // Defined in main_menu_elements.cpp.
  void build_use();
  void element_row_tint(int id, float x, float y);
  Tex* plate_tex(int tile);
  void element_info(int id, float x, float y0, float y1, float pitch);
  std::string element_target(int id);
  int colour_index(int character, int id) const;
  void plate(int character, int id, float x, float y);
  void empty_box(float x, float y);
  void grid_minimap(int character, float px, float py, int sel_row, int hold_id);
  void build_grid();
  void grid_help(int character);
  std::string innate_caption(int character, int id);
  // `character` -1 = no innate-colour caption (the use list).
  void element_box(int character, int id, float x);

  // Defined in main_menu_draw.cpp.
  void tri(float x, float y, bool active);
  void scroll_arrow(float x, float y, bool up);
  // The description box (frame 0x36 at (253, 332), 236 x 88) of the equipment and Elements screens with the detail panel tweaks:
  // `rows` rows `pitch` apart from (x, y) at text size `rel`, wrapped at x 473; its arrows on the frame's right edge at the lists' arrow
  // x (485), 3 inside its top and bottom as theirs. With SmallText every box takes the small text, 5 rows 15 apart from y 340; without,
  // each keeps the game's own text and rows (element_info, rel 0.97: the Use list's line at y 342 and last description row at 398, the
  // Allocate screens' at 344 and 403.5, 4 rows between them; the equipment box rel 0.74, 16 apart from y 340 as its waa_spec rows, 5 rows).
  struct DescLayout {
    float y, pitch, rel;
    int rows;
  };
  static constexpr DescLayout kDescSmall{340, 15, 0.74f, 5}, kDescUseGame{342, 56.0f / 3, 0.97f, 4}, kDescAllocateGame{344, 59.5f / 3, 0.97f, 4},
                              kDescEquipGame{340, 16, 0.74f, 5};
  static constexpr float kDescRight = 473;
  static constexpr float kDescArrowX = 485, kDescArrowUpY = 335, kDescArrowDownY = 417;
  // `allocate`: the Allocate screens' box (else the Use list's).
  const DescLayout& element_layout(bool allocate) const { return desc.small_text ? kDescSmall : allocate ? kDescAllocateGame : kDescUseGame; }
  const DescLayout& equip_layout() const { return desc.small_text ? kDescSmall : kDescEquipGame; }
  // The Elements screens' box (el_text) holding `paragraphs`, each wrapped to the box (main_menu_elements.cpp).
  void paragraph_box(const std::vector<std::u32string>& paragraphs, float x, const DescLayout& layout);
  // Draws `box`'s shown lines from x in `layout` and its arrows.
  void desc_box(ScrollText& box, float x, const DescLayout& layout);
  void pointer(float x, float y, bool left);
  void btn(float x, float y, int slot_index, u32 colour = kWhite);
  void glyph_button(float x, float y, int button, u32 colour = kWhite, bool page_frames = false);
  // A pad glyph fills its cell; a key cap sits inside it (left / top inset and size as fractions of the cell).
  static constexpr float kKeyCapLeft = 0.1f, kKeyCapTop = 0.1f, kKeyCapW = 10.4f / 12.0f, kKeyCapH = 11.7f / 14.0f;
  void action_glyph(platform::Action action, float x, float y, float w, float h);
  void key_item_line(const std::string& description, float x, float y, float maxw);
  void portrait_strip(int character, float x, u32 col, float dy = 0.0f);
  float fit_rel(const std::u32string& str, float maxw, float rel);
  void TPfit(float x, float y, const std::u32string& str, float maxw, u32 colour = kText, float rel = 0.9f);

  // Defined in main_menu_equip.cpp.
  void header_block(int character, float x, float y, int hmode);
  void build_equip();
  void equip_description(int item);
  void build_keyitems();

  // Defined in main_menu_settings.cpp.
  void build_settings();
  void build_settings_disc();
  void skin_preview();
  void update_pad_page(const Nav& nav, const platform::Input& in);
  void build_pad_page();
  void pad_page_text(float x, float y, const std::u32string& str, u32 colour);

  // ---- save (states 0x10 / 0x12): slot grid frame 0x52 at (66,84), detail panel 0x54 at (84,230), message box 0x56
  // at (138,320). 2 rows x 8 boxes of 32x32 at (74 + 34 c, 98 + 34 r); slot 0 is the auto-save entry (shown, not selectable).
  // Per folder (1999 / 2021): character id -> hd/face/<set>/NN_name.png.
  std::map<std::string, std::map<int, std::string>> face_files;

  // Defined in main_menu_save.cpp.
  const Tex* face_tex(int character);
  void avatar(int character, float x, float y, float w, float h);
  std::pair<std::string, std::string> location_lines(u32 value);
  void HLfit(float x, float y, const std::u32string& str, float maxw, float sc);
  const Tex* slot_icon(int file);
  void build_save();

  bool pad_present = false;

  // ===================================================== grid presets (main_menu_presets.cpp)
  // [Game] GridPresets: the GRID chunk of `preset_store` (null = off); `preset_changed` runs after each write. `preset_missing` is the
  // report of the last load: (element id, copies short).
  save::Collection* preset_store = nullptr;
  std::function<void()> preset_changed;
  std::vector<std::pair<int, int>> preset_missing;
  // The presets as read when the slot window opened.
  save::GridPresets preset_cache;
  bool update_preset_prompt(const Nav& nav);
  bool run_preset(int character);
  std::u32string preset_summary_text(const save::GridPreset* preset);
  void build_preset_window();
  const char* preset_help(bool save_row);
  std::u32string preset_label(bool save_row);

  // ===================================================== the OpenCross row (main_menu_opencross.cpp)
  // The row's id in main_cur (the stock rows are 0..5); it is drawn in slot 5, Save/Load in slot 6.
  static constexpr int kOcRow = 6;
  // Bit (1 << OcPage) = the page is offered.
  u32 oc_pages_on = 0;
  const save::Collection* collection = nullptr;
  bool records_show_all = false;
  EnemyModelView* enemy_view = nullptr;
  SpellView* spell_view = nullptr;
  // The Bestiary page's numbers and places (the scan service's); null until the scan has finished.
  const data::BestiaryOrder* enemy_order = nullptr;
  // The row's groups, in list order: a group of one page opens that page. A group's label is its entry in the group list.
  enum class OcGroup { Chronicle, Extras, DialogueLog, Achievements };
  struct OcGroupDef {
    OcGroup group;
    Str6 label;
  };
  static const OcGroupDef kOcGroups[];
  // oc_cur: the cursor of the group list (an index into oc_groups()); oc_group: the group whose page list is shown (none: the group
  // list); oc_page_cur: that list's cursor (an index into oc_group_pages()); oc_shown: the page shown (a row of kOcPages); back_to_oc:
  // the back transition lands on the list the page was opened from.
  int oc_cur = 0;
  std::optional<OcGroup> oc_group;
  int oc_page_cur = 0;
  int oc_shown = 0;
  bool back_to_oc = false;
  bool oc_row() const { return oc_pages_on != 0; }
  // A page: what switches it on, its group, its Extras section (Extras pages only), its label in the page list, its screen title, its
  // screen functions, and whether the page list shows it (an unlisted page is opened from another page). The table holds the pages in
  // list order.
  struct OcPageDef {
    OcPage page;
    OcGroup group;
    int section;
    Str6 label, title;
    void (Impl::*enter)();
    void (Impl::*update)(const Nav&);
    void (Impl::*build)();
    bool listed = true;
  };
  static constexpr int kOcPageCount = 14;
  static const OcPageDef kOcPages[kOcPageCount];
  const OcPageDef& shown_def() const;
  bool page_on(const OcPageDef& def) const { return (oc_pages_on & (1u << static_cast<int>(def.page))) != 0; }
  // The main list's rows in screen order, and the slot of a row.
  std::vector<int> main_rows() const;
  int main_pos(int row) const;
  // The groups with a page on, in list order; a group's pages that are on (rows of kOcPages), in list order.
  std::vector<OcGroup> oc_groups() const;
  std::vector<int> oc_group_pages(OcGroup group) const;
  // The labels of the list shown (the groups, or the open group's pages), its cursor, and the main-list slot of its entry `index` (the
  // entries are centred on the seven slots).
  std::vector<std::u32string> oc_labels() const;
  int oc_list_cur() const { return oc_group ? oc_page_cur : oc_cur; }
  int oc_slot(int index) const;
  // OK on the OpenCross row: the group list, or with one group its page list, or with one page that page.
  void enter_oc();
  void open_oc_group(OcGroup group);
  // The label slots of the main list (PS1 px): ink left and cap top of English text with the HD faces.
  static float slot_x(int slot) { return 295.3f - 9.1f * static_cast<float>(slot); }
  static float slot_y(int slot) { return 303.4f + 15.95f * static_cast<float>(slot); }
  void update_oc_list(const Nav& nav);
  void oc_list();
  // The page shown: its entry, input and drawing (dispatched through the page table).
  void enter_page();
  void update_page(const Nav& nav);
  void build_page();
  void leave_page();

  // ---- Bestiary page: one entry per species (the monster records sharing a name), its variants inside, numbered in story order.
  struct Species {
    std::vector<int> records;
  };
  std::vector<Species> species;
  // en_order: species indices in the list's order (a species' number is its index + 1); en_cur / en_top: cursor and first visible row
  // (both in en_order); en_variant: the variant shown of the cursor's species; en_sort: 0 by number, 1 by name, 2 by area; en_panel: what
  // the lower panel shows (0 the loot, 1 the places, 2 the traits); en_built_from: the order the list was built from.
  std::vector<int> en_order;
  int en_cur = 0, en_top = 0, en_variant = 0, en_sort = 0, en_panel = 0;
  const data::BestiaryOrder* en_built_from = nullptr;
  static constexpr int kEnemyRows = 12;
  // The Bestiary list panel cut to its rows (frame 141 from y 32), so the loot panel fits under it.
  static constexpr float kEnemyListH = 258.0f;
  // Place names by story_areas() index in the language they were read in, with their world (with_world).
  std::map<int, std::u32string> place_names;
  import::Lang place_lang = import::Lang::En;
  // "Name (Home)" / "Name (Another)" in the text language; the name alone for World::None.
  std::u32string with_world(const std::u32string& name, data::World world);
  // The creature model of this frame's page (draw_view draws it when enemy_wanted).
  EnemyModelSlot enemy_slot;
  bool enemy_wanted = false;
  // The Elements page's spell of this frame (draw_view draws it when spell_wanted).
  SpellViewSlot spell_slot;
  bool spell_wanted = false;
  bool enemy_met(int monster) const;
  bool enemy_beaten(int monster) const;
  bool enemy_looted(int monster, int slot) const;
  bool species_met(const Species& entry) const;
  std::u32string enemy_name(int monster);
  std::u32string loot_name(u16 word);
  std::u32string place_name(int area);
  // The record's places in story order, each name once; empty before the scan has finished.
  std::vector<std::u32string> record_places(int monster);
  // The names of the statuses the record's weakness masks double (the named statuses only), in bit order.
  std::vector<std::u32string> status_weaknesses(int monster);
  // 0: the Dopplegang pool cannot hold the record; 1: it can; 2: the current save's pool holds it.
  int dopple_state(int monster) const;
  void enter_enemies();
  void sort_enemies();
  void show_species(int index);
  void update_enemies(const Nav& nav);
  void build_enemies();

  // ---- Characters, Elements, Key items and Treasure pages (main_menu_records.cpp). records_info: the scan's knowledge, null while the
  // scan runs; records_hints: the Hints setting (0 off, 1 hints, 2 full). rc_ids: the page's entries in list order (character, element,
  // key item ids; area indices); rc_cur / rc_top: cursor and first visible row; rc_part: the page of the Treasure page's right list;
  // rc_rows: the list's rows (17, or the Bestiary's 12 on a page with its panel under the list).
  const RecordsInfo* records_info = nullptr;
  int records_hints = 0;
  std::vector<int> rc_ids;
  int rc_cur = 0, rc_top = 0, rc_part = 0, rc_rows = 17;
  static constexpr int kTreasureRows = 13;
  // One row of a page's list: its number, the name or "???", the dim colour unless seen, a colour symbol (-1 none) and a tag.
  struct RecordRow {
    int number = 0;
    std::u32string name;
    bool seen = false;
    int icon = -1;
    std::u32string tag;
    u32 tag_colour = kSel;
  };
  void update_records(const Nav& nav);
  void record_list(const std::vector<RecordRow>& rows, const std::u32string& count_line);
  void records_wait(float x, float y);
  void panel_line(int line, const std::u32string& label, const std::u32string& value, u32 colour = kText, float x = 246, float y = 318);
  // The height of the description panel (frame 0x3E).
  float lower_panel_h();
  std::u32string area_list(const std::vector<std::string>& areas);
  std::u32string story_caption(int story);
  bool character_seen(int character) const;
  void enter_characters();
  void build_characters();
  int element_held(int id) const;
  bool element_seen(int id) const;
  void enter_elements();
  void build_elements();
  bool key_item_seen(int id) const;
  void enter_key_items();
  void build_key_items();
  void enter_treasure();
  void update_treasure(const Nav& nav);
  int treasure_rows(int area) const;
  std::u32string give_name(int id);
  void build_treasure();

  // ---- DialogueLog page: the dialogue log window (DialogueLogView), drawn by MainMenu::draw over the menu's picture.
  DialogueLogView* log_view = nullptr;
  void enter_dialogue_log();
  void update_dialogue_log(const Nav& nav);
  void build_dialogue_log();

  // ---- Achievements page (main_menu_achievements.cpp): OpenCross's own achievements, filtered by category, in the record pages' list
  // (rc_ids: the rows the filter shows, indices into achievements->rows; rc_cur / rc_top). ach_filter: the filter (0 all, else a category
  // + 1); ach_spoilers: the Options page's Show spoilers (this session only).
  const AchievementList* achievements = nullptr;
  bool achievements_on = false, hide_achievement_notices = false, ach_spoilers = false;
  int ach_filter = 0;
  void enter_achievements();
  void update_achievements(const Nav& nav);
  void build_achievements();
  void filter_achievement_list();
  // The kOcPages row of the Achievements page or of its Options page.
  static int achievement_page_row(bool options);

  // ---- Options pages (main_menu_options.cpp): the Chronicle's settings and Reset, the Extras' and the Achievements' settings, laid out
  // and driven as the Customize screen. oc_options_changed / oc_reset: the host's hooks (MainMenu::set_oc_options_host); opt_cur: the cursor row; opt_ask:
  // the Reset question is up, opt_yes: its cursor is on Yes.
  std::function<void(const MainMenu::OcOptions&)> oc_options_changed;
  std::function<void()> oc_reset;
  int opt_cur = 0;
  bool opt_ask = false, opt_yes = false;
  void enter_options();
  void update_options(const Nav& nav);
  void build_options();

  // ---- Extras pages (main_menu_extras.cpp): Jukebox, Theatre, Portraits and Models, one section each.
  enum class ExtrasSection { Jukebox, Theatre, Portraits, Models };
  static constexpr int kExtrasSections = 4;
  const ExtrasCatalog* extras_catalog = nullptr;
  ExtrasHost* extras_host = nullptr;
  bool extras_unlock_all = false;
  ExtrasSection ex_section = ExtrasSection::Jukebox;
  // The list cursor and first visible row of each list section; the gallery's cursor (an index into ex_faces) and art set.
  std::array<int, kExtrasSections> ex_cur{}, ex_top{};
  std::vector<GalleryFace> ex_faces;
  bool ex_faces_1999 = false;
  // The gallery's cursor face is shown enlarged over the page.
  bool ex_preview = false;
  // Jukebox: the song playing (-1 none), its source, shuffle (else each song loops), the ticks it has played and the shuffle state.
  int jb_song = -1;
  bool jb_remastered = true, jb_shuffle = false;
  int jb_ticks = 0;
  u32 jb_random = 0x2545F491u;
  // Model viewer: the clip (the menu model's poses 0..2 and the hurt pose 3), the camera turning by itself or by Left / Right.
  int mv_pose = 0;
  bool mv_auto = true;
  MenuCamera mv_cam, mv_cam_prev;
  int mv_frames = 0;
  u32 mv_session = 0;
  // `frames` at the page's last update: the ticks since then drive the jukebox clock and the model.
  int ex_frames = 0;
  // The character model of this frame's page (draw_view draws it when model_wanted).
  MenuModelSlot mv_slot;
  bool song_unlocked(int song) const;
  bool movie_unlocked(int key) const;
  bool face_unlocked(const GalleryFace& face) const;
  bool character_unlocked(int character) const;
  int extras_count() const;
  void enter_extras();
  void update_extras(const Nav& nav);
  void step_jukebox(int ticks);
  void play_jukebox(int song);
  void stop_jukebox();
  void build_jukebox();
  void build_theatre();
  void update_portrait_preview(const Nav& nav);
  void build_portraits();
  void build_portrait_preview();
  void build_models();
  void extras_list(int count, const std::function<void(int row, float cap)>& line);
  void extras_panel(const std::array<std::u32string, 4>& labels, const std::array<std::u32string, 4>& values);
  void extras_hints(int first_button, const std::u32string& first_hint, int second_button, const std::u32string& second_hint);
  void portrait_caption(const std::string& place);

  // ===================================================== draw
  // [Video] Ps1ResUi (any art mode): the whole screen into a target of menutest's display size
  // (512 x 448; Save / Load, and Settings with RDE's data, on the 640 x 448 mode), scaled up nearest.
  // lowres_on() = that pass; ps1_screen() = the PS1 disc textures, classic art only (HD keeps its own art, point-sampled).
  // Widescreen: the canvas grows by canvas_s = 4 * screen_extra() canvas units per side; the target grows with it
  // (512 + 3.2 e / 640 + 4 e texels wide) and is shown in the window rectangle of the widened 240-row frame.
  bool lowres_on() const { return ps1_menus(); }
  bool ps1_screen() const { return mode == ArtMode::Original && ps1_menus(); }

  // The window side of the pass when its 3D model is drawn at window resolution (ps1_menu_models() off): draw_view ends the pass before
  // the model, draws the model into `frame` with the pass's canvas mapped onto `rect`, and starts the pass again for the rest.
  struct PassWindow {
    const render::Frame* frame = nullptr;
    float vw = 0, vh = 0;
    Ps1Display display{};
    render::Letterbox::Rect rect{};
  };

  // Defined in main_menu_draw.cpp.
  void draw(const render::Frame& frame, float vw, float vh, bool resume);
  void draw_view(const render::Frame& frame, float vw, float vh, bool resume, bool in_pass = false, const PassWindow* window = nullptr);
};

}  // namespace oc::ui
