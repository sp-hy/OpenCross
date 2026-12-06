#include "ui/menu/main_menu_impl.h"

#include <algorithm>
#include <cmath>
#include <cstdio>

#include "platform/config.h"
#include "ui/menu/menu_common.h"
#include "ui/menu/ps1_art.h"
#include "ui/shop/shop_logic.h"

namespace oc::ui {

// The state machine is UseFlow; the screen maps the pad onto it and plays its sound.
void MainMenu::Impl::update_use(const Nav& nav) {
  if (desc.enabled) el_text.move(nav.scroll);
  const UseFlow::Result result = use.step({nav.up, nav.down, nav.left, nav.right, nav.ok, nav.cancel}, *gs, kVisibleRows);
  stand_in = use.stand_in;
  if (result.sfx != 0) sfx(result.sfx);
  if (result.layer_sfx != 0 && sfx_layer_fn) sfx_layer_fn(result.layer_sfx, kLayerSoundMask);
  if (result.leave) back_to_main(1);
}

// ---- element grid
// The grid editor's list: -1 = the two label rows, then the occupied stock slots in stock order (192 rows at most).
std::vector<int> MainMenu::Impl::grid_list() const {
  constexpr size_t kListRows = 192;
  std::vector<int> rows{-1, -1};
  for (size_t slot = 0; slot < gs->slot.elements.size() && rows.size() < kListRows; ++slot) {
    const save::ItemStack& stack = gs->slot.elements[slot];
    if (stack.id != 0 && stack.qty > 0) rows.push_back(static_cast<int>(slot));
  }
  return rows;
}

// Element of a list row; 0 for the label rows and for the row past the end, where the cursor stays after the last copy of the bottom
// element was placed.
int MainMenu::Impl::list_element(int index) const {
  const std::vector<int> list = grid_list();
  if (index < 0 || index >= static_cast<int>(list.size()) || list[static_cast<size_t>(index)] < 0) return 0;
  return gs->slot.elements[static_cast<size_t>(list[static_cast<size_t>(index)])].id;
}

// The element a pending pick carries: the picked list row's, the swap source's, or the picked cell's.
int MainMenu::Impl::held_element() const {
  const int character = cur_char();
  if (pick_element) return list_element(list_cur);
  if (swapping) return gs->cell_element(character, swap_row, swap_col);
  if (pick_cell) return gs->cell_element(character, cell_row, cell_col);
  return 0;
}

// Deepest grid row with an unlocked cell (0 when none).
int MainMenu::Impl::deepest_open_row(int character) const {
  int deepest = 0;
  for (int row = 0; row < GameState::kRows; ++row)
    if (gs->row_has_open_cell(character, row)) deepest = row;
  return deepest;
}

// A listed element is dimmed when the member may not hold it, when a picked cell's row lies outside its level window, or when its
// reach (level row +- the low nibble of the window byte) misses every row between the member's first and deepest unlocked rows.
bool MainMenu::Impl::element_dim(int character, int id) const {
  if (!gs->eligible(character, id)) return true;
  if (pick_cell && !swapping && !rules->window_ok(id, cell_row)) return true;
  const data::ElemRec* record = rules->elem(id);
  const int reach = record ? record->raw[0x12] & 0xF : 0, level_row = rules->el_level(id) - 1;
  return level_row - reach > deepest_open_row(character) || level_row + reach < gs->first_open_row(character);
}

namespace {

// Frames, counted from the press, until the grid screen takes input again: after opening (or a Remove All / Auto Allocate / Fill
// Blanks / Reorder, which rebuild the screen), after moving from the list to the grid (the row's names are rebuilt, one per frame), after
// a cancelled cell pick, after a list-side fill, after a grid-side fill (the list's text is rebuilt), after a swap, after a column move,
// after a grid-to-list move, and after a row change (the 30-frame slide, then the panel redraw). A move from the list hands the input
// over after kHandOver frames, so a row change started from the list slides that much later.
constexpr int kLockOpen = 27, kLockToGrid = 18, kLockCancelPick = 9, kLockListFill = 17, kLockGridFill = 15, kLockSwap = 10,
              kLockColumn = 9, kLockToList = 4, kLockRow = 40, kHandOver = 3;
// Row slide: 15 PS1 px per frame, out to 225 px on frames 1..15, the new row in from 210 px on frames 16..30.
constexpr int kSlideStep = 15, kSlideOut = 15, kSlideIn = 210, kSlideFrames = 30;

}  // namespace

void MainMenu::Impl::lock_grid(int ticks) { grid_unlock = frames + ticks; }

// The cell strip's x offset (PS1 px) of a running row slide and the row it shows (the old one before and while it slides out); 0 when
// none runs.
int MainMenu::Impl::slide_offset(int& shown_row) const {
  shown_row = cell_row;
  const int elapsed = frames - slide_from;
  if (elapsed < 0) shown_row = slide_row;
  if (elapsed < 0 || elapsed > kSlideFrames) return 0;
  if (elapsed <= kSlideOut) {
    shown_row = slide_row;
    return -slide_dir * kSlideStep * elapsed;
  }
  return slide_dir * (kSlideIn - kSlideStep * (elapsed - kSlideOut - 1));
}

void MainMenu::Impl::grid_reset() {
  focus = 0, list_cur = list_scroll = 0, cell_col = 0, prompt_cur = 0, swap_row = swap_col = -1;
  label_page = 0;
  pick_element = pick_cell = swapping = list_dim = grid_dim = false;
  prompt = GridPrompt::None;
  cell_row = gs->first_open_row(cur_char());
  labels_from = slide_from = -100;
  lock_grid(kLockOpen);
}

// Hands the input to the grid on `row`; the column cursor moves on to the next unlocked cell when its own one is not. Another row
// slides in from the left (the old row out to the right) once the grid has the input, and holds it for the whole slide.
void MainMenu::Impl::to_grid(int row, int lock_ticks, bool rebuild_labels) {
  const int character = cur_char();
  if (gs->row_has_open_cell(character, row) && row != cell_row) {
    slide_from = frames + kHandOver, slide_dir = -1, slide_row = cell_row;
    cell_row = row;
    lock_ticks = kHandOver + kLockRow;
  }
  for (int step = 0; step < GameState::kCols && !gs->cell_available(character, cell_row, cell_col); ++step)
    cell_col = wrap(cell_col + 1, GameState::kCols);
  if (rebuild_labels) labels_from = frames + 2;
  lock_grid(lock_ticks);
  focus = 1;
  grid_dim = false;
}

void MainMenu::Impl::to_list() {
  focus = 0;
  list_dim = false;
  lock_grid(kLockToList);
}

void MainMenu::Impl::move_cell_col(int step) {
  const int character = cur_char();
  for (int distance = 1; distance <= GameState::kCols; ++distance) {
    const int col = wrap(cell_col + step * distance, GameState::kCols);
    if (gs->cell_available(character, cell_row, col)) {
      cell_col = col;
      break;
    }
  }
  lock_grid(kLockColumn);
  sfx(1);
}

// Left / Right on the grid: the next lower / higher row with an unlocked cell, wrapping. Wrapping past the bottom or top row returns
// to the list instead, unless an element or a swap is pending; a pending element must be legal in the new row or the move is ignored.
// A new row puts the cursor on its first unlocked cell after column 0.
void MainMenu::Impl::move_cell_row(int step) {
  const int character = cur_char();
  int row = cell_row;
  for (int distance = 1; distance <= GameState::kRows; ++distance) {
    row = wrap(cell_row + step * distance, GameState::kRows);
    if (gs->row_has_open_cell(character, row)) break;
  }
  if (const int held = held_element(); held != 0 && !rules->window_ok(held, row)) return;
  const bool wrapped = step < 0 ? row > cell_row : row < cell_row;
  if (wrapped && !pick_element && !swapping) {
    sfx(1);
    to_list();
    grid_dim = true;
    return;
  }
  slide_from = frames, slide_dir = step, slide_row = cell_row;
  cell_row = row;
  cell_col = 0;
  for (int distance = 0; distance < GameState::kCols; ++distance) {
    cell_col = wrap(cell_col + 1, GameState::kCols);
    if (gs->cell_available(character, cell_row, cell_col)) break;
  }
  lock_grid(kLockRow);
  sfx(0xC);
}

// The stock list shrank: the cursor steps back when the list now ends above it, and the window scrolls up when it shows rows past the end.
void MainMenu::Impl::list_changed() {
  const int count = static_cast<int>(grid_list().size());
  int row = list_cur - list_scroll;
  if (count < list_cur && --row < 0) row = 0, list_scroll = std::max(0, list_scroll - 1);
  if (count < list_scroll + kVisibleRows && list_scroll > 0) --list_scroll;
  list_cur = list_scroll + row;
}

// Puts the list row's choice into the cell at the grid cursor (sfx 0x17): Remove empties it, an element replaces the occupant and
// returns it to the stock. An element that is not legal in the row or that the member may not hold, or a fixed occupant, refuses with
// 0x18 and keeps the pick. Then the half that made the second choice gives the input back: a list row picked first returns to the list,
// a cell picked first to the grid.
void MainMenu::Impl::apply_to_cell() {
  const int character = cur_char();
  sfx(0x17);
  if (list_cur == 1) {
    if (gs->remove(character, cell_row, cell_col) == Why::Fixed) {
      sfx(0x18);
      pick_cell = false;
      return;
    }
    list_cur -= list_scroll, list_scroll = 0;
  } else {
    const int id = list_element(list_cur);
    if (id == 0) return;
    if (!rules->window_ok(id, cell_row) || !gs->eligible(character, id) || gs->place(character, cell_row, cell_col, id, platform::cheats().more_summons) != Why::Ok) {
      sfx(0x18);
      return;
    }
    list_changed();
  }
  if (pick_cell) {
    pick_cell = false;
    to_grid(cell_row, kLockListFill, false);
    list_dim = true;
  } else {
    pick_element = false;
    to_list();
    grid_dim = true;
    lock_grid(kLockGridFill);
  }
}

// The question in the description panel: Remove All asks Yes / No (Left / Right, No first); Auto Allocate and Fill Blanks ask this
// member / the whole party (Up / Down; the party is refused while a roster character stands in); Reorder offers the three sort orders.
void MainMenu::Impl::update_grid_prompt(const Nav& nav) {
  const int character = cur_char();
  switch (prompt) {
    case GridPrompt::RemoveAll:
      if (nav.left || nav.right) prompt_cur ^= 1, sfx(1);
      if (nav.ok) {
        prompt = GridPrompt::None;
        if (prompt_cur == 0) {
          gs->clear_all(character);
          list_cur -= list_scroll, list_scroll = 0;
          lock_grid(kLockOpen);
          sfx(0x17);
        }
        return;
      }
      break;
    case GridPrompt::AutoAllocate:
    case GridPrompt::FillBlanks:
      if (nav.up || nav.down) prompt_cur ^= 1, sfx(1);
      if (nav.ok) {
        if (stand_in >= 0 && prompt_cur == 1) {
          sfx(0x18);
          return;
        }
        sfx(1);
        const bool reset = prompt == GridPrompt::AutoAllocate;
        if (prompt_cur == 0) gs->auto_fill(character, reset);
        else gs->auto_fill_party(reset);
        sfx(0x17);
        list_cur -= list_scroll, list_scroll = 0;
        lock_grid(kLockOpen);
        prompt = GridPrompt::None;
        return;
      }
      break;
    case GridPrompt::Sort:
      if (nav.up) prompt_cur = wrap(prompt_cur - 1, 3), sfx(1);
      if (nav.down) prompt_cur = wrap(prompt_cur + 1, 3), sfx(1);
      if (nav.ok) {
        sfx(1);
        gs->sort_elements(static_cast<SortMode>(prompt_cur), character);
        list_cur -= list_scroll, list_scroll = 0;
        lock_grid(kLockOpen);
        prompt = GridPrompt::None;
        sfx(8);
        return;
      }
      break;
    case GridPrompt::PresetSave:
    case GridPrompt::PresetLoad:
    case GridPrompt::PresetReport:
      if (update_preset_prompt(nav)) lock_grid(kLockOpen);
      return;
    default: break;
  }
  if (nav.cancel) prompt = GridPrompt::None, sfx(6);
}

// The list half. Right shows the next pair of label rows (past the last pair, like Left on the first, it moves to the grid); Triangle
// opens Reorder. OK on Remove All / Auto Allocate / Fill Blanks asks its question, on Save Preset / Load Preset opens the slot window; on Remove or an element it picks the row and moves to the grid, an element
// to its own level row clamped to the unlocked rows (refused silently when no unlocked row is in its reach). With a cell picked first,
// OK puts the row into that cell and Left takes the cell back to the grid to be swapped.
void MainMenu::Impl::update_grid_list(const Nav& nav) {
  const int character = cur_char();
  const int count = static_cast<int>(grid_list().size());
  label_page = std::min(label_page, label_pages() - 1);
  if (nav.up && list_cur > 0) --list_cur, sfx(1);
  if (nav.down && list_cur + 1 < count) ++list_cur, sfx(1);
  scroll_to(list_cur, list_scroll, kVisibleRows);
  if (nav.left) {
    sfx(1);
    if (label_page > 0) {
      --label_page;
    } else {
      if (pick_cell) swapping = true, swap_row = cell_row, swap_col = cell_col;
      to_grid(cell_row, kLockToGrid, true);
      list_dim = true;
    }
  } else if (nav.right && !pick_cell) {
    sfx(1);
    if (label_page + 1 < label_pages()) {
      ++label_page;
    } else {
      label_page = 0;
      to_grid(cell_row, kLockToGrid, true);
      list_dim = true;
    }
  } else if (nav.tri) {
    prompt = GridPrompt::Sort, prompt_cur = 0;
    sfx(1);
  } else if (nav.ok) {
    if (pick_cell) {
      if (list_cur != 0 && (label_page == 0 || list_cur > 1)) apply_to_cell();
      else sfx(0x18);
      return;
    }
    sfx(1);
    if (label_page == 2 && list_cur < 2) {
      prompt = list_cur == 0 ? GridPrompt::PresetSave : GridPrompt::PresetLoad;
      prompt_cur = 0;
      preset_cache = save::GridPresets::read(*preset_store);
    } else if (list_cur == 0) {
      prompt = label_page == 1 ? GridPrompt::AutoAllocate : GridPrompt::RemoveAll;
      prompt_cur = label_page == 1 ? 0 : 1;
    } else if (list_cur == 1 && label_page == 1) {
      prompt = GridPrompt::FillBlanks, prompt_cur = 0;
    } else if (const int id = list_element(list_cur); id == 0) {
      pick_element = true;
      to_grid(cell_row, kLockToGrid, true);
    } else if (gs->eligible(character, id)) {
      const data::ElemRec* record = rules->elem(id);
      const int reach = record ? record->raw[0x12] & 0xF : 0, level_row = rules->el_level(id) - 1;
      const int first = gs->first_open_row(character), deepest = deepest_open_row(character);
      if (level_row - reach <= deepest && first <= level_row + reach) {
        const int row = std::max(std::min(level_row, deepest), first);
        if (row != cell_row) sfx(0xC);
        pick_element = true;
        to_grid(row, kLockToGrid, true);
      }
    }
  } else if (nav.cancel) {
    sfx(6);
    if (pick_cell) {
      pick_cell = swapping = false;
      to_grid(cell_row, kLockCancelPick, false);
      list_dim = true;
    } else {
      back_to_main(1, true);
    }
  }
}

// The grid half. Up / Down move along the row, Left / Right change rows. OK on a cell picks it and moves to the list, or completes a
// pending list pick or swap; a fixed occupant refuses (0x18). Cancel drops a swap (staying on the grid) or a list pick (back to the list),
// else returns to the list.
void MainMenu::Impl::update_grid_cells(const Nav& nav) {
  const int character = cur_char();
  if (nav.up) move_cell_col(-1);
  if (nav.down) move_cell_col(1);
  if (nav.left) move_cell_row(-1);
  else if (nav.right) move_cell_row(1);
  if (focus != 1) return;
  if (nav.ok) {
    if (const int occupant = gs->cell_element(character, cell_row, cell_col); occupant != 0 && rules->el_fixed(occupant)) {
      sfx(0x18);
    } else if (swapping) {
      sfx(0x17);
      const Why why = gs->swap(character, swap_row, swap_col, cell_row, cell_col);
      if (why == Why::Ok || why == Why::Same) {
        pick_cell = swapping = false;
        labels_from = frames - 1;
        lock_grid(kLockSwap);
      } else {
        sfx(0x18);
      }
    } else if (pick_element) {
      apply_to_cell();
    } else {
      pick_cell = true;
      to_list();
      sfx(1);
    }
  } else if (nav.cancel) {
    sfx(6);
    if (swapping) {
      pick_cell = swapping = false;
      list_dim = true;
      lock_grid(kLockCancelPick);
    } else {
      pick_element = false;
      to_list();
      grid_dim = true;
    }
  }
}

// L1 / R1 (not while a roster character stands in) re-enter the screen with the next member.
void MainMenu::Impl::update_grid(const Nav& nav) {
  if (frames < grid_unlock) return;
  if (desc.enabled) el_text.move(nav.scroll);
  if ((nav.l1 || nav.r1) && stand_in < 0) {
    cycle_member(nav.l1 ? -1 : 1);
    grid_reset();
    return;
  }
  if (prompt != GridPrompt::None) update_grid_prompt(nav);
  else if (focus == 0) update_grid_list(nav);
  else update_grid_cells(nav);
}

// ---- Elements: use: three member panels (47, 27 + 132 i), dim portraits, list panel (253,27), description (253,332)
void MainMenu::Impl::build_use() {
  const auto list = gs->usable_elements();
  const int cnt = static_cast<int>(list.size());
  const auto members = party();
  // Widescreen: portraits, member panels and their cursors left; the element list and description right.
  group(Left);
  // The portraits stay the party's while a roster character stands in: only the status panel follows the roster cursor.
  const auto portraits = gs->party();
  for (size_t i = 0; i < portraits.size() && i < 3; ++i) portrait_strip(portraits[i], 16.0f + 72.0f * static_cast<float>(i), grey(0x40));
  const float bounce = static_cast<float>(((frames % 23) * 0x3000) >> 16);
  if (use.roster) {
    if (!members.empty() && gs->available(members[0])) status_panel(members[0], 47.0f, 27.0f);
    else Frame(52, 47, 27);
    // The roster panel: 12 rows from use.roster_top, 20 px apart; the cursor on the left, the pointer on the right edge.
    Frame(143, 8, 167);
    if (use.roster_top + 12 < gs->roster_rows()) scroll_arrow(237, 394, false);
    if (use.roster_top > 0) scroll_arrow(237, 185, true);
    for (int row = 0; row < 12; ++row)
      if (gs->available(gs->roster_at(use.roster_top + row))) roster_line(gs->roster_at(use.roster_top + row), 177.2f + 20.0f * static_cast<float>(row));
    tri(0, 177.0f + 20.0f * static_cast<float>(use.roster_row), true);
    pointer(240.0f + bounce, 224.0f, false);
  } else {
    for (size_t i = 0; i < members.size() && i < 3; ++i) status_panel(members[i], 47.0f, 27.0f + 132.7f * static_cast<float>(i));
    if (use.target) {
      tri(30, 37.0f + 132.0f * static_cast<float>(use.target_cur), true);
      pointer(38.0f - bounce, 224.0f, true);
    }
  }
  const int lit_row = use.roster ? use.roster_row : use.target ? use.target_cur : use.list_cur - use.list_scroll;
  group(Right);
  Frame(186, 253, 27);
  // "Elements" + icon in the list frame's top gap.
  notch_caption(253, 27, 3);
  for (int row = 0; row < kVisibleRows; ++row) {
    const int idx = use.list_scroll + row;
    if (idx >= cnt) break;
    const auto& stack = gs->slot.elements[static_cast<size_t>(list[static_cast<size_t>(idx)])];
    const float y = 47.0f + 24.0f * static_cast<float>(row);
    plate(cur_char(), stack.id, 275, 42.0f + 24.0f * static_cast<float>(row));
    const std::u32string nm = element_name(stack.id);
    const float rel = fit_rel(nm, 140, 0.9f);
    // The disc draws the name 1 pixel lower on its plate.
    TP(301.0f + (128.0f - twp(nm, rel)) * 0.5f, y + (ps1_text() ? 1.0f : 0.0f), nm, row == lit_row ? ps1_colour(0x7A6AA5) : kText, rel);
    Count(element_count_x(), y, std::min<int>(stack.qty, 99), kText);
  }
  const int total = std::max(cnt, kVisibleRows);
  if (use.list_scroll > 0) scroll_arrow(485, 35, true);
  if (use.list_scroll + kVisibleRows < total) scroll_arrow(485, 311, false);
  Frame(0x36, 253, 332, kWhite, nullptr, nullptr, true);
  tri(251, 47.0f + 24.0f * static_cast<float>(use.list_cur - use.list_scroll), !use.target);
  if (cnt > 0 && use.list_cur < cnt) {
    const int id = gs->slot.elements[static_cast<size_t>(list[static_cast<size_t>(use.list_cur)])].id;
    // The JP disc puts the line 2 pixels and the description 6.5 higher.
    const bool console = font_build(face_gn, import::Ps1Font::Build::Console);
    if (desc.enabled) element_box(-1, id, 260);
    else element_info(id, 260, console ? 340.0f : 342.0f, console ? 372.0f : 378.5f, 19.5f);
  }
  group(Centre);
  message(PX(268), PY(412));
}

// Row tint behind an element name: sprite 0x5FF + 4k + 3 = menutim_14_<t>_01 (184x24), t by colour k.
void MainMenu::Impl::element_row_tint(int id, float x, float y) {
  const int bit = rules->el_colour(id);
  int colour = -1;
  for (int bit_index = 2; bit_index < 8; ++bit_index)
    if (bit & (1 << bit_index)) colour = bit_index - 2;
  if (colour < 0) return;
  static const int kTile[6] = {9, 12, 10, 11, 13, 8};
  if (Tex* tex = plate_tex(kTile[colour])) Img(tex, PX(x), PY(y), PX(184), PY(24), 0, 0, 1, 1, grey(0x70));
}

// menutim_14_<tile>_01.png (184 x 24), or in classic art + Ps1ResUi the PS1 colour-sheet frame 1 composed from menutim.prd.
Tex* MainMenu::Impl::plate_tex(int tile) {
  if (ps1_screen())
    if (Tex* ps1_tex = texs.ps1("ps1:plate" + std::to_string(tile), [&] { return ps1::plate(*vfs, tile, 1); })) return ps1_tex;
  char path[64];
  std::snprintf(path, sizeof path, "hd/menu/menutim/menutim_14_%02d_01.png", tile);
  return texs.load(path);
}

// The target text of the Elements screens' info line, built from the element record, never from the description's row 0 (which reads
// "Tech - Single Enemy" for a tech, or "Modify Field (Consum.)" for a trap): record byte +4 bit 0x04 = "Self", else the side and all /
// single as the shop reads them (shop::element_target_word), as the menu text's target pairs, or its side and range words joined where a
// table has no pair. A consumable (MenuRules::el_stack) adds the language's tag, the closing parenthesis group of its description row 0
// ("(Consum.)", none in Japanese).
std::string MainMenu::Impl::element_target(int id) {
  const data::ElemRec* record = rules->elem(id);
  if (!record) return {};
  const u8 flags = record->raw[4];
  std::string target;
  if (flags & 0x04) {
    target = menu_str(0x801F2A04, "Self");
  } else {
    const shop::TargetWord word = shop::element_target_word(flags);
    const int side = static_cast<int>(word.side);
    const bool enemy = word.side != shop::TargetSide::Ally, ally = word.side != shop::TargetSide::Enemy;
    // Columns in TargetSide order: enemy, ally, both.
    static constexpr u32 kPair[2][3] = {{0x801F29C9, 0x801F29CA, 0x801F29CB}, {0x801F29D1, 0x801F29D2, 0x801F29D3}};
    static const char* const kEnglish[2][3] = {{"Single Enemy", "Single Ally", "Single Ally/Enemy"}, {"All Enemies", "All Allies", "All Enemies/Allies"}};
    target = menu_str(kPair[word.all][side], "");
    if (target.empty()) {
      const std::string parts = (enemy ? menu_str(0x801F29B8, "") : "") + (ally ? menu_str(0x801F29C0, "") : "") + menu_str(word.all ? 0x801F29D0 : 0x801F29C8, "");
      target = parts.empty() ? kEnglish[word.all][side] : parts;
    }
  }
  if (rules->el_stack(id)) {
    const std::string* row = lt.sysmes((0x1Au << 16) | static_cast<u32>(id * 3), lang);
    const std::string row0 = row ? trim(*row) : std::string();
    if (const size_t open = row0.rfind('('); open != std::string::npos && row0.back() == ')') target += " " + row0.substr(open);
  }
  return target;
}

// Element info lines of the Elements screens from x: "Lv", the level, plus-minus and the level reach, then the target text (element_target,
// e.g. "Single Ally (Consum.)") at y0, wrapped at a space onto the next line (x, y0 + 18) when it would pass x 462; the two description
// lines (rows 1 and 2) at y1 (+ pitch).
void MainMenu::Impl::element_info(int id, float x, float y0, float y1, float pitch) {
  constexpr float kRel = 0.97f, kRightEdge = 462, kWrapPitch = 18;
  // The JP disc lays the line out in the console font's cells, 28 pixels further right (its frame stands 27 further right): the level's
  // cell 32, the plus-minus 49, the reach's cell 60 and the target 84 pixels from the start.
  struct Columns {
    float start, level, sign, reach, target;
  };
  const Columns cols = font_build(face_gn, import::Ps1Font::Build::Console) ? Columns{28, 32, 49, 60, 84} : Columns{0, 24, 48.5f, 53, 80};
  x += cols.start;
  auto description = [&](int line) {
    const std::string* row = lt.sysmes((0x1Au << 16) | static_cast<u32>(id * 3 + line), lang);
    return row ? trim(*row) : std::string();
  };
  TP(x, y0, utf32(menu_str(0x801F29B0, "Lv")), kName, kRel);
  Digits(x + cols.level, y0, padded_number(rules->el_level(id), 1), 16, kName);
  if (const data::ElemRec* record = rules->elem(id)) {
    TP(x + cols.sign, y0, U"\u00B1", kName, kRel);
    Digits(x + cols.reach, y0, padded_number(record->raw[0x12] & 0xF, 1), 16, kName);
  }
  const std::string target = element_target(id);
  size_t cut = target.size();
  while (cut != std::string::npos && cut > 0 && twp(utf32(target.substr(0, cut)), kRel) > kRightEdge - x - cols.target)
    cut = target.rfind(' ', cut - 1);
  if (cut == std::string::npos || cut == 0) cut = target.size();
  TP(x + cols.target, y0, utf32(target.substr(0, cut)), kName, kRel);
  if (cut < target.size()) TP(x, y0 + kWrapPitch, utf32(trim(target.substr(cut))), kName, kRel);
  for (int line = 1; line <= 2; ++line)
    if (const std::string text_line = description(line); !text_line.empty())
      TPfit(x, y1 + pitch * static_cast<float>(line - 1), utf32(text_line), 470 - x, kName, kRel);
}

// The grid's caption under an element that works only for one innate colour: "(Only if innate color <colour>)", the colour of the
// element's own colour bit when the character can use it.
std::string MainMenu::Impl::innate_caption(int character, int id) {
  const int colour_mask = colour_index(character, id) >= 0 ? rules->el_colour(id) : 0;
  int ci = 0;
  for (int bit_index = 2; bit_index < 8; ++bit_index)
    if (colour_mask & (1 << bit_index)) ci = bit_index - 2;
  std::string caption = menu_str(0x801F2A88, "(Only if innate color %s)");
  const std::string cn = trim(menu_str(0x801F4A30 + 3u * static_cast<u32>(ci), ""));
  if (const size_t marker = caption.find("%s"); marker != std::string::npos) caption.replace(marker, 2, cn);
  return caption;
}

// Detail panel tweaks: the Elements screens' box (desc_box in element_layout): the element's line ("Lv", the level, plus-minus and
// the level reach, then the target text, description row 0; with ConsumIcon a consumable's "(Consum.)" as its x1 icon), with
// StatusChance the status chance line (description_text.h), the innate-colour caption (character >= 0: the grid), then the description
// (rows 1 and 2 as one paragraph, join_rows), all wrapped to the box. `id` 0 = an empty box.
void MainMenu::Impl::element_box(int character, int id, float x) {
  std::vector<std::u32string> paragraphs;
  const auto add = [&](std::u32string text) { paragraphs.push_back(std::move(text)); };
  const auto description = [&](int line) {
    const std::string* row = lt.sysmes((0x1Au << 16) | static_cast<u32>(id * 3 + line), lang);
    return row ? *row : std::string();
  };
  if (id > 0) {
    std::u32string head = utf32(menu_str(0x801F29B0, "Lv")) + U" " + utf32(std::to_string(rules->el_level(id)));
    const data::ElemRec* record = rules->elem(id);
    if (record) head += U" ±" + utf32(std::to_string(record->raw[0x12] & 0xF));
    std::u32string target = join_rows({description(0)});
    if (desc.consum_icon) target = consum_icon_target(std::move(target), element_name(id));
    if (!target.empty()) head += U" " + target;
    add(head);
    if (record && desc.status_chance)
      if (const std::u32string chance = status_chance_line(*record, lt, lang); !chance.empty()) add(chance);
    if (character >= 0 && rules->el_innate_only(id)) add(utf32(innate_caption(character, id)));
    if (const std::u32string paragraph = join_rows({description(1), description(2)}); !paragraph.empty()) add(paragraph);
  }
  paragraph_box(paragraphs, x, element_layout(character >= 0));
}

void MainMenu::Impl::paragraph_box(const std::vector<std::u32string>& paragraphs, float x, const DescLayout& layout) {
  std::vector<TextLine> lines;
  for (const std::u32string& text : paragraphs)
    for (TextLine& line : wrap_spans({{text, kName}}, kDescRight - x, [&](std::u32string_view str) { return twp(std::u32string(str), layout.rel); }))
      lines.push_back(std::move(line));
  el_text.show(std::move(lines), layout.rows);
  desc_box(el_text, x, layout);
}

// ---- element grid: grid half on the left, stock list + description on the right
// Colour index of an element for the plates / minimap: 0..5 = green, white, black, red, yellow, blue; 7 = multi; -1 none.
// Fixed elements (pgdat flag 0x200) take the member's innate colour; `character` -1 = the record's own colour (the Allocate stock list
// draws a tech in its record's colour, whoever looks at it).
int MainMenu::Impl::colour_index(int character, int id) const {
  if (id <= 0) return -1;
  const int bit = character >= 0 && rules->el_fixed(id) ? gs->innate(character) : rules->el_colour(id);
  if ((bit & 0xFC) == 0xFC) return 7;
  int colour = -1;
  for (int bit_index = 2; bit_index < 8; ++bit_index)
    if (bit & (1 << bit_index)) colour = bit_index - 2;
  return colour;
}

// 184x24 row plate, menutim_14_<tile>_01.
void MainMenu::Impl::plate(int character, int id, float x, float y) {
  const int colour = colour_index(character, id);
  if (colour < 0) return;
  static const int kTile[8] = {9, 12, 10, 11, 13, 8, 0, 38};
  if (Tex* tex = plate_tex(kTile[colour])) Img(tex, PX(x), PY(y), PX(184), PY(24), 0, 0, 1, 1, grey(0x80));
  symbol(colour, PX(x + 15.0f), PY(y + 12.0f), 40.0f);
}

// Thin 173x24 frame around an empty slot (eleempty.png), both art modes. Played from the discs it is the PS1's own outline: 2-px lines of
// grey 0x848484 round (x + 5, y + 4) .. (x + 179, y + 29).
void MainMenu::Impl::empty_box(float x, float y) {
  if (!texs.hd()) {
    const u32 line = rgb(132, 132, 132);
    rect(PX(x + 5), PY(y + 4), PX(174), PY(2), line);
    rect(PX(x + 5), PY(y + 27), PX(174), PY(2), line);
    rect(PX(x + 5), PY(y + 6), PX(2), PY(21), line);
    rect(PX(x + 177), PY(y + 6), PX(2), PY(21), line);
    return;
  }
  if (Tex* tex = texs.load("hd/menu/eleempty.png")) Img(tex, PX(x + 4), PY(y), PX(174), PY(25));
}

// 8 levels x 11 columns of 16x8 element tiles at pitch (18, 9).
void MainMenu::Impl::grid_minimap(int character, float px, float py, int sel_row, int hold_id) {
  // menuelem_<n> for colour index 0..5, 7 = multi (8).
  static const int kFile[8] = {3, 6, 4, 5, 7, 2, 8, 8};
  int lo = 99, hi = -99;
  if (hold_id > 0 && rules->elem(hold_id)) {
    const int tol = rules->elem(hold_id)->raw[0x12] & 0xF;
    lo = rules->el_level(hold_id) - 1 - tol, hi = rules->el_level(hold_id) - 1 + tol;
  }
  for (int row = 0; row < GameState::kRows; ++row)
    for (int col = 0; col < GameState::kCols; ++col) {
      if (!gs->cell_exists(character, row, col) || !gs->cell_available(character, row, col)) continue;
      const int id = gs->cell_element(character, row, col);
      // file 1 = empty cell.
      int file = 1;
      const int colour = id > 0 ? colour_index(character, id) : -1;
      if (colour >= 0) file = kFile[colour];
      u32 tint = grey(0x30);
      if (hold_id > 0 && row >= lo && row <= hi) tint = ps1_colour(0xA04040);
      if (row == sel_row) tint = grey(0xA0);
      const float x = px + 18.0f * static_cast<float>(row), y = py + 9.0f * static_cast<float>(col);
      if (!texs.hd()) {
        // The disc's "elbi" sheet of menuelem.prd: frame 8 the empty cell, the colours by HD file number.
        static const int kElbiFrame[9] = {0, 8, 4, 3, 7, 2, 6, 5, 9};
        if (Tex* tex = texs.sheet("elbi", kElbiFrame[file])) Img(tex, PX(x + tex->ox), PY(y + tex->oy), PX(tex->w), PY(tex->h), 0, 0, 1, 1, tint);
      } else {
        char path[48];
        std::snprintf(path, sizeof path, "hd/menu/menuelem/menuelem_%d.png", file);
        if (Tex* tex = texs.load(path)) Img(tex, PX(x), PY(y), PX(16), PY(8), 0, 0, 1, 1, tint);
      }
      symbol(colour, PX(x + 8.0f), PY(y + 4.0f), 16.0f, std::clamp(static_cast<int>(tint & 0xFF), 90, 255));
    }
}

void MainMenu::Impl::build_grid() {
  const int character = cur_char();
  const auto list = grid_list();
  const int cnt = static_cast<int>(list.size());
  const int held = held_element();
  // Widescreen: portrait, member-switch glyphs and the grid panel left; stock list, description and Reorder right.
  group(Left);
  portrait_strip(character, 16.0f, grey(0x40));
  // Member-switch glyphs (L1 / R1) under the grid panel, not while a roster character stands in.
  if (stand_in < 0) {
    btn(0x14, 0x195, 4);
    btn(0xC6, 0x195, 5);
  }
  // ---- left: grid panel (frame 0x38 at (10,27)), level number, minimap, 11-row cell list of the selected level
  Frame(56, 10, 27);
  {
    // Caption "Element Level N" in the grid frame's top gap (cmnmes "Element Level"; ink at (19.7, 27), bn 0.31, bn in every language).
    if (texs.hd()) HT(face_gn, 19.7f, 27.0f, capt("Element Level", "Element Level"), kText, 0.31f);
    // The level number is its own print at (0x66, 0x19) in kb x 0.625, offset by a per-language x
    // {-10, 5, 0x1B, -0x10, 0xB, -10}[L], so it follows the end of the translated caption (FR / IT / ES are longer).
    static const float k42EDE0[6] = {-10, 5, 0x1B, -0x10, 0xB, -10};
    // Played from the discs the number is a big sheet digit after the frame's own caption, in both builds.
    if (!texs.hd()) SpriteNumber(cell_row + 1, 0x66, 0x19, true);
    else HS(0x91, 0x66 + k42EDE0[lang_index()], 0x19, utf32(std::to_string(cell_row + 1)), kText);
  }
  grid_minimap(character, 50, 45, cell_row, held);
  // The cell strip of the shown row (the old row while a row change slides it out), shifted by the slide and clipped to x 13..231; the
  // names are hidden while it slides and come back one per frame after the row was rebuilt. Names are dimmed when the pending element
  // (or swap source) is not legal in this row, or for fixed occupants.
  int shown_row = cell_row;
  const float slide = static_cast<float>(slide_offset(shown_row));
  const bool sliding = frames >= slide_from && frames - slide_from <= kSlideFrames;
  const bool row_refused = (pick_element || swapping) && held != 0 && !rules->window_ok(held, shown_row);
  sprite_clip_left = PX(13), sprite_clip_right = PX(231);
  for (int i = 0; i < 11; ++i) {
    if (i >= GameState::kCols || !gs->cell_available(character, shown_row, i)) continue;
    const float xb = 22.0f + slide, yi = 152.0f + 24.0f * static_cast<float>(i), yt = 157.0f + 24.0f * static_cast<float>(i);
    const int id = gs->cell_element(character, shown_row, i);
    if (id == 0) {
      empty_box(xb, yi);
      continue;
    }
    plate(character, id, xb, yi);
    if (sliding || (frames > labels_from && frames - labels_from < i)) continue;
    u32 col = i == cell_col && !grid_dim ? ps1_colour(0x7A6AA5) : ps1_colour(0x909090);
    if (row_refused || (swapping && !rules->window_ok(id, swap_row)) || rules->el_fixed(id)) col = ps1_colour(0x404040);
    const std::u32string nm = element_name(id);
    const float rel = fit_rel(nm, 124, 0.9f);
    TP(46.0f + (128.0f - twp(nm, rel)) * 0.5f, yt, nm, col, rel);
    if (rules->is_element(id)) {
      const int level_delta = shown_row - (rules->el_level(id) - 1);
      if (level_delta != 0)
        TP(46.0f + 128.0f + 6.0f, yt, utf32(std::string(level_delta > 0 ? "+" : "-") + std::to_string(std::abs(level_delta))), col, 0.75f);
      if (rules->el_stack(id) && gs->cell_count(character, shown_row, i) > 0)
        TP(xb + 0x98, yt, utf32("x" + std::to_string(gs->cell_count(character, shown_row, i))), col, 0.8f);
    }
  }
  sprite_clip_left = -1e9f, sprite_clip_right = 1e9f;
  // Left-pointing cursor at (205, 157 + 24 i), not while the row slides; while swapping it sits at (211, 151 + 24 i) and a translucent
  // one marks the source cell when it is in the shown row.
  auto left_cursor = [&](float x, float y, int alpha) {
    const int ph = frames % 96;
    const int pulse = 0x90 + (ph < 48 ? ph * 2 : (95 - ph) * 2);
    const int g = std::min(255, (pulse - 0x80) * 2);
    for (int i = 0; i < 12; ++i) {
      const float width_factor = 1.0f - std::fabs(static_cast<float>(i) + 0.5f - 6.0f) / 6.0f;
      rect(PX(x + 23.0f * (1 - width_factor)), PY(y + static_cast<float>(i)), PX(23.0f * width_factor), PY(1) + 0.6f, rgb(255, g, g, alpha));
    }
  };
  if (focus == 1 && !grid_dim && !sliding) {
    if (!swapping) {
      left_cursor(205, 157.0f + 24.0f * static_cast<float>(cell_col), 255);
    } else {
      left_cursor(211, 151.0f + 24.0f * static_cast<float>(cell_col), 255);
      if (cell_row == swap_row) left_cursor(205, 157.0f + 24.0f * static_cast<float>(swap_col), 128);
    }
  }
  // ---- right: stock list panel (frame 0x35 at (253,27))
  group(Right);
  Frame(53, 253, 27);
  // "Elements" + icon in the list frame's top gap.
  notch_caption(253, 27, 3);
  const int bounce = ((frames % 23) * 0x3000) >> 16;
  const bool window = prompt == GridPrompt::PresetSave || prompt == GridPrompt::PresetLoad || prompt == GridPrompt::PresetReport;
  if (window) build_preset_window();
  for (int i = 0; !window && i < kVisibleRows; ++i) {
    const int idx = list_scroll + i;
    if (idx >= cnt) break;
    const float yp = 42.0f + 24.0f * static_cast<float>(i), yt = 47.0f + 24.0f * static_cast<float>(i);
    u32 col = idx == list_cur && !list_dim ? ps1_colour(0x7A6AA5) : ps1_colour(0x909090);
    // Label rows in an empty box: Remove All / Remove, or Auto Allocate / Fill Blanks; the side pointer shows which pair Right / Left
    // switches to.
    if (list[static_cast<size_t>(idx)] < 0) {
      empty_box(275, yp);
      if ((idx == 0 || label_page > 0) && (list_dim || pick_cell)) col = ps1_colour(0x404040);
      static const u32 kLabel[2][2] = {{0x801F2A10, 0x801F2A20}, {0x801F2A2C, 0x801F2A3C}};
      static const char* const kFallback[2][2] = {{"Remove All", "Remove"}, {"Auto Allocate", "Fill Blanks"}};
      const std::u32string nm = label_page == 2 ? preset_label(idx == 0) : utf32(menu_str(kLabel[label_page][idx], kFallback[label_page][idx]));
      const float rel = fit_rel(nm, 124, 0.9f);
      // The USA menu font's label sits 1 px lower, centred in the empty box.
      TP(301.0f + (128.0f - twp(nm, rel)) * 0.5f, yt + (font_build(face_gn, import::Ps1Font::Build::UsaMenu) ? 1.0f : 0.0f), nm, col, rel);
      if (!list_dim) {
        if (label_page > 0) pointer(287.0f - static_cast<float>(bounce), 49.0f + 24.0f * static_cast<float>(i), true);
        if (label_page + 1 < label_pages()) pointer(443.0f + static_cast<float>(bounce), 49.0f + 24.0f * static_cast<float>(i), false);
      }
      continue;
    }
    const auto& stack = gs->slot.elements[static_cast<size_t>(list[static_cast<size_t>(idx)])];
    if (element_dim(character, stack.id)) col = ps1_colour(0x404040);
    plate(-1, stack.id, 275, yp);
    const std::u32string nm = element_name(stack.id);
    const float rel = fit_rel(nm, 124, 0.9f);
    TP(301.0f + (128.0f - twp(nm, rel)) * 0.5f, yt, nm, col, rel);
    Count(element_count_x(), yt, std::min<int>(stack.qty, 99), col);
  }
  const float cursor_y = 47.0f + 24.0f * static_cast<float>(list_cur - list_scroll);
  if (!window) {
    if (prompt != GridPrompt::None) tri(251, cursor_y, false);
    else if ((focus == 0 && !list_dim) || pick_element) tri(251, cursor_y, true);
  }
  const int total = std::max(cnt, kVisibleRows);
  if (list_scroll > 0 && !window) scroll_arrow(485, 35, true);
  if (list_scroll + kVisibleRows < total && !window) scroll_arrow(485, 311, false);
  // Reorder (Triangle) in the gap of the list frame's bottom edge: the glyph at (0x181, 0x137) and the sheet's "Reorder" part at
  // (0x19C, 0x13B), which RDE replaces in both of its art modes by the cmnmes text in style 0x74, 3 PS1 px lower (4 in German and
  // Japanese). The disc's part is the Japanese word, so only the Japanese PS1-resolution classic screen draws it. Dim off the list.
  const bool reorder_dim = focus != 0 || list_dim;
  btn(0x181, 0x137, 3, grey(reorder_dim ? 0x40 : 0x80));
  if (ps1_screen() && jp()) {
    if (Tex* tex = texs.ps1("ps1:sheet104", [&] { return ps1::sheet_frame(*vfs, 0x68); }))
      Img(tex, PX(253 - ps1::kSheetFrameOriginX), PY(27 - ps1::kSheetFrameOriginY), PX(ps1::kSheetFrameW), PY(ps1::kSheetFrameH), 0, 0, 1, 1,
          grey(reorder_dim ? 0x40 : 0x80));
  } else {
    const float drop = lang == import::Lang::De || jp() ? 4.0f : 3.0f;
    HS(0x74, 0x19C, 0x13B + drop, utf32(cm("\xE3\x81\xAA\xE3\x82\x89\xE3\x81\xB3\xE3\x81\x8B\xE3\x81\x88")), reorder_dim ? ps1_colour(0x404040) : kText);
  }
  // ---- description panel: frame 0x36 large at (253,332); text from x 260, lines y = 344, 362, 380, 398
  Frame(0x36, 253, 332, kWhite, nullptr, nullptr, true);
  if (focus == 0 && (prompt != GridPrompt::None || list_cur < 2)) {
    grid_help(character);
  } else {
    // Any id with a record, techs included (a tech in the grid or returned to the stock): the game describes them as elements.
    const int id = focus == 1 ? gs->cell_element(character, cell_row, cell_col) : list_element(list_cur);
    if (desc.enabled) {
      element_box(character, rules->is_element(id) ? id : 0, 260);
    } else if (rules->is_element(id)) {
      // The JP disc puts the description 4 pixels higher.
      element_info(id, 260, 344, font_build(face_gn, import::Ps1Font::Build::Console) ? 380.0f : 384.0f, 19.5f);
      if (rules->el_innate_only(id)) TPfit(260, 362, utf32(innate_caption(character, id)), 210, kName, 0.74f);
    }
  }
  group(Centre);
  message(PX(268), PY(412));
}

// Description panel text of the label rows and the questions: entry k of the menu text block, four lines of 18 px from y 345 at x 260
// (a line's text may run on to the next lines). Entries 0 / 1 = Remove All / Remove, 2 / 3 = Auto Allocate / Fill Blanks, 4 = the Remove All
// Yes / No, 5 / 6 = the member / whole party choice (the member's name leads line 0; the party line is dimmed while a roster
// character stands in), 7 = the sort orders. The choice lines of 4 / 5 / 6 (line 2) sit at x 286, 2.5 px higher. Choice cursors: Yes / No
// (290 + 80 c, 382), member / party (276, 344 + 36 c), sort (268, 365 + 18 c).
void MainMenu::Impl::grid_help(int character) {
  if (label_page == 2 && (prompt == GridPrompt::None || prompt >= GridPrompt::PresetSave)) {
    const char* help = preset_help(prompt == GridPrompt::None ? list_cur == 0 : prompt == GridPrompt::PresetSave);
    for (int line = 0; *help != '\0'; ++line) {
      const char* end = help;
      while (*end != '\0' && *end != '\n') ++end;
      TPfit(260, 345.0f + 18.0f * static_cast<float>(line), utf32(std::string(help, end)), 210, kName, 0.98f);
      help = *end == '\n' ? end + 1 : end;
    }
    return;
  }
  int entry = (label_page == 1 ? 2 : 0) + list_cur;
  switch (prompt) {
    case GridPrompt::RemoveAll: entry = 4; break;
    case GridPrompt::AutoAllocate: entry = 5; break;
    case GridPrompt::FillBlanks: entry = 6; break;
    case GridPrompt::Sort: entry = 7; break;
    default: break;
  }
  // Detail panel tweaks: a label row's text (entries 0..3) as one paragraph in the Elements box, wrapped and scrolled as an element's.
  if (desc.enabled && entry < 4) {
    std::vector<std::string> rows;
    for (int line = 0; line < 4; ++line)
      if (const std::string* row = lt.menu_text(0x801F46F0u + static_cast<u32>(entry * 4 + line) * 0x1Au, lang)) rows.push_back(*row);
    paragraph_box({join_rows(rows)}, 260, element_layout(true));
    return;
  }
  const bool scope = entry == 5 || entry == 6;
  // The JP disc's box (its frame 27 pixels further right) holds the text and the choice cursors 28 pixels further right, the text
  // 1 pixel higher.
  const bool console = font_build(face_gn, import::Ps1Font::Build::Console);
  const float box_dx = console ? 28.0f : 0.0f, text_dy = console ? -1.0f : 0.0f;
  // Leading spaces and runs of two or more advance 4.06 PS1 px each (they line the words up with the choice cursors); single spaces
  // inside a phrase are the font's.
  constexpr float kSpaceAdvance = 4.06f;
  auto spaced_line = [&](float x, float y, const std::string& part, u32 colour) {
    size_t at = part.find_first_not_of(' ');
    float pen = x + kSpaceAdvance * static_cast<float>(at == std::string::npos ? 0 : at);
    while (at != std::string::npos) {
      const size_t gap = part.find("  ", at);
      const std::u32string chunk = utf32(part.substr(at, gap == std::string::npos ? std::string::npos : gap - at));
      const float rel = fit_rel(chunk, 470.0f - pen, 0.98f);
      TP(pen, y, chunk, colour, rel);
      if (gap == std::string::npos) break;
      at = part.find_first_not_of(' ', gap);
      pen += twp(chunk, rel) + kSpaceAdvance * static_cast<float>(at == std::string::npos ? 0 : at - gap);
    }
  };
  for (int line = 0; line < 4; ++line) {
    const std::string* row = lt.menu_text(0x801F46F0u + static_cast<u32>(entry * 4 + line) * 0x1Au, lang);
    if (!row || row->empty()) continue;
    std::string row_text = *row;
    const bool choice_line = entry >= 4 && entry <= 6 && line == 2;
    float x = box_dx + (choice_line ? 286.0f : 260.0f);
    if (scope && line == 0) row_text = import::u32_to_utf8(char_name(character)) + " " + trim(row_text), x = box_dx + 302;
    const u32 colour = scope && line == 2 && stand_in >= 0 ? ps1_colour(0x404040) : kName;
    size_t start = 0;
    for (int piece = 0; line + piece < 4 && start <= row_text.size(); ++piece) {
      const size_t end = std::min(row_text.find('\n', start), row_text.size());
      const std::string part = row_text.substr(start, end - start);
      spaced_line(x, text_dy + (choice_line ? 342.5f : 345.0f) + 18.0f * static_cast<float>(line + piece), part, colour);
      start = end + 1;
    }
  }
  switch (prompt) {
    case GridPrompt::RemoveAll: tri(box_dx + 290.0f + 80.0f * static_cast<float>(prompt_cur), 382, true); break;
    case GridPrompt::AutoAllocate:
    case GridPrompt::FillBlanks: tri(box_dx + 276, 344.0f + 36.0f * static_cast<float>(prompt_cur), true); break;
    case GridPrompt::Sort: tri(box_dx + 268, 365.0f + 18.0f * static_cast<float>(prompt_cur), true); break;
    default: break;
  }
}

}  // namespace oc::ui
