// Checks for the title / name entry / flow logic: name encoding round trip (game font <-> Unicode, save record), name rules,
// the keyboard pages, the NameEntry cursor / buffer / validation, the name entry's canvas fit and the FlowMachine state transitions.
#include <algorithm>
#include <cmath>
#include <cstdio>
#include <map>
#include <utility>
#include <vector>

#include "game/disc_index.h"
#include "game/game_flow.h"
#include "game/game_session.h"
#include "data/tables.h"
#include "game/mod_rooms.h"
#include "game/party_editor.h"
#include "ui/menu/game_state.h"
#include "ui/title/title_screen.h"

using namespace oc;

namespace {
int failures = 0;
#define CHECK(x)                                              \
  do {                                                        \
    if (!(x)) {                                               \
      std::printf("FAIL %s:%d %s\n", __FILE__, __LINE__, #x); \
      ++failures;                                             \
    }                                                         \
  } while (0)

const import::JpGlyphs& glyphs() {
  static const import::JpGlyphs glyph_set;
  return glyph_set;
}

void test_codec() {
  ui::GameFontCodec codec(glyphs());
  // Serge in the game font: F827 F842 F84E F868.
  const std::vector<u8> serge = codec.encode(U"セルジュ");
  CHECK((serge == std::vector<u8>{0xF8, 0x27, 0xF8, 0x42, 0xF8, 0x4E, 0xF8, 0x68}));
  CHECK(codec.decode(serge) == U"セルジュ");
  // Latin names use the single-byte ASCII part of the font.
  const auto rec = codec.pack_record(U"Serge");
  CHECK(codec.unpack_record(rec) == U"Serge");
  CHECK(rec[5] == 0 && rec[15] == 0);
  // 6 symbols at most.
  CHECK(codec.pack_record(U"Abcdefghij")[6] == 0);
  CHECK(codec.unpack_record(codec.pack_record(U"Abcdefghij")) == U"Abcdef");
  CHECK(!codec.can_encode(U'é') || codec.unpack_record(codec.pack_record(U"é")) == U"é");
  // Unencodable characters are skipped, not fatal.
  CHECK(codec.unpack_record(codec.pack_record(U"Zoé")).size() >= 2);
  // Mixed kana + digits survive a round trip through the 16-byte record.
  CHECK(codec.unpack_record(codec.pack_record(U"キッド")) == U"キッド");
  CHECK(codec.unpack_record(codec.pack_record(U"ひらがな12")) == U"ひらがな12");
}

void test_rules() {
  CHECK(ui::is_reserved_name(U"Chrono") && ui::is_reserved_name(U"CRONO") && ui::is_reserved_name(U"クロノ") &&
        ui::is_reserved_name(U"くろの"));
  CHECK(!ui::is_reserved_name(U"Chronos"));
  CHECK(ui::validate_name(U"   ").empty());
  CHECK(ui::validate_name(U"Serge  ") == U"Serge");
  CHECK(ui::validate_name(U"ひろ　　") == U"ひろ");
  CHECK(ui::validate_name(U"chrono ").empty());
  CHECK(ui::max_name_length(0, import::Lang::En, true) == 12);
  CHECK(ui::max_name_length(0, import::Lang::En, false) == 6);
  CHECK(ui::max_name_length(5, import::Lang::En, false) == 4);
  CHECK(ui::max_name_length(0, import::Lang::Jp, true) == 6);
}

void test_pages() {
  const auto& rows = ui::latin_rows();
  CHECK(rows.size() == 10);
  for (auto row : rows) CHECK(row.size() == 14);
  // The RDE grid: row 5 ends "Ü #", row 7 "ü ß".
  CHECK(rows[5][12] == U'#' && rows[7][12] == U'ß');
  const ui::Ps1Grid kata = ui::ps1_page(ui::Ps1Page::Katakana, glyphs());
  const ui::Ps1Grid hira = ui::ps1_page(ui::Ps1Page::Hiragana, glyphs());
  const ui::Ps1Grid alnum = ui::ps1_page(ui::Ps1Page::Alnum, glyphs());
  CHECK(kata[0][0] == U'ア' && kata[0][4] == U'オ' && kata[1][0] == U'カ');
  CHECK(hira[0][0] == U'あ' && hira[0][4] == U'お' && hira[9][4] == U'ん');
  // The row reads ya _ yu _ yo.
  CHECK(kata[7][1] == 0 && kata[7][2] != 0);
  // The right block's last kana row: small tsu, ya, yu, yo and vu.
  CHECK(kata[6][5] == U'ッ' && kata[6][9] == U'ヴ');
  CHECK(alnum[0][0] == U'Ａ' && alnum[0][5] == U'Ｆ' && alnum[2][5] == U'Ｚ' && alnum[3][0] == U'ａ' && alnum[6][9] == U'９');
}

ui::NameEntry::Setup latin_setup() {
  ui::NameEntry::Setup setup;
  setup.char_id = 0;
  setup.lang = import::Lang::En;
  setup.mode = ui::ArtMode::Hd;
  setup.default_name = U"Serge";
  setup.glyphs = &glyphs();
  return setup;
}

void test_name_entry() {
  ui::NameEntry entry;
  entry.begin(latin_setup());
  CHECK(entry.max_len() == 12 && entry.buffer().size() == 12 && entry.buffer().substr(0, 5) == U"Serge" && entry.buffer()[5] == U' ');
  CHECK(entry.rows() == 10 && entry.cols() == 14 && entry.cell(0, 0) == U'A' && entry.cell(1, 12) == 0);
  // It opens on the button column, on Change Name; Left / Right do nothing there.
  CHECK(entry.in_buttons() && entry.buttons().size() == 3 && entry.button() == ui::NameEntry::Button::Alnum);
  entry.press(ui::NameKey::Left);
  entry.press(ui::NameKey::Right);
  CHECK(entry.in_buttons() && entry.button() == ui::NameEntry::Button::Alnum);
  // "Change Name" goes into the grid, on cell (0, 0) the first time.
  entry.press(ui::NameKey::Confirm);
  CHECK(!entry.in_buttons() && entry.col() == 0);
  // Insert: A at slot 0, cursor advances.
  entry.press(ui::NameKey::Confirm);
  CHECK(entry.buffer()[0] == U'A' && entry.cursor_pos() == 1);
  // Left at column 0 leaves the grid for the button column, on the button it left.
  entry.press(ui::NameKey::Left);
  CHECK(entry.in_buttons() && entry.button() == ui::NameEntry::Button::Alnum);
  // Up wraps to Default; Down wraps back to Change Name.
  entry.press(ui::NameKey::Up);
  CHECK(entry.button() == ui::NameEntry::Button::Default);
  entry.press(ui::NameKey::Down);
  CHECK(entry.button() == ui::NameEntry::Button::Alnum);
  entry.press(ui::NameKey::Down);
  CHECK(entry.button() == ui::NameEntry::Button::Confirm);
  entry.press(ui::NameKey::Down);
  CHECK(entry.button() == ui::NameEntry::Button::Default);
  // Default restores the name and the cursor.
  entry.press(ui::NameKey::Confirm);
  CHECK(entry.buffer().substr(0, 5) == U"Serge" && entry.cursor_pos() == 0);
  // Backspace on Change Name blanks the cell; only OK on Confirm accepts the name.
  { ui::NameEntry back_entry; back_entry.begin(latin_setup()); back_entry.press(ui::NameKey::Backspace); CHECK(back_entry.buffer()[0] == U' '); }
  {
    ui::NameEntry ok_entry;
    ok_entry.begin(latin_setup());
    ok_entry.press(ui::NameKey::Down);
    CHECK(!ok_entry.done() && ok_entry.button() == ui::NameEntry::Button::Confirm);
    ok_entry.press(ui::NameKey::Confirm);
    CHECK(ok_entry.done() && ok_entry.result() == U"Serge");
  }
  // Right at the last column leaves the grid; Change Name returns to the cell it left.
  entry.press(ui::NameKey::Down);
  entry.press(ui::NameKey::Confirm);
  for (int i = 0; i < 14; ++i) entry.press(ui::NameKey::Right);
  CHECK(entry.in_buttons());
  entry.press(ui::NameKey::Confirm);
  CHECK(!entry.in_buttons() && entry.col() == 13);
  // Fill every slot: the cursor stays on the last slot and overwrites it.
  entry.press(ui::NameKey::PosRight);
  for (int i = 0; i < 20; ++i) entry.press(ui::NameKey::Confirm);
  CHECK(entry.cursor_pos() == 11 && entry.buffer()[11] == U'N');
  // Backspace blanks the slot and steps back.
  entry.press(ui::NameKey::Backspace);
  CHECK(entry.buffer()[11] == U' ' && entry.cursor_pos() == 10);
  // Reserved name is rejected.
  entry.begin(latin_setup());
  for (int i = 0; i < 12; ++i) entry.press(ui::NameKey::Backspace);
  entry.press(ui::NameKey::PosLeft);
  CHECK(entry.cursor_pos() == 0);
  const char32_t chrono[] = U"Chrono";
  (void)chrono;
  ui::NameEntry reserved_entry;
  auto reserved_setup = latin_setup();
  reserved_setup.default_name = U"Chrono";
  reserved_entry.begin(reserved_setup);
  // From Change Name down to Confirm.
  reserved_entry.press(ui::NameKey::Down);
  reserved_entry.press(ui::NameKey::Confirm);
  CHECK(!reserved_entry.done() && reserved_entry.reject_flash() > 0);
  // Accepting a normal name returns it trimmed.
  ui::NameEntry ok;
  ok.begin(latin_setup());
  ok.press(ui::NameKey::Down);
  // Backspace does nothing on Confirm or Default, and works on Change Name.
  ok.press(ui::NameKey::Backspace);
  CHECK(ok.buffer().substr(0, 5) == U"Serge");
  ok.press(ui::NameKey::Confirm);
  CHECK(ok.done() && ok.result() == U"Serge");
  // A rename opens on the custom name, and Default restores it rather than the language's name.
  ui::NameEntry renamed;
  auto renamed_setup = latin_setup();
  renamed_setup.initial = U"Bob";
  renamed.begin(renamed_setup);
  CHECK(renamed.buffer().substr(0, 4) == U"Bob ");
  renamed.press(ui::NameKey::Confirm);
  renamed.press(ui::NameKey::Left);
  renamed.press(ui::NameKey::Down);
  renamed.press(ui::NameKey::Down);
  CHECK(renamed.button() == ui::NameEntry::Button::Default);
  renamed.press(ui::NameKey::Confirm);
  CHECK(renamed.buffer().substr(0, 4) == U"Bob " && !renamed.done());

  // Original art = the same RDE keyboard (no graphics-mode test): 12 characters, Latin grid.
  auto original_setup = latin_setup();
  original_setup.mode = ui::ArtMode::Original;
  ui::NameEntry original_entry;
  original_entry.begin(original_setup);
  CHECK(original_entry.max_len() == 12 && original_entry.in_buttons() && original_entry.buttons().size() == 3 && original_entry.cols() == 14);
  // JP: the kana pages (katakana / hiragana / alphanumeric), 6 characters, Viper 4.
  auto pj = latin_setup();
  pj.lang = import::Lang::Jp;
  original_entry.begin(pj);
  CHECK(original_entry.max_len() == 6 && original_entry.in_buttons() && original_entry.buttons().size() == 5 && original_entry.cols() == 10);
  // The Hiragana tab: the page follows the focus.
  original_entry.press(ui::NameKey::Down);
  CHECK(original_entry.button() == ui::NameEntry::Button::Hiragana && original_entry.page() == 1);
  original_entry.press(ui::NameKey::Confirm);
  CHECK(!original_entry.in_buttons() && original_entry.cell(0, 0) == U'あ');
  pj.char_id = 5;
  original_entry.begin(pj);
  CHECK(original_entry.max_len() == 4);
  auto jp = latin_setup();
  jp.lang = import::Lang::Jp;
  jp.default_name = U"セルジュ";
  ui::NameEntry jp_entry;
  jp_entry.begin(jp);
  CHECK(jp_entry.max_len() == 6 && jp_entry.button() == ui::NameEntry::Button::Katakana && jp_entry.buffer() == U"セルジュ　　");
}

// The USA disc's name entry: the overlay's grid strips and prompt (a synthetic file of the USA build's size and layout), one 10 x 10
// page, blank rows that type a space, 6 characters.
void test_usa_disc_entry() {
  std::vector<u8> prg(15512, 0);
  auto strip = [&](size_t at, const char* chars) {
    for (size_t i = 0; i < 5; ++i) {
      const char ch = chars[i];
      const u16 code = ch == ' ' ? 0x8140 : ch >= 'a' ? 0x8281 + (ch - 'a') : ch >= 'A' ? 0x8260 + (ch - 'A') : 0x824F + (ch - '0');
      prg[at + 2 * i] = static_cast<u8>(code >> 8), prg[at + 2 * i + 1] = static_cast<u8>(code);
    }
  };
  const char* left[7] = {"ABCDE", "KLMNO", "UVWXY", "abcde", "klmno", "uvwxy", "01234"};
  const char* right[7] = {"FGHIJ", "PQRST", "Z    ", "fghij", "pqrst", "z    ", "56789"};
  for (size_t row = 0; row < 7; ++row) strip(0x367C + 12 * row, left[row]), strip(0x36DC + 12 * row, right[row]);
  const char prompt[] = "Please select a name...";
  std::copy(std::begin(prompt), std::end(prompt), prg.begin() + 0x3760);
  prg[0x3A28] = 6;
  const u8 crono[] = {0x34, 0x5D, 0x5A, 0x59, 0x5A}, chrono[] = {0x34, 0x53, 0x5D, 0x5A, 0x59, 0x5A};
  std::copy(std::begin(crono), std::end(crono), prg.begin() + 0x3750);
  std::copy(std::begin(chrono), std::end(chrono), prg.begin() + 0x3758);
  const auto text = import::parse_name_menu(prg);
  CHECK(text && text->grid.size() == 10 && text->max_length == 6 && text->prompt == U"Please select a name...");
  // The USA rule: a name beginning with Crono or Chrono is refused, case-sensitive; RDE's rule is unchanged.
  if (text) {
    CHECK(text->reserved_prefix && text->reserved.size() == 2 && text->reserved[0] == U"Crono" && text->reserved[1] == U"Chrono");
    CHECK(ui::validate_name(U"Crono ", text.get()).empty() && ui::validate_name(U"Chronos", text.get()).empty());
    CHECK(ui::validate_name(U"chrono", text.get()) == U"chrono" && ui::validate_name(U"CRONO", text.get()) == U"CRONO");
    CHECK(ui::validate_name(U" Crono", text.get()) == U" Crono" && ui::validate_name(U"   ", text.get()).empty());
    CHECK(ui::validate_name(U"chrono").empty() && ui::validate_name(U"Chronos") == U"Chronos");
  }
  // The JP disc rule: クロノ as the whole name only.
  import::NameMenuText jp_text;
  jp_text.reserved = {U"クロノ"};
  CHECK(ui::validate_name(U"クロノ　", &jp_text).empty() && ui::validate_name(U"くろの", &jp_text) == U"くろの");
  CHECK(ui::validate_name(U"クロノス", &jp_text) == U"クロノス" && ui::validate_name(U"Chrono", &jp_text) == U"Chrono");
  CHECK(!import::parse_name_menu(std::vector<u8>(100, 0)));
  if (!text) return;
  CHECK(text->grid[0][0] == U'A' && text->grid[0][9] == U'J' && text->grid[2][6] == 0 && text->grid[6][9] == U'9' && text->grid[9][9] == 0);

  ui::NameEntry entry;
  auto setup = latin_setup();
  setup.disc = text;
  entry.begin(setup);
  CHECK(entry.max_len() == 6 && entry.rows() == 10 && entry.cols() == 10 && entry.buttons().size() == 3);
  CHECK(entry.in_buttons() && entry.button() == ui::NameEntry::Button::Alnum && entry.buffer() == U"Serge ");
  // Into the grid; down to the blank rows: no wrap, a blank cell types a space, past the last row back to the buttons.
  entry.press(ui::NameKey::Confirm);
  for (int i = 0; i < 9; ++i) entry.press(ui::NameKey::Down);
  CHECK(!entry.in_buttons() && entry.row() == 9 && entry.cell(9, 0) == 0);
  entry.press(ui::NameKey::Confirm);
  CHECK(entry.buffer()[0] == U' ' && entry.cursor_pos() == 1);
  entry.press(ui::NameKey::Down);
  CHECK(entry.in_buttons() && entry.row() == 9);
  // The digits row; then Confirm accepts the typed name.
  entry.press(ui::NameKey::Confirm);
  for (int i = 0; i < 3; ++i) entry.press(ui::NameKey::Up);
  entry.press(ui::NameKey::Confirm);
  CHECK(entry.buffer().substr(0, 2) == U" 0");
  entry.press(ui::NameKey::Left);
  entry.press(ui::NameKey::Down);
  entry.press(ui::NameKey::Confirm);
  CHECK(entry.done() && entry.result() == U" 0rge");
}

void test_flow() {
  ui::GameFontCodec codec(glyphs());
  game::FlowMachine flow;
  flow.set_tables(nullptr, &codec);
  CHECK(flow.state() == game::FlowState::Title);
  // Continue needs a save.
  flow.on_title(ui::TitleChoice::Continue);
  CHECK(flow.state() == game::FlowState::Title);
  CHECK(flow.on_title(ui::TitleChoice::Settings).open_settings);
  CHECK(flow.on_title(ui::TitleChoice::Quit).quit);

  // New game: Title -> NameEntry -> Opening (opn_a01i, param 0) -> Field.
  flow.on_title(ui::TitleChoice::NewGame);
  CHECK(flow.state() == game::FlowState::NameEntry);
  CHECK(flow.on_name(U"  ").load_room == false && flow.state() == game::FlowState::NameEntry);
  const game::FlowAction action = flow.on_name(U"Serge");
  // a02koryu plays first, the room load follows it.
  CHECK(action.movie_row == game::kNewGameMovieRow && action.load_room);
  CHECK(action.load_room && action.room == "opn_a01i" && action.param == 0 && action.state_changed && action.stop_music);
  CHECK(std::string(import::room_name_for_id(game::kNewGameRoomId)) == game::kNewGameRoom);
  CHECK(flow.state() == game::FlowState::Opening);
  const ui::GameState& gs = flow.game_state();
  // The title script adds Serge, Kid and a random member.
  CHECK(gs.party().size() == 3 && gs.party()[0] == 0 && gs.party()[1] == 1);
  CHECK(gs.roster().size() == 3 && gs.roster()[0] == 0 && gs.roster()[1] == 1);
  CHECK(game::FlowMachine::new_game_slot(nullptr, nullptr, U"Zed", 5).party() == game::FlowMachine::new_game_slot(nullptr, nullptr, U"Zed", 5).party());
  // Gold 100 (the boot / dream state, game/new_game.h).
  CHECK(gs.gold() == 100 && gs.slot.location() == 22);
  CHECK(gs.slot.dream_records && gs.slot.stars_total() == 20 && gs.slot.head[0x59F] == 0xFF && gs.slot.var(0x3D2) == 0x3F);
  // The Time Shifter is owned; the vibration page was not chosen.
  CHECK(gs.has_key_item(62) && !gs.option(ui::opt::kVibration));
  CHECK(codec.unpack_record(gs.slot.chars[0].name) == U"Serge");
  CHECK(flow.custom_names().at(0) == U"Serge");
  flow.on_field("opn_a01i");
  CHECK(flow.state() == game::FlowState::Opening);
  flow.on_field("alu_a01f");
  CHECK(flow.state() == game::FlowState::Field);

  // Continue: Title -> SlotSelect -> Field at the saved room; cancel returns to the title.
  game::FlowMachine continued;
  continued.set_tables(nullptr, &codec);
  continued.set_save_available(true);
  continued.on_title(ui::TitleChoice::Continue);
  CHECK(continued.state() == game::FlowState::SlotSelect);
  continued.on_slot_cancel();
  CHECK(continued.state() == game::FlowState::Title);
  continued.on_title(ui::TitleChoice::Continue);
  ui::SlotEntry slot_entry;
  slot_entry.slot = 3;
  slot_entry.block = 4;
  slot_entry.data = game::FlowMachine::new_game_slot(nullptr, &codec, U"Zed");
  // Room 252 = wld_a01.
  slot_entry.data.head[save::head::kLocation] = 0xFC;
  slot_entry.data.head[save::head::kLocation + 1] = 0;
  // The saved position is ignored: the entrance (variable 0x3A) alone places the party.
  slot_entry.data.head[0x188 + 0x12] = 0x34, slot_entry.data.head[0x188 + 0x13] = 0x12;
  slot_entry.data.head[0x188 + 0x3A] = 2;
  slot_entry.data.set_gold(1234);
  const game::FlowAction load_action = continued.on_slot(slot_entry);
  CHECK(load_action.load_room && load_action.room == "wld_a01" && load_action.state_changed && load_action.param == 2);
  CHECK(continued.state() == game::FlowState::Field && continued.game_state().gold() == 1234);
  CHECK(continued.custom_names().at(0) == U"Zed");

  // No name record stays empty: RDE's name entry refuses every name over an empty record. A new game, a rename with nothing the font
  // can show and a load all leave the default record.
  game::FlowMachine::NameRecords defaults(save::kNumChars);
  for (auto& record : defaults) record = codec.pack_record(U"Kid");
  game::FlowMachine named;
  named.set_tables(nullptr, &codec);
  named.set_default_records(defaults);
  named.new_game(U"Zed");
  CHECK(codec.unpack_record(named.game_state().slot.chars[0].name) == U"Zed");
  CHECK(named.game_state().slot.chars[27].name == defaults[27]);
  named.set_custom_name(27, U"\u0416");
  CHECK(named.game_state().slot.chars[27].name == defaults[27]);
  ui::SlotEntry unnamed = slot_entry;
  unnamed.data.chars[27].name = {};
  named.on_load(unnamed);
  CHECK(named.game_state().slot.chars[27].name == defaults[27]);
  // Confirming the language's name drops the custom name and puts the default record back; a default record names nobody.
  named.set_custom_name(27, U"Bob");
  CHECK(named.custom_names().at(27) == U"Bob" && codec.unpack_record(named.game_state().slot.chars[27].name) == U"Bob");
  named.clear_custom_name(27);
  CHECK(!named.custom_names().contains(27) && named.game_state().slot.chars[27].name == defaults[27]);
  CHECK(named.saved_custom_name(named.game_state().slot, {}, 27).empty());

  // The save lists name a character as the load would: its ext_save.dat name, then its record, else nothing typed.
  const std::map<int, std::u32string> typed = {{0, U"Typed"}};
  CHECK(named.saved_custom_name(slot_entry.data, typed, 0) == U"Typed");
  CHECK(named.saved_custom_name(slot_entry.data, {}, 0) == U"Zed");
  CHECK(named.saved_custom_name(unnamed.data, {}, 27).empty());

  // In-game menu Save/Load > Load: from the Field state, same restore as Continue.
  ui::SlotEntry e2 = slot_entry;
  e2.slot = 5;
  e2.data.set_gold(777);
  const game::FlowAction l2 = continued.on_load(e2);
  CHECK(l2.load_room && l2.room == "wld_a01" && l2.state_changed && continued.state() == game::FlowState::Field && continued.game_state().gold() == 777);
  // RDE's load hook: every loaded game owns the Time Shifter (key item 62).
  CHECK((continued.game_state().slot.key_items() >> 61) & 1);
  // A location id without a known room is still handed to the host as a room load (it resolves the id or returns to the title).
  ui::SlotEntry unknown = slot_entry;
  unknown.data.head[save::head::kLocation] = 0xFF;
  unknown.data.head[save::head::kLocation + 1] = 0xFF;
  const game::FlowAction l3 = continued.on_load(unknown);
  CHECK(l3.load_room && l3.room.empty() && l3.room_id == 0xFFFF);
  // Pip's battle growth column follows his form; the grid layout stays record 43's.
  {
    data::GameTables tb;
    data::CharSet cs;
    for (int i = 0; i < data::kNumChars; ++i) cs.rec[static_cast<size_t>(i)].raw[3] = static_cast<u8>(i >= 43 && i <= 48 ? 3 + (i >= 46 ? i - 45 : 0) : 0);
    tb.char_sets.emplace("char", cs);
    tb.growth.assign(100, std::array<u8, 8>{0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF});
    ui::MenuRules mr;
    mr.tables = &tb;
    ui::GameState pg(save::SaveSlot{}, &mr);
    pg.slot.chars[43].model_id = 0x2F;
    pg.slot.chars[43].max_hp = 100;
    CHECK(game::party_member_from_state(tb, pg, 43).growth_col == 5);
    pg.slot.chars[43].model_id = 0x2B;
    CHECK(game::party_member_from_state(tb, pg, 43).growth_col == 3);
    // A card slot without a valid ext_save.dat pair: at 99 stars an evolved Pip takes his form's Lv 99 record on load (RDE: 0x2C at 500 HP,
    // ATK 7 -> 780 HP, ATK 84); a valid pair, a base Pip or fewer stars load as saved.
    tb.char_sets.at("char").lv99[0x2C] = {780, 84, 80, 90, 25, 44, 36};
    game::FlowMachine syncing;
    syncing.set_tables(&tb, &codec);
    ui::SlotEntry pip_slot = slot_entry;
    pip_slot.data.head[save::head::kStarsTotal] = 99;
    save::SaveChar& saved_pip = pip_slot.data.chars[43];
    saved_pip.model_id = 0x2C, saved_pip.max_hp = saved_pip.cur_hp = saved_pip.hp_extra = 500, saved_pip.atk = 7;
    syncing.on_load(pip_slot);
    CHECK(syncing.game_state().slot.chars[43].max_hp == 500);
    syncing.set_ext_form_sync(true);
    syncing.on_load(pip_slot);
    CHECK(syncing.game_state().slot.chars[43].max_hp == 780 && syncing.game_state().slot.chars[43].cur_hp == 780 && syncing.game_state().slot.chars[43].atk == 84);
    saved_pip.model_id = 0x2B;
    syncing.set_ext_form_sync(true);
    syncing.on_load(pip_slot);
    CHECK(syncing.game_state().slot.chars[43].max_hp == 500);
    saved_pip.model_id = 0x2C;
    pip_slot.data.head[save::head::kStarsTotal] = 98;
    syncing.set_ext_form_sync(true);
    syncing.on_load(pip_slot);
    CHECK(syncing.game_state().slot.chars[43].max_hp == 500);
    // Serge in Lynx's body: the battle name is Lynx's in the game's language, the Dopple list keeps the typed name; another character in the
    // same body keeps its own name.
    import::LangTables lang_tables;
    lang_tables.set_table("sysmes", "key\ten\tfr\n0x010000\tSerge\tSerge-fr\n0x010001\tKid\tKid-fr\n0x010031\tLynx\tLynx-fr\n");
    const std::map<int, std::u32string> hero_name{{0, U"Hero"}};
    const data::CharNames names{&hero_name, &lang_tables, import::Lang::Fr};
    pg.slot.chars[0].max_hp = pg.slot.chars[1].max_hp = 100;
    pg.slot.chars[0].model_id = pg.slot.chars[1].model_id = 0x31;
    const battle::PartyMember lynx = game::party_member_from_state(tb, pg, 0, &names);
    CHECK(lynx.name == "Lynx-fr" && lynx.own_name == "Hero");
    const battle::PartyMember kid = game::party_member_from_state(tb, pg, 1, &names);
    CHECK(kid.name == "Kid-fr" && kid.own_name == "Kid-fr");
    pg.slot.chars[0].model_id = 0;
    CHECK(game::party_member_from_state(tb, pg, 0, &names).name == "Hero");
    const std::vector<std::string> duel = game::duel_names(pg, names);
    CHECK(duel[0] == "Hero" && duel[1] == "Kid-fr" && duel[0x31] == "Lynx-fr" && duel[0x2C].empty());
  }
  // The title's vibration page: New Game -> page 1 -> Off -> the new game starts with options bit 0x400 clear; On sets it.
  {
    ui::TitleScreen title;
    title.begin(import::Lang::En, ui::ArtMode::Hd, false);
    title.skip_to_menu();
    ui::Nav ok;
    ok.confirm = ok.any = true;
    ui::Nav down;
    down.down = true;
    ui::Nav back;
    back.cancel = back.any = true;
    title.update(ok, 0.016f);
    CHECK(title.page() == 1 && title.selected() == 0 && title.take_choice() == ui::TitleChoice::None);
    // Cross goes back to the list.
    title.update(back, 0.016f);
    CHECK(title.page() == 0 && title.phase() == ui::TitleScreen::Phase::Menu);
    title.update(ok, 0.016f);
    title.update(down, 0.016f);
    CHECK(title.page() == 1 && title.selected() == 1);
    title.update(ok, 0.016f);
    ui::TitleChoice got = ui::TitleChoice::None;
    // The choice arrives after the fade-out.
    for (int i = 0; i < 60 && got == ui::TitleChoice::None; ++i) title.update(ui::Nav{}, 0.016f), got = title.take_choice();
    CHECK(got == ui::TitleChoice::NewGame && !title.vibration());
    game::FlowMachine vibration_flow;
    vibration_flow.set_tables(nullptr, &codec);
    vibration_flow.set_vibration(true);
    vibration_flow.new_game(U"Serge");
    CHECK(vibration_flow.game_state().option(ui::opt::kVibration));
  }
  // The prompt press plays the three chime sounds on their own layers and fades into the menu; Cancel there brings the prompt back.
  {
    ui::TitleScreen title;
    std::vector<std::pair<int, int>> layered;
    std::vector<int> plain;
    title.set_layered_sfx([&layered](int id, int layer) { layered.emplace_back(id, layer); });
    title.set_sfx([&plain](int id) { plain.push_back(id); });
    title.begin(import::Lang::En, ui::ArtMode::Hd, false, -1, true);
    ui::Nav press;
    press.any = true;
    title.update(press, 0.016f);
    CHECK((layered == std::vector<std::pair<int, int>>{{59, 0}, {61, 1}, {62, 2}}));
    CHECK(plain.empty());
    for (int i = 0; i < 120; ++i) title.update(ui::Nav{}, 0.016f);
    CHECK(title.phase() == ui::TitleScreen::Phase::Menu && title.fade_alpha() == 0.0f);
    ui::Nav back;
    back.cancel = back.any = true;
    title.update(back, 0.016f);
    CHECK((plain == std::vector<int>{6}));
    for (int i = 0; i < 60 && title.phase() == ui::TitleScreen::Phase::Menu; ++i) title.update(ui::Nav{}, 0.016f);
    CHECK(title.phase() == ui::TitleScreen::Phase::Prompt);
  }

  // Events in the wrong state do nothing.
  CHECK(!continued.on_name(U"x").load_room && !continued.on_title(ui::TitleChoice::Quit).quit);

  std::optional<game::FlowState> st;
  bool enabled = true;
  CHECK(game::parse_flow_start("title", st, enabled) && enabled && st == game::FlowState::Title);
  CHECK(game::parse_flow_start("Name", st, enabled) && st == game::FlowState::NameEntry);
  CHECK(game::parse_flow_start("slots", st, enabled) && st == game::FlowState::SlotSelect);
  CHECK(game::parse_flow_start("field", st, enabled) && !enabled);
  CHECK(!game::parse_flow_start("bogus", st, enabled) && !enabled);
}


// Party screen rules.
void test_party_editor() {
  using Key = game::PartyEditor::Key;
  using Mode = game::PartyEditor::Mode;
  game::PartyEditor editor;
  // Serge is locked (the new-game value).
  editor.begin({5, 0, 1, 22, 9}, {0, 1, -1}, {0});
  CHECK(editor.roster() == (std::vector<int>{0, 1, 5, 9, 22}));
  // A slot is empty and 2 != 5 grid characters: no leaving.
  CHECK(editor.press(Key::Cancel) == 0x18 && !editor.done());
  // Slot 0 holds the locked leader.
  CHECK(editor.press(Key::Confirm) == 0x18 && editor.mode() == Mode::Slots);
  CHECK(editor.press(Key::Right) == 1 && editor.slot() == 1);
  CHECK(editor.press(Key::Right) == 1 && editor.slot() == 2);
  // The slot cursor wraps.
  CHECK(editor.press(Key::Right) == 1 && editor.slot() == 0);
  CHECK(editor.press(Key::Left) == 1 && editor.slot() == 2);
  // An empty slot shows no stats.
  CHECK(editor.shown() == -1);
  // The grid cursor starts on cell 0.
  CHECK(editor.press(Key::Confirm) == 8 && editor.mode() == Mode::Pick && editor.cursor() == 0);
  CHECK(editor.shown() == 0);
  // Columns wrap.
  CHECK(editor.press(Key::Left) == 1 && editor.column() == 3);
  CHECK(editor.press(Key::Right) == 1 && editor.column() == 0);
  CHECK(editor.press(Key::Right) == 1 && editor.cursor() == 1);
  // Kid (slot 1) swaps with the empty slot 2; the slot cursor follows to slot 1 and the grid stays open.
  CHECK(editor.press(Key::Confirm) == 8 && editor.slots()[1] == -1 && editor.slots()[2] == 1);
  CHECK(editor.slot() == 1 && editor.mode() == Mode::Pick);
  // Viper (not in the party) goes into slot 1.
  CHECK(editor.press(Key::Right) == 1 && editor.press(Key::Confirm) == 8 && editor.slots()[1] == 5);
  // Confirming on the slot's own character is refused.
  CHECK(editor.press(Key::Confirm) == 0x18);
  // An empty cell is refused.
  CHECK(editor.press(Key::Down) == 1 && editor.cursor() == 6 && editor.press(Key::Confirm) == 0x18);
  CHECK(editor.press(Key::Cancel) == 6 && editor.mode() == Mode::Slots);
  CHECK(editor.press(Key::Cancel) == 6 && editor.done() && editor.result() == (std::vector<int>{0, 5, 1}));
  // scrolling: row 4 + down scrolls (18 frames, input ignored), rows 0..4 visible, scroll 0..6
  game::PartyEditor scroller;
  std::vector<int> all;
  for (int i = 0; i < 44; ++i) all.push_back(i);
  scroller.begin(all, {0, 1, 2});
  scroller.press(Key::Confirm);
  for (int i = 0; i < 4; ++i) scroller.press(Key::Down);
  CHECK(scroller.row() == 4 && scroller.scroll() == 0);
  CHECK(scroller.press(Key::Down) == 1 && scroller.scroll() == 1 && scroller.scrolling() && scroller.row() == 4);
  // Input is ignored while scrolling.
  CHECK(scroller.press(Key::Down) == 0);
  for (int i = 0; i < 17; ++i) scroller.tick();
  CHECK(scroller.yscroll() == -0x22 && scroller.scrolling());
  scroller.tick();
  CHECK(!scroller.scrolling() && scroller.cursor() == 20);
  // a two-member roster may leave with two slots filled
  game::PartyEditor two;
  two.begin({0, 1}, {0, 1, -1});
  CHECK(two.press(Key::Cancel) == 6 && two.done() && two.result() == (std::vector<int>{0, 1}));
  // begin packs the party (empty slots dropped)
  game::PartyEditor gap;
  gap.begin({0, 1, 2}, {-1, 2, 0});
  CHECK(gap.slots()[0] == 2 && gap.slots()[1] == 0);
}

// Party screen with party swap's reserve: a row of reserve slots under the party slots.
void test_party_reserve() {
  using Key = game::PartyEditor::Key;
  using Mode = game::PartyEditor::Mode;
  game::PartyEditor editor;
  // Serge locked; the saved reserve names Kid, a party member: that slot starts empty. Grid 0 1 2 5 / 7 9.
  editor.begin({0, 1, 2, 5, 7, 9}, {0, 1, 2}, {0}, {7, -1, 1});
  CHECK(editor.reserve() == (std::vector<int>{7, -1, -1}));
  CHECK(editor.slot_count() == 6);
  // Left / right wrap within the row; down / up switch rows, keeping the column.
  CHECK(editor.press(Key::Left) == 1 && editor.slot() == 2);
  CHECK(editor.press(Key::Right) == 1 && editor.slot() == 0);
  CHECK(editor.press(Key::Down) == 1 && editor.slot() == 3 && editor.shown() == 7);
  CHECK(editor.press(Key::Left) == 1 && editor.slot() == 5);
  CHECK(editor.press(Key::Up) == 1 && editor.slot() == 2);
  CHECK(editor.press(Key::Right) == 1 && editor.press(Key::Down) == 1 && editor.slot() == 3);
  // A free character fills the reserve slot, its own character empties it.
  CHECK(editor.press(Key::Confirm) == 8 && editor.mode() == Mode::Pick);
  for (int i = 0; i < 3; ++i) editor.press(Key::Right);
  CHECK(editor.cell(editor.cursor()) == 5);
  CHECK(editor.press(Key::Confirm) == 8 && editor.reserve()[0] == 5);
  CHECK(editor.press(Key::Confirm) == 8 && editor.reserve()[0] == -1);
  // Kid (party slot 1) swaps with the empty reserve slot; the cursor follows to party slot 1, whose pick of Kid swaps back.
  editor.press(Key::Left);
  editor.press(Key::Left);
  CHECK(editor.cell(editor.cursor()) == 1);
  CHECK(editor.press(Key::Confirm) == 8 && editor.reserve()[0] == 1 && editor.slots()[1] == -1 && editor.slot() == 1);
  CHECK(editor.press(Key::Confirm) == 8 && editor.slots()[1] == 1 && editor.reserve()[0] == -1 && editor.slot() == 3);
  // Locked Serge cannot go to the reserve.
  editor.press(Key::Left);
  CHECK(editor.cell(editor.cursor()) == 0 && editor.press(Key::Confirm) == 0x18 && editor.slots()[0] == 0);
  // Karsh (row 1) into the slot, then leave.
  CHECK(editor.press(Key::Down) == 1 && editor.cell(editor.cursor()) == 7 && editor.press(Key::Confirm) == 8);
  CHECK(editor.press(Key::Cancel) == 6 && editor.press(Key::Cancel) == 6 && editor.done());
  CHECK(editor.result() == (std::vector<int>{0, 1, 2}) && editor.reserve() == (std::vector<int>{7, -1, -1}));
  // More than 3 slots: the row shows 3 and scrolls sideways with the cursor (wrapping); up / down use the shown column.
  game::PartyEditor wide;
  wide.begin({0, 1, 2, 3, 4, 5, 6, 7, 8}, {0, 1, 2}, {}, {3, 4, 5, 6, 7});
  CHECK(wide.press(Key::Down) == 1 && wide.slot() == 3 && wide.reserve_scroll() == 0);
  CHECK(wide.press(Key::Left) == 1 && wide.slot() == 7 && wide.reserve_scroll() == 2 && wide.shown() == 7);
  CHECK(wide.press(Key::Up) == 1 && wide.slot() == 2);
  CHECK(wide.press(Key::Down) == 1 && wide.slot() == 7);
  CHECK(wide.press(Key::Right) == 1 && wide.slot() == 3 && wide.reserve_scroll() == 0);
  for (int i = 0; i < 3; ++i) wide.press(Key::Right);
  CHECK(wide.slot() == 6 && wide.reserve_scroll() == 1);
  CHECK(wide.press(Key::Up) == 1 && wide.slot() == 2);
  // Return to the slot (an OpenCross option): the pick ends mode B on the slot it filled, also after a swap.
  game::PartyEditor back;
  back.set_return_to_slot(true);
  back.begin({0, 1, 2, 3}, {0, 1, 2}, {}, {3, -1});
  CHECK(back.press(Key::Down) == 1 && back.press(Key::Confirm) == 8);
  CHECK(back.cell(back.cursor()) == 0 && back.press(Key::Confirm) == 8);
  CHECK(back.mode() == Mode::Slots && back.slot() == 3 && back.reserve()[0] == 0 && back.slots()[0] == 3);
}

// Better Tele-Porter: pane movement, select-then-Member, and member-first placement.
void test_better_teleporter() {
  using Key = game::PartyEditor::Key;
  using Mode = game::PartyEditor::Mode;
  game::PartyEditor editor;
  editor.set_better(true);
  editor.begin({0, 1, 2, 5, 7, 9}, {0, 1, 2}, {0}, {5, 7, 9});
  // Right from the party pane enters Member. Left from the first Member column returns.
  CHECK(editor.press(Key::Right) == 1 && editor.slot() == 1);
  CHECK(editor.press(Key::Right) == 1 && editor.slot() == 2);
  CHECK(editor.press(Key::Right) == 1 && editor.mode() == Mode::Pick);
  CHECK(editor.press(Key::Left) == 1 && editor.mode() == Mode::Slots && editor.slot() == 2);
  // Selecting a party character opens Member. Left returns without placing.
  CHECK(editor.press(Key::Left) == 1 && editor.slot() == 1);
  CHECK(editor.press(Key::Confirm) == 8 && editor.mode() == Mode::Pick && editor.slot() == 1);
  CHECK(editor.press(Key::Left) == 1 && editor.mode() == Mode::Slots);
  // Member first: pick a free character, then the cursor stays on the left pane until a slot is chosen.
  CHECK(editor.press(Key::Right) == 1 && editor.slot() == 2);
  CHECK(editor.press(Key::Right) == 1 && editor.mode() == Mode::Pick && editor.cursor() == 0);
  // Begin order stays until the screen sorts it: cell 4 is reserve member 7.
  CHECK(editor.press(Key::Down) == 1 && editor.cell(editor.cursor()) == 7);
  CHECK(editor.press(Key::Confirm) == 8 && editor.held() == 7 && editor.mode() == Mode::Slots);
  CHECK(editor.press(Key::Right) == 1 && editor.mode() == Mode::Slots && editor.slot() == 0);
  CHECK(editor.press(Key::Down) == 1 && editor.slot() == 3);
  CHECK(editor.press(Key::Confirm) == 8 && editor.held() < 0 && editor.reserve()[0] == 7 && editor.reserve()[1] == 5);
  CHECK(editor.mode() == Mode::Slots);
  // Locked Serge cannot be selected for replacement.
  CHECK(editor.press(Key::Up) == 1);
  CHECK(editor.press(Key::Left) == 1 && editor.slot() == 0);
  CHECK(editor.press(Key::Confirm) == 0x18 && editor.mode() == Mode::Slots);
}

// The disc indexes: movie number -> file and room id -> map stem per disc.
void test_disc_index() {
  auto rec = [](std::vector<std::string> names, size_t total) {
    Bytes bytes(total * 0x40, 0);
    for (size_t i = 0; i < names.size(); ++i) std::copy(names[i].begin(), names[i].end(), bytes.begin() + static_cast<long>(i * 0x40));
    return bytes;
  };
  std::vector<std::string> d1(6100), d2(6100);
  d1[368 + 3 * 459] = "C:/work/cdrom/map/mapbin/bak_a02f.bin";
  d2[368 + 3 * 459] = "C:/work/cdrom/map/mapbin/fin_06.bin";
  d2[368 + 3 * 460] = "c:/work/cdrom/dummy/dummy.dat";
  d1[6035 + 1] = "c:/movie/title.stv";
  d1[6035 + 19] = "c:/movie/newop.stv";
  d1[2679 + 414] = "c:/work/cdrom/battle/event/evt414.pac";
  d1[2679 + 424] = "c:/work/cdrom/battle/event/evt414.pac";
  d1[2679 + 22] = "c:/work/cdrom/battle/event/evt0000.pac";
  d2[6035] = "c:/movie/final.stv";
  d2[6035 + 10] = "c:/movie/ending_s.stv";
  constexpr size_t kPackRecord = 0x795 + 368 - 0x83;
  d1[2 * 0x32 + 2 + 368 - 0x83] = "C:\\work\\cdrom\\fieldobj\\player\\gren2\\gren2.obj";
  d1[kPackRecord + 0x13] = "c:\\work\\cdrom\\fieldobj\\ex\\gren.bin";
  d1[kPackRecord + 0x32] = "c:\\work\\cdrom\\fieldobj\\ex\\gren.bin";
  d1[kPackRecord + 0x33] = "c:\\work\\cdrom\\fieldobj\\ex\\dummy.bin";
  game::DiscIndex idx;
  const Bytes b1 = rec(d1, 6100), b2 = rec(d2, 6100);
  CHECK(idx.from_bytes(b1, b2) && idx.loaded());
  CHECK(idx.room_stem(1, 459) == "bak_a02f" && idx.room_stem(2, 459) == "fin_06");
  CHECK(idx.room_stem(2, 460).empty() && idx.room_stem(1, 99999).empty());
  CHECK(idx.movie_name_of(1, 1) == "title" && idx.movie_name_of(1, 19) == "a01op" && idx.movie_name_of(1, 2).empty());
  // D4 / 7E operand = row of the field script's movie table: row 0 plays number 19 (the opening), row 1 number 1.
  CHECK(idx.movie_name(1, 0) == "a01op" && idx.movie_name(1, 1) == "title" && idx.movie_name(1, 24).empty());
  CHECK(idx.movie_name(2, 0) == "final" && idx.movie_name(2, 12) == "ending_s" && idx.movie_name(2, 13).empty());
  CHECK(idx.movie_name_of(2, 0) == "final" && idx.movie_name_of(2, 10) == "ending_s" && idx.movie_name_of(2, 1).empty());
  {
    u32 range_start = 9, range_end = 9;
    game::DiscIndex::movie_range(1, 0, range_start, range_end);
    // The opening plays whole.
    CHECK(range_start == 0 && range_end == 0);
    game::DiscIndex::movie_range(1, 20, range_start, range_end);
    CHECK(range_start == 306 && range_end == 489);
    game::DiscIndex::movie_range(1, 22, range_start, range_end);
    CHECK(range_start == 281 && range_end == 417);
    game::DiscIndex::movie_range(2, 12, range_start, range_end);
    CHECK(range_start == 1 && range_end == 8130);
    // The full staff roll plays the whole file.
    game::DiscIndex::movie_range(2, 11, range_start, range_end);
    CHECK(range_start == 0 && range_end == 0);
  }
  // A battle script goes by the record's file, not by the scene number; no record = the template.
  CHECK(idx.battle_script(1, 414) == "cdrom/battle/event/evt414.pac" && idx.battle_script(1, 424) == "cdrom/battle/event/evt414.pac");
  CHECK(idx.battle_script(1, 22) == "cdrom/battle/event/evt0000.pac" && idx.battle_script(1, 512) == "cdrom/battle/event/evt0000.pac");
  // A disc-1 movie is no movie on disc 2.
  CHECK(idx.movie_name_of(2, 19).empty());
  // A model byte's animation pack is its own record: Glenn's two-sword body gren2 (0x32) takes gren, as his own byte does; a dummy or
  // empty record is no pack.
  CHECK(idx.field_model_stem(1, 0x32) == "gren2/gren2");
  CHECK(idx.field_pack_name(1, 0x32) == "gren" && idx.field_pack_name(1, 0x13) == "gren");
  CHECK(idx.field_pack_name(1, 0x33).empty() && idx.field_pack_name(1, 0x3C).empty() && idx.field_pack_name(1, -1).empty());
}

void test_location_key() {
  CHECK(ui::GameState::location_key(0) == 1 && ui::GameState::location_key(7) == 1 && ui::GameState::location_key(8) == 2);
  CHECK(ui::GameState::location_key(44) == 8);
  CHECK(ui::GameState::location_key(52) == ui::GameState::location_key(63));
  CHECK(ui::GameState::location_key(300) == 29);
  // Head 0x40 holds the whole u16 of variable 0, so the last threshold (999) is reachable.
  save::SaveSlot slot;
  slot.set_progression(1000);
  CHECK(slot.head[0x40] == 0xE8 && slot.head[0x41] == 0x03 && slot.progression() == 1000);
  CHECK(ui::GameState::location_key(slot.progression()) == 30);
}

}  // namespace

// Any button (Start included) ends an attract demo room; the settings / art-mode hotkeys do not.
void test_any_button() {
  platform::Input in;
  CHECK(!game::GameFlow::any_button(in));
  in.pad_pressed[SDL_GAMEPAD_BUTTON_START] = true;
  CHECK(game::GameFlow::any_button(in));
  in = platform::Input{};
  in.key_pressed[SDL_SCANCODE_P] = true;
  CHECK(game::GameFlow::any_button(in));
  in = platform::Input{};
  in.key_pressed[SDL_SCANCODE_ESCAPE] = true;
  CHECK(!game::GameFlow::any_button(in));
}

// The name entry's canvas: RDE's field canvas, 8 rows down and flatter than wide; the band-free viewport ends at canvas 993.1.
void test_overlay_canvas() {
  const ui::Canvas plain = ui::Canvas::fit(1280.0f, 960.0f);
  const ui::Canvas flat = plain.overlaid();
  CHECK(plain.flat == 1.0f && flat.scale == plain.scale && flat.ox == plain.ox);
  CHECK(std::abs(flat.oy - (plain.oy + 8.0f)) < 1e-4f);
  CHECK(std::abs(flat.flat - 0.9506f) < 1e-4f);
  CHECK(std::abs(flat.oy + ui::Canvas::kOverlayRows * flat.scale * flat.flat - (plain.oy + 952.0f * plain.scale)) < 0.01f);
  const ui::Canvas half = ui::Canvas::fit(640.0f, 480.0f);
  CHECK(std::abs(half.overlaid().oy - (half.oy + 8.0f * half.scale)) < 1e-4f && half.overlaid().flat == flat.flat);
}

// RDE's boot logo timing: 180 frames per image, 30-frame fades, a skip jumps to the next image.
void test_boot_logo() {
  ui::BootLogo logo;
  CHECK(!logo.active());
  logo.begin(1);
  CHECK(logo.active() && logo.image() == 0 && logo.alpha() == 0.0f);
  for (int i = 0; i < 15; ++i) logo.step();
  CHECK(logo.alpha() == 0.5f);
  for (int i = 15; i < 30; ++i) logo.step();
  CHECK(logo.alpha() == 1.0f);
  for (int i = 30; i < 150; ++i) logo.step();
  CHECK(logo.counter() == 150 && logo.alpha() == 1.0f);
  logo.step();
  // Alpha is 1 - 1/30.
  CHECK(logo.alpha() > 0.96f && logo.alpha() < 0.97f);
  for (int i = 151; i < 179; ++i) logo.step();
  // Frame 179 is still drawn (alpha 1/30).
  CHECK(logo.active());
  logo.step();
  CHECK(!logo.active() && logo.counter() == 180);
  // A press ends the image at once (no fade-out).
  logo.begin(1);
  for (int i = 0; i < 40; ++i) logo.step();
  logo.request_skip();
  CHECK(logo.active());
  logo.step();
  CHECK(!logo.active());
  // Japanese: three images; a skip moves on to the next one, which fades in from 0.
  logo.begin(3);
  for (int i = 0; i < 10; ++i) logo.step();
  logo.request_skip();
  logo.step();
  CHECK(logo.active() && logo.image() == 1 && logo.alpha() == 0.0f);
  for (int i = 0; i < 360; ++i) logo.step();
  CHECK(!logo.active());
  logo.begin(0);
  CHECK(!logo.active());
}

// Mod rooms (game/mod_rooms.h): two mods built apart both call their room 1001; each mod's scripts reach their own.
static void test_mod_rooms() {
  game::ModRooms rooms;
  // Alpha ships alpha_hub and links Beta's beta_cave as its 1500; Beta ships beta_cave; Gamma edits the game's room bak_a02f.
  rooms.set({{"Alpha", {{1001, "alpha_hub"}, {1500, "beta_cave"}}}, {"Beta", {{1001, "beta_cave"}}}, {"Gamma", {{1001, "alpha_hub"}}}},
            {{"alpha_hub", "Alpha"}, {"beta_cave", "Beta"}, {"bak_a02f", "Gamma"}});
  // One internal id per stem, in stem order.
  const int hub = rooms.internal_id("alpha_hub"), cave = rooms.internal_id("beta_cave");
  CHECK(hub == game::ModRooms::kInternalFirst && cave == hub + 1 && rooms.internal_id("nowhere") == -1);
  CHECK(rooms.stem(hub) == "alpha_hub" && rooms.stem(5).empty() && rooms.stems().size() == 2);
  // A script's 1001 is its own room's owner's: Alpha's hub from Alpha's room, Beta's cave from Beta's, Alpha's hub from the game room
  // Gamma edited; an unedited game room has no ids from 1000; ids below 1000 are the game's everywhere.
  CHECK(rooms.from_script("alpha_hub", 1001) == hub && rooms.from_script("beta_cave", 1001) == cave);
  CHECK(rooms.from_script("bak_a02f", 1001) == hub && rooms.from_script("alu_a01f", 1001) == -1);
  CHECK(rooms.from_script("alpha_hub", 1500) == cave && rooms.from_script("beta_cave", 1500) == -1 && rooms.from_script("beta_cave", 459) == 459);
  // What a script reads (MAP_ID / PREVIOUS_MAP_ID): the cave is 1500 to Alpha's scripts, 1001 to Beta's; unlisted = kUnlisted.
  CHECK(rooms.to_script("alpha_hub", cave) == 1500 && rooms.to_script("beta_cave", cave) == 1001);
  CHECK(rooms.to_script("beta_cave", hub) == game::ModRooms::kUnlisted && rooms.to_script("alu_a01f", 27) == 27);
  CHECK(rooms.owner("beta_cave") == "Beta" && rooms.owner("alu_a01f").empty());
  CHECK(rooms.from_mod("Beta", 1001) == cave && rooms.from_mod("Delta", 1001) == -1 && rooms.first_listing(1001) == "alpha_hub");
}

int main() {
  test_mod_rooms();
  test_codec();
  test_any_button();
  test_boot_logo();
  test_overlay_canvas();
  test_rules();
  test_pages();
  test_name_entry();
  test_usa_disc_entry();
  test_flow();
  test_party_editor();
  test_party_reserve();
  test_better_teleporter();
  test_disc_index();
  test_location_key();
  if (failures) {
    std::printf("%d failure(s)\n", failures);
    return 1;
  }
  std::printf("flow tests passed\n");
  return 0;
}
