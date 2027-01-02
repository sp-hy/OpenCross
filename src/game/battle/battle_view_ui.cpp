// BattleView: the battle HUD and menus in both art modes - the party status panels, the command box (top menu and the HIT% chain menu),
// the element list with its slide machine and cast header, target selection (cursor, info window, camera hint), the Dopplegang creature
// list, the results panel and the debug auto player.
//
// Layout: the HUD is drawn on a 1280 x 960 canvas; PS1 draw coordinates map to canvas x * kPs1Px (4 per column) and y * kRowScale (960 / 216 per
// line). Battle text goes through btext(), which picks the font slot, multiplier and shrink rule of a PS1 text style.
#include "game/battle/battle_view.h"
#include "game/battle/battle_view_op.h"
#include "game/battle/battle_view_util.h"
#include "game/battle/hud_rules.h"
#include "game/battle/status_plates.h"

#include <SDL3/SDL_gamepad.h>
#include <SDL3/SDL_scancode.h>

#include <algorithm>
#include <bit>
#include <cstdlib>
#include <cmath>
#include <format>
#include <limits>

#include "core/element_icon.h"
#include "core/log.h"
#include "game/model_files.h"
#include "import/text.h"
#include "platform/config.h"
#include "platform/keymap.h"
#include "platform/pad_remap.h"
#include "render/texture.h"

namespace oc::game {

using namespace bv;

namespace {
// Canvas y per PS1 framebuffer row (the replay shows the rows in the battle picture's 224-row frame).
constexpr float kRowScale = kCanvasH / 216.0f;
// The party panels' PS1 x by how many members are present (their slots left to right), and their row.
constexpr float kPanelX[3][3] = {{172, 0, 0}, {140, 205, 0}, {108, 172, 236}};
constexpr float kPanelY = 164;

// The HP bars' fill colour by bhud::hp_bar_tone: green, yellow, orange, red.
u32 hp_bar_tone(int hp, int max_hp) {
  static const u32 kTone[4] = {col(40, 190, 60), col(240, 210, 0), col(255, 128, 0), col(220, 30, 0)};
  return kTone[bhud::hp_bar_tone(hp, max_hp)];
}

// Plate colour set of an element colour byte: 0..5 one colour, 6 every colour (0xFC, the rainbow set), -1 none.
int plate_colour_of(u8 colour_bit) {
  const int ci = data::colour_index_of_bit(colour_bit);
  return ci >= 0 ? ci : (colour_bit & 0xFC) == 0xFC ? 6 : -1;
}

// Stamina labels per language (JP has no translation row: the key itself in the JP font).
const char32_t* kStaLabel[6] = {U"Sta.", U"End.", U"Vig.", U"Asd.", U"Vit.", U"Sta."};
const char32_t* kOutLabel[6] = {U"Out.-", U"End.-", U"Vig.-", U"Asd.-", U"Vit.-", U"Out.－"};
// The innate label per language and its x nudge (y - 1 outside JP).
const char32_t* kInnateLabel[6] = {U"INNATE:", U"INNÉE :", U"INNATO:", U"NATURELL:", U"AFINIDAD:", U"属性:"};
constexpr float kInnateDx[6] = {-3, -1, -4, -16, -11, 11};
// The innate dot colour words in data::colour_name order (green white black red yellow blue).
constexpr u32 kInnateDot[6] = {0x00FF00, 0xFFFFFF, 0x733152, 0x0000FF, 0x00FFFF, 0xFF0000};
// The top command menu rows per language.
const char32_t* kCommand[6][4] = {{U"Attack", U"Element", U"Defend", U"Run Away"},
                                  {U"Attaquer", U"Élément", U"Défendre", U"Fuir"},
                                  {U"Attacco", U"Elemento", U"Difesa", U"Fuga"},
                                  {U"Angreifen", U"Element", U"Verteidigen", U"Fliehen"},
                                  {U"Atacar", U"Elementos", U"Defenderse", U"Escapar"},
                                  {U"攻撃", U"エレメント", U"防御", U"逃走"}};
const char32_t* kCommandCaptionJp[4] = {U"Attack", U"Element", U"Defend", U"RunAway"};
// Party swap's command row per language (an OpenCross command: no game text).
const char32_t* kSwapLabel[6] = {U"Swap", U"Échanger", U"Cambio", U"Wechseln", U"Cambiar", U"交代"};
constexpr int kSwapCommand = 4;
// A versus battle's End Turn row (an OpenCross command: no game text).
const char32_t* kEndTurnLabel[6] = {U"End Turn", U"Fin du tour", U"Fine turno", U"Zug beenden", U"Fin del turno", U"ターン終了"};
constexpr int kEndTurnCommand = 5;
// The command on top menu row `row`: 0 Attack, 1 Element, 2 Defend, 3 Run Away, kSwapCommand Swap, kEndTurnCommand End Turn. With party swap
// Swap is row 3, in a versus battle End Turn, so Run Away stays the last row.
int top_row_command(int row, bool swap, bool versus = false) {
  return (swap || versus) && row >= 3 ? (row == 3 ? (versus ? kEndTurnCommand : kSwapCommand) : 3) : row;
}
// A versus battle's outcome plate takes a confirm only after kVersusPlateHold seconds and closes by itself after kVersusPlateSeconds.
constexpr float kVersusPlateHold = 1.0f, kVersusPlateSeconds = 5.0f;
const char32_t* kHitCaption[6] = {U"HIT%", U"%RÉUS.", U"PREC.", U"TRF%", U"%ACIERTO", U"命中率"};
const char32_t* kCamNormal[6] = {U"NORMAL", U"NORMALE", U"NORMALE", U"NORMAL", U"NORMAL", U"NORMAL"};
const char32_t* kCamDynamic[6] = {U"DYNAMIC", U"DYNAMIQUE", U"DINAMICA", U"DYNAMISCH", U"DINÁMICO", U"DYNAMIC"};

// The HD text path remaps two PS1 colour words: dim 0x404040 -> 0x565656, white 0x808080 -> 0x8A8A8A.
u32 remap_text_colour(u32 colour) { return colour == 0x404040 ? 0x565656 : colour == 0x808080 ? 0x8A8A8A : colour; }

std::u32string digits_u32(int value) {
  std::string digits = std::to_string(value);
  return std::u32string(digits.begin(), digits.end());
}

// The HP digit colour word: orange at HP <= max / 4, red-orange at HP <= max / 8, else white.
u32 hp_colour(int hp, int max_hp) { return remap_text_colour(hp * 8 <= max_hp ? 0x3080u : hp * 4 <= max_hp ? 0x4080u : 0x808080u); }

// Element-list slide tables: x of the plates per step and the plate frame per step (3 = the steady plate, 4..10 = the slide frames). A 0 in
// the x table ends a run. Runs: 0 = out to the right (x 8 -> 331, 18 steps), 20 = in from the right (331 -> 8, 18), 40 = in from the left
// (-154 -> 8, 10), 60 = out to the left (8 -> -154, 10).
constexpr short kSlideX[72] = {8,    27,   46,   65,   84,   103,  122,  141,  160,  179,  198,  217, 236, 255, 274, 293, 312, 331, 0,    0,    331,  312, 293, 274,
                               255,  236,  217,  198,  179,  160,  141,  122,  103,  84,   65,   46,  27,  8,   0,   0,   -154, -136, -118, -100, -82, -64, -46, -28,
                               -10,  8,    0,    0,    0,    0,    0,    0,    0,    0,    0,    0,   8,   -10, -28, -46, -64, -82,  -100, -118, -136, -154, 0,  0};
constexpr unsigned char kSlideFrame[80] = {3, 3, 4, 4, 5, 5, 6, 6, 7, 7, 8, 8, 9, 9, 10, 10, 3, 3, 3, 3, 3, 3, 4, 4, 5, 5, 6, 6, 7, 7, 8, 8, 9, 9, 10, 10,
                                           3, 3, 3, 3, 7, 7, 6, 6, 5, 5, 4, 4, 3, 3, 3, 3, 3, 3, 3, 3, 3, 3, 3, 3, 7, 7, 6, 6, 5, 5, 4, 4, 3, 3, 3, 3, 3, 3, 3, 3, 3, 3, 3, 3};

// Element name plates: the plate set is the element colour (0..5 in data::colour_name order, 6 = the rainbow set for an all-colour element);
// -1 = no plate. The sprite index into eplate_ = used set offset + colour * 10 + frame - 1 (frames 1..3 steady, 4..10 the slide).
int plate_colour_of(const data::ElemRec& elem) {
  const int colour = data::colour_index_of_bit(elem.colour_bit());
  return colour >= 0 && colour < 6 ? colour : (elem.colour_bit() & 0xFC) == 0xFC ? 6 : -1;
}
size_t plate_index(bool used, int plate_colour, int frame) { return static_cast<size_t>((used ? 70 : 0) + plate_colour * 10 + frame - 1); }

// ---- element menu navigation ----
// A cell is a menu entry when it holds an element and is not locked / empty (`usable`); used cells stay selectable (greyed), the confirm
// refuses them.
bool elem_valid(const battle::Unit& unit, size_t elem_count, int level, int slot) {
  const int idx = level * data::kGridCols + slot;
  const int id = unit.cells[static_cast<size_t>(idx)] & 0x3FFF;
  return id != 0 && static_cast<size_t>(id) < elem_count && unit.usable[static_cast<size_t>(idx)];
}
// A level can be picked when it is not above the level gauge and holds a valid cell.
bool elem_level_ok(const battle::Unit& unit, size_t elem_count, int level) {
  if (level < 0 || level >= data::kGridRows || level > unit.gauge) return false;
  for (int slot = 0; slot < data::kGridCols; ++slot)
    if (elem_valid(unit, elem_count, level, slot)) return true;
  return false;
}
// The highest pickable level at or below the gauge, -1 if none.
int elem_open_level(const battle::Unit& unit, size_t elem_count) {
  for (int level = std::min(unit.gauge, data::kGridRows - 1); level >= 0; --level)
    if (elem_level_ok(unit, elem_count, level)) return level;
  return -1;
}
// From `slot` the first valid slot upward without wrap, else the first valid one below it.
int elem_near_slot(const battle::Unit& unit, size_t elem_count, int level, int slot) {
  for (int next = std::max(slot, 0); next < data::kGridCols; ++next)
    if (elem_valid(unit, elem_count, level, next)) return next;
  for (int next = std::min(slot, data::kGridCols) - 1; next >= 0; --next)
    if (elem_valid(unit, elem_count, level, next)) return next;
  return -1;
}
// The next / previous valid slot of the level over all ten slots with wrap (the cell itself after a full turn).
int elem_step_slot(const battle::Unit& unit, size_t elem_count, int level, int slot, int dir) {
  for (int k = 1; k <= data::kGridCols; ++k) {
    const int next = ((slot + dir * k) % data::kGridCols + data::kGridCols) % data::kGridCols;
    if (elem_valid(unit, elem_count, level, next)) return next;
  }
  return -1;
}
// The next / previous pickable level with wrap, -1 when there is none.
int elem_step_level(const battle::Unit& unit, size_t elem_count, int level, int dir) {
  for (int k = 1; k <= data::kGridRows; ++k) {
    const int next = ((level + dir * k) % data::kGridRows + data::kGridRows) % data::kGridRows;
    if (elem_level_ok(unit, elem_count, next)) return next;
  }
  return -1;
}
// The cell the menu opens on: the highest pickable level, slot 5 or the nearest valid one; -1 = the menu does not open.
int elem_open_cell(const battle::Unit& unit, size_t elem_count) {
  const int level = elem_open_level(unit, elem_count);
  if (level < 0) return -1;
  const int slot = elem_near_slot(unit, elem_count, level, 5);
  return slot < 0 ? -1 : level * data::kGridCols + slot;
}
// The list / header text: the name plus "%+d" of the cell's offset from the element's native level (clamped to 7; none for level-less
// elements).
std::string elem_label(const std::string& name, const data::ElemRec& elem, int row) {
  if (elem.level() == 0) return name;
  const int delta = row - (elem.level() - 1);
  if (delta == 0) return name;
  return name + std::format("{:+d}", std::min(std::abs(delta), 7) * (delta > 0 ? 1 : -1));
}
}  // namespace

// ------------------------------------------------------------------------------------------------------- battle text
BattleView::BtextFont BattleView::btext_font(int flags) const {
  namespace ft = ui::font;
  const int style = flags & 0xFF;
  const int lang = std::clamp(static_cast<int>(lang_), 0, 5);
  const bool jp = (flags & 0x10000) ? true : (flags & 0x20000) ? false : lang == 5;
  int slot = jp ? ft::kBattleJp : ft::kBattle;
  switch (style) {
    case 1: case 8: case 9: case 0x81: case 0x83: case 0x84: slot = jp ? ft::kKb : ft::kBn; break;
    case 0xA: slot = ft::kCh; break;
    case 0xB: slot = ft::kKb; break;
    default: break;
  }
  float mul = 1.0f;
  switch (style) {
    case 1: mul = jp ? 1.0f : 0.70f; break;
    case 3: case 9: case 0xB: case 0x86: mul = 0.65f; break;
    case 5: case 8: case 0x82: mul = 0.85f; break;
    default: break;
  }
  return {slot, mul, jp};
}

float BattleView::btext_width(int flags, const std::u32string& text) {
  namespace ft = ui::font;
  const BtextFont font = btext_font(flags);
  fonts_.prepare(font.slot, text);
  return fonts_.measure(font.slot, text, ft::slot(font.slot).scale * font.mul) / kPs1Px;
}

// One battle text entry at PS1 draw coordinates (x, y). `flags` = style | 0x10000 (JP font) | 0x20000 (non-JP font); without either bit the
// language decides. The style picks the font slot and the size multiplier; the canvas position is x * kPs1Px + the slot's x offset and
// y * kRowScale + the slot's y offset, both offsets scaled; then the style's own rule applies: a line loop (styles 1, 3, 0x83, 0xB8), a
// shrink to a width budget that moves the baseline by the lost height (0x80 54 px, 0x81 102 px centred, 0x85 86 px centred, 0x86 180 canvas
// px, 0x84 256 px or centred inside them). Style 0xB8 (the Dopplegang list) shrinks only its first entry, to 578 canvas px.
void BattleView::btext(int flags, const std::u32string& text, float x, float y, u32 colour) {
  namespace ft = ui::font;
  if (text.empty()) return;
  const int style = flags & 0xFF;
  if (fonts_.ps1()) {
    // Disc mode: the PS1 font at one font pixel per PS1 pixel, every line's glyph cells from the PS1 point; styles 0x81 / 0x85 centre on
    // x, 0x84 inside the 256 px from x; the multi-line styles keep their line pitch. No shrink.
    const float pitch = style == 1 ? 13.0f : style == 3 ? 7.0f : style == 0x83 || style == 0xB8 ? 16.0f : 0.0f;
    const int align = style == 0x81 || style == 0x84 || style == 0x85 ? ft::kCentre : ft::kLeft;
    const float pen_x = (style == 0x84 ? x + 128.0f : x) * kPs1Px;
    const ft::Ink ink{ft::col_k(colour, 31), render::pack_rgba(0, 0, 0), true, false};
    size_t begin = 0;
    for (float line_y = y;; line_y += pitch) {
      const size_t end = text.find(U'\n', begin);
      std::u32string line = text.substr(begin, end == std::u32string::npos ? std::u32string::npos : end - begin);
      fonts_.prepare(ft::kBattle, line);
      add_text_op(ft::kBattle, std::move(line), pen_x, line_y * kRowScale, ink, kPs1Px / render::TextBatch::kPs1PixelScale, align);
      if (end == std::u32string::npos) break;
      begin = end + 1;
    }
    return;
  }
  const BtextFont font = btext_font(flags);
  const bool jp = font.jp;
  int slot = font.slot;
  float mul = font.mul;
  float first_entry_dy = 0;
  if (style == 0xB8) {
    if (x == 0x40 && y == 0x38) {
      fonts_.prepare(slot, text);
      const float width = fonts_.measure(slot, text, 1.0f);
      if (width > 578.0f) mul = 578.0f / width, first_entry_dy = text.size() < 9 ? 1.0f : 2.0f;
    }
    slot = jp ? ft::kKb : ft::kBn;
  }
  const ft::SlotInfo& slot_info = ft::slot(slot);
  fonts_.prepare(slot, text);
  float scale = slot_info.scale * mul;
  float canvas_x = x * kPs1Px + slot_info.off_x * scale, canvas_y = (y + first_entry_dy) * kRowScale + slot_info.off_y * scale;
  const float baseline_shrink = jp ? 32.0f : 28.0f;
  // Font em in px.
  const float em = static_cast<float>(slot_info.size) * 96.0f / 72.0f;
  auto push = [&](std::u32string segment, float px, float py, const ft::Ink& ink, float text_scale, int align) {
    add_text_op(slot, std::move(segment), px, py, ink, text_scale, align);
  };
  auto lines = [&](float pitch, const ft::Ink& ink) {
    size_t begin = 0;
    for (float line_y = canvas_y;; line_y += pitch) {
      const size_t end = text.find(U'\n', begin);
      push(text.substr(begin, end == std::u32string::npos ? std::u32string::npos : end - begin), canvas_x, line_y, ink, scale, 0);
      if (end == std::u32string::npos) break;
      begin = end + 1;
    }
  };
  switch (style) {
    case 1:
      if (!jp) canvas_y += 4;
      lines(13 * kRowScale, ft::h2(colour, 31, 1));
      break;
    case 2: push(text, canvas_x, canvas_y, ft::h1(colour, 31, 5), scale, 0); break;
    case 3:
      if (text.find(U'\n') != std::u32string::npos) canvas_y -= 4 * kRowScale;
      lines(7 * kRowScale, ft::h2(colour, 31, 1));
      break;
    case 4: push(text, canvas_x, canvas_y, ft::h2(colour, 0x18, 2), scale, 0); break;
    case 8: case 9: push(text, canvas_x, canvas_y, ft::h1(colour, 31, 1), scale, 0); break;
    case 0xA: push(text, canvas_x, canvas_y, {render::pack_rgba(232, 232, 232, 128), render::pack_rgba(33, 33, 33, 128), false, true}, scale, 2); break;
    case 0xB: push(text, canvas_x, canvas_y, ft::h1(colour, 0x10, 1), scale, 0); break;
    case 0x80: {
      const float width_px = fonts_.measure(slot, text, scale) / kPs1Px;
      if (width_px > 54.0f) {
        scale *= 54.0f / width_px;
        canvas_y += baseline_shrink - baseline_shrink * 54.0f / width_px;
      }
      push(text, canvas_x, canvas_y, ft::h1(colour, 31, 4), scale, 0);
      break;
    }
    case 0x81: {
      const float width = fonts_.measure(slot, text, scale);
      const float shrink = width > 0 ? std::min(1.0f, 102.0f * kPs1Px / width) : 1.0f;
      scale *= shrink;
      canvas_y += (1.0f - shrink) * em * 0.5f;
      push(text, canvas_x, canvas_y, ft::h1(colour, 31, 1), scale, 1);
      break;
    }
    case 0x85: {
      const float width = fonts_.measure(slot, text, scale);
      if (width > 86.0f * kPs1Px) {
        const float shrink = 86.0f * kPs1Px / width;
        scale *= shrink;
        canvas_y += (1.0f - shrink) * baseline_shrink * 0.5f;
      }
      push(text, canvas_x, canvas_y, ft::h1(colour, 31, 1), scale, 1);
      break;
    }
    case 0x86: {
      const float width = fonts_.measure(slot, text, scale);
      const float shrink = width > 0 ? std::min(1.0f, 180.0f / width) : 1.0f;
      canvas_y += (1.0f - shrink) * em * 0.25f;
      scale *= shrink;
      push(text, canvas_x, canvas_y, ft::h2(colour, 31, 4), scale, 0);
      break;
    }
    case 0x83: case 0xB8: lines(16 * kRowScale, ft::h1(colour, 31, 4)); break;
    case 0x84: {
      const float width_px = std::floor(fonts_.measure(slot, text, scale) / kPs1Px);
      if (width_px > 256.0f) {
        const float shrink = 256.0f / width_px;
        canvas_y += (1.0f - shrink) * em * 0.5f;
        scale *= shrink;
      } else {
        canvas_x += (256.0f - width_px) * 0.5f * kPs1Px;
      }
      push(text, canvas_x, canvas_y, ft::h1(colour, 31, 1), scale, 0);
      break;
    }
    default: push(text, canvas_x, canvas_y, ft::h3(colour, style == 0x82 ? 0x319F : 0x6319, 3), scale, 0); break;
  }
}

std::u32string BattleView::xlat(const char* jp, const char32_t* fallback) {
  if (const import::TextTable* table = lang_tables_.table("cmnmes"))
    if (const std::string* row = table->get(std::string_view(jp), lang_); row && !row->empty()) return import::utf8_to_u32(*row);
  return lang_ == import::Lang::Jp ? import::utf8_to_u32(jp) : std::u32string(fallback);
}

std::string BattleView::element_name(int id) {
  if (const std::string* row = lang_tables_.sysmes((0x17u << 16) | static_cast<u32>(id), lang_); row && !row->empty()) return *row;
  return tables_->element_name(id);
}

// ---------------------------------------------------------------------------------------------- waku art preparation
// The party panel art (the subtractive base and the flash frame, 64 x 48 PS1 px at 4x) is drawn through a bilinear sampler, and the files
// have two defects that would show: their transparent texels carry RGB 255 (base) or 0 (frame), which a bilinear edge sample mixes in (the base
// is a subtract draw whose source alpha is no blend factor: a black rim round the panel), and the two chamfered corners are a binary staircase.
// Base (frame = false): the mask is eroded one texel, the chamfer line of each corner is fitted from the mask and rebuilt with 4 x 4
// supersampled coverage one texel inside the line, and RGB := grey * coverage (premultiplied, empty = 0). Frame (frame = true): the empty
// texels take the nearest frame colour (two dilation passes) and the staircase band along each chamfer gets a premultiplied 3 x 3 tent blur.
void battle_waku_prepare(render::DecodedImage& img, bool frame) {
  const int w = static_cast<int>(img.width), h = static_cast<int>(img.height);
  if (w < 32 || h < 32 || img.rgba.size() < static_cast<size_t>(w) * static_cast<size_t>(h) * 4) return;
  auto at = [&](int x, int y) { return (static_cast<size_t>(y) * static_cast<size_t>(w) + static_cast<size_t>(x)) * 4; };
  auto ix = [&](int x, int y) { return static_cast<size_t>(y) * static_cast<size_t>(w) + static_cast<size_t>(x); };
  std::vector<u8> opaque(static_cast<size_t>(w) * static_cast<size_t>(h), 0);
  auto opaque_at = [&](int x, int y) -> bool { return x >= 0 && y >= 0 && x < w && y < h && opaque[ix(x, y)] != 0; };
  int x0 = w, x1 = -1, y0 = h, y1 = -1;
  for (int y = 0; y < h; ++y)
    for (int x = 0; x < w; ++x)
      if (img.rgba[at(x, y) + 3] > 127) {
        opaque[ix(x, y)] = 1;
        x0 = std::min(x0, x), x1 = std::max(x1, x), y0 = std::min(y0, y), y1 = std::max(y1, y);
      }
  if (x1 < x0 + 16 || y1 < y0 + 16) return;
  // Fitted chamfer lines x = offset + slope * y (texel units), one per corner whose end rows are shorter than the box.
  struct Diag {
    bool ok = false, right = false, bottom = false;
    double offset = 0, slope = 0, norm = 1, sign = 1;
  };
  Diag diags[4];
  const double cx = 0.5 * (x0 + x1 + 1), cy = 0.5 * (y0 + y1 + 1);
  for (int k = 0; k < 4; ++k) {
    const bool right = (k & 1) != 0, bottom = (k & 2) != 0;
    double sum_y = 0, sum_x = 0, sum_yy = 0, sum_xy = 0;
    int count = 0;
    for (int row = 0; row < (y1 - y0) / 2; ++row) {
      const int y = bottom ? y1 - row : y0 + row;
      // The row's boundary on the corner's side, a texel edge.
      int edge_x = -1;
      if (right) {
        for (int x = x1; x >= x0; --x)
          if (opaque_at(x, y)) { edge_x = x + 1; break; }
      } else {
        for (int x = x0; x <= x1; ++x)
          if (opaque_at(x, y)) { edge_x = x; break; }
      }
      // The full width again: the diagonal is over.
      if (edge_x < 0 || (right ? edge_x >= x1 + 1 : edge_x <= x0)) break;
      const double yc = y + 0.5;
      sum_x += edge_x, sum_y += yc, sum_yy += yc * yc, sum_xy += edge_x * yc;
      ++count;
    }
    if (count < 8) continue;
    const double den = count * sum_yy - sum_y * sum_y;
    if (std::fabs(den) < 1e-6) continue;
    Diag& diag = diags[k];
    diag.slope = (count * sum_xy - sum_x * sum_y) / den;
    diag.offset = (sum_x - diag.slope * sum_y) / count;
    diag.norm = std::sqrt(1.0 + diag.slope * diag.slope);
    diag.right = right;
    diag.bottom = bottom;
    diag.sign = (cx - diag.slope * cy - diag.offset) >= 0 ? 1.0 : -1.0;
    diag.ok = true;
  }
  // Signed distance to the diagonal, > 0 on the panel's side.
  auto dist = [&](const Diag& diag, double x, double y) { return diag.sign * (x - diag.slope * y - diag.offset) / diag.norm; };
  auto in_quadrant = [&](const Diag& diag, int x, int y) {
    return (diag.right ? x + 0.5 >= cx : x + 0.5 < cx) && (diag.bottom ? y + 0.5 >= cy : y + 0.5 < cy);
  };

  if (!frame) {
    std::vector<float> coverage(static_cast<size_t>(w) * static_cast<size_t>(h), 0.0f);
    for (int y = 0; y < h; ++y)
      for (int x = 0; x < w; ++x)
        if (opaque_at(x, y) && opaque_at(x - 1, y) && opaque_at(x + 1, y) && opaque_at(x, y - 1) && opaque_at(x, y + 1)) coverage[ix(x, y)] = 1.0f;
    for (const Diag& diag : diags) {
      if (!diag.ok) continue;
      for (int y = y0 + 1; y < y1; ++y)
        for (int x = x0 + 1; x < x1; ++x) {
          if (!in_quadrant(diag, x, y) || dist(diag, x + 0.5, y + 0.5) > 14.0) continue;
          int hit = 0;
          for (int j = 0; j < 4; ++j)
            for (int i = 0; i < 4; ++i)
              if (dist(diag, x + (i + 0.5) / 4.0, y + (j + 0.5) / 4.0) >= 1.0) ++hit;
          coverage[ix(x, y)] = static_cast<float>(hit) / 16.0f;
        }
    }
    for (int y = 0; y < h; ++y)
      for (int x = 0; x < w; ++x) {
        u8* texel = &img.rgba[at(x, y)];
        const float cover = coverage[ix(x, y)];
        for (int k = 0; k < 3; ++k) texel[k] = static_cast<u8>(std::lround((opaque_at(x, y) ? static_cast<float>(texel[k]) : 153.0f) * cover));
        texel[3] = cover > 0.0f ? static_cast<u8>(std::max(1L, std::lround(cover * 255.0f))) : 0;
      }
    return;
  }

  std::vector<u8> good = opaque;
  for (int pass = 0; pass < 2; ++pass) {
    const std::vector<u8> src = img.rgba, good_src = good;
    for (int y = 0; y < h; ++y)
      for (int x = 0; x < w; ++x) {
        if (good_src[ix(x, y)]) continue;
        int sum[3] = {0, 0, 0}, count = 0;
        for (int dy = -1; dy <= 1; ++dy)
          for (int dx = -1; dx <= 1; ++dx) {
            const int xx = x + dx, yy = y + dy;
            if (xx < 0 || yy < 0 || xx >= w || yy >= h || !good_src[ix(xx, yy)]) continue;
            for (int k = 0; k < 3; ++k) sum[k] += src[at(xx, yy) + static_cast<size_t>(k)];
            ++count;
          }
        if (count == 0) continue;
        for (int k = 0; k < 3; ++k) img.rgba[at(x, y) + static_cast<size_t>(k)] = static_cast<u8>(sum[k] / count);
        good[ix(x, y)] = 1;
      }
  }
  const std::vector<u8> src = img.rgba;
  static const int kTent[3][3] = {{1, 2, 1}, {2, 4, 2}, {1, 2, 1}};
  // The staircase texels: a 3 x 3 neighbourhood of the alpha mask that is neither constant down its columns (a horizontal edge) nor along its
  // rows (a vertical edge), plus one texel round them; straight bands stay crisp.
  std::vector<u8> stair(static_cast<size_t>(w) * static_cast<size_t>(h), 0);
  for (int y = 1; y < h - 1; ++y)
    for (int x = 1; x < w - 1; ++x) {
      bool vert = true, horz = true;
      for (int j = 0; j < 3; ++j)
        for (int i = 0; i < 3; ++i) {
          if (opaque_at(x - 1 + i, y - 1 + j) != opaque_at(x - 1 + i, y - 1)) vert = false;
          if (opaque_at(x - 1 + i, y - 1 + j) != opaque_at(x - 1, y - 1 + j)) horz = false;
        }
      if (!vert && !horz) stair[ix(x, y)] = 1;
    }
  const std::vector<u8> stair0 = stair;
  for (int y = 1; y < h - 1; ++y)
    for (int x = 1; x < w - 1; ++x)
      if (!stair0[ix(x, y)])
        for (int dy = -1; dy <= 1; ++dy)
          for (int dx = -1; dx <= 1; ++dx)
            if (stair0[ix(x + dx, y + dy)]) stair[ix(x, y)] = 1;
  for (const Diag& diag : diags) {
    if (!diag.ok) continue;
    for (int y = y0; y <= y1; ++y)
      for (int x = x0; x <= x1; ++x) {
        if (!in_quadrant(diag, x, y) || !stair[ix(x, y)] || std::fabs(dist(diag, x + 0.5, y + 0.5)) > 14.0) continue;
        double alpha_sum = 0, rgb_sum[3] = {0, 0, 0};
        for (int dy = -1; dy <= 1; ++dy)
          for (int dx = -1; dx <= 1; ++dx) {
            const int xx = std::clamp(x + dx, 0, w - 1), yy = std::clamp(y + dy, 0, h - 1);
            const double weight = kTent[dy + 1][dx + 1] * (src[at(xx, yy) + 3] / 255.0);
            alpha_sum += weight;
            for (int k = 0; k < 3; ++k) rgb_sum[k] += weight * src[at(xx, yy) + static_cast<size_t>(k)];
          }
        u8* texel = &img.rgba[at(x, y)];
        if (alpha_sum > 0.0)
          for (int k = 0; k < 3; ++k) texel[k] = static_cast<u8>(std::lround(rgb_sum[k] / alpha_sum));
        texel[3] = static_cast<u8>(std::lround(std::min(1.0, alpha_sum / 16.0) * 255.0));
      }
  }
}

// ------------------------------------------------------------------------------------------------------ party panels
// One status panel per present party member at PS1 (x, 164), x from a table by party size, the same art in both modes:
//  * waku: the subtractive base under the frame (the active frame blinks while the PC is choosing), 64 x 48 px at (x, 163); a unit with a
//    colour status (hi bits 0..5; the lowest set bit when there are several) gets that colour's corner triangle over the frame;
//  * name (style 0x80, shrunk to 54 px) at (x + 4, y + 2); the element level digit (style 4) at (x + 9, y + 12) and "Lv" (style 5) at
//    (x + 4, y + 18) in green;
//  * HP: current right-aligned in three 8 px slots from x + 4, "/" at x + 28, max from x + 36, at y + 26 (style 4), the digits in the HP
//    colour;
//  * stamina: the "Sta." label and tens / "." / units digits at x + 42 / 47 / 52 (a hundreds digit at x + 30 shifts them 5 right), style 5;
//    negative stamina shows "Out.-" and the magnitude in style 0x82 (red). The text row sits at y + 37 (JP) / y + 37.8 so it does not cut into
//    the bar: a black 52 x 4 frame at (x + 8, y + 35) with a black 50 x 2 track and the fill of bhud::stamina_fill;
//  * grid: one 5 x 3 cell sprite per occupied unlocked cell at (x + 18 + 4 level, y + 6 + 2 slot): the gauge level blinks between the two
//    cell sprites, levels below it take the first, above it the second;
//  * status icons: one 6 x 5 icon per status group the unit's status word meets, packed left to right from (x + 6, y - 8).
void BattleView::build_party_panels() {
  if (ps1_hud_) {
    ps1_party_panels();
    return;
  }
  int count = 0;
  for (int i = 0; i < battle::kPcSlots; ++i) count += bunit(i).present ? 1 : 0;
  if (count == 0) return;
  const float py = kPanelY;
  constexpr u32 kLvGreen = 0x408040;
  const int lang = std::clamp(static_cast<int>(lang_), 0, 5);
  const bool jp = lang == 5;
  int placed = 0;
  for (int i = 0; i < battle::kPcSlots; ++i) {
    const battle::Unit& unit = bunit(i);
    if (!unit.present) continue;
    const float px = kPanelX[std::min(count, 3) - 1][std::min(placed++, 2)];
    const Visual& visual = vis_[static_cast<size_t>(i)];
    const bool choosing = i == active_pc_ && (ui_ == Ui::Top || ui_ == Ui::Chain || ui_ == Ui::Element || ui_ == Ui::Target || ui_ == Ui::Dopple || ui_ == Ui::Swap);
    const bool blink = choosing && (tick_count_ & 0x1F) > 15;
    // [Game] PartyHpBars: the panel grows up by kHpBarLift rows and its upper part (name, level, grid, status icons) goes up with it.
    const float lift = party_hp_bars_ ? kHpBarLift : 0.0f, upper = py - lift;
    const float waku_x = px * kPs1Px, waku_y = (py - 1) * kRowScale, waku_w = 64 * kPs1Px, waku_h = 48 * kRowScale;
    const size_t frame_from = op_count();
    add_img(hud_[kHWakuBase], waku_x, waku_y, waku_w, waku_h, 0, 0, 1, 1, 0xFFFFFFFFu, 3);
    add_img(blink ? hud_[kHWakuAct] : hud_[kHWaku], waku_x, waku_y, waku_w, waku_h);
    if (unit.hi & 0x3Fu) add_img(hud_[kHWakuColour + static_cast<size_t>(std::countr_zero(unit.hi & 0x3Fu))], waku_x, waku_y, waku_w, waku_h);
    stretch_panel_frame(frame_from, py, lift);
    btext(0x80, import::utf8_to_u32(unit.name), px + 4, upper + 2, 0x8A8A8A);
    btext(4, digits_u32(std::clamp(unit.gauge + 1, 0, 9)), px + 9, upper + 12, kLvGreen);
    btext(5, U"Lv", px + 4 - (lang == 1 || lang == 2 ? 1.0f : 0.0f), upper + 18, kLvGreen);
    if (party_hp_bars_) add_party_hp_bar(i, px, py);

    const int hp = std::clamp(static_cast<int>(std::lround(visual.hp_disp)), 0, 999);
    const u32 hp_col = hp_colour(hp, unit.max_hp);
    const std::u32string cur_digits = digits_u32(hp), max_digits = digits_u32(std::clamp(unit.max_hp, 0, 999));
    for (size_t k = 0; k < cur_digits.size() && k < 3; ++k)
      btext(4, cur_digits.substr(k, 1), px + 4 + 8.0f * static_cast<float>(3 - cur_digits.size() + k), py + 26, hp_col);
    btext(4, U"/", px + 28, py + 26, 0x8A8A8A);
    build_panel_labels(i, px, py);
    for (size_t k = 0; k < max_digits.size() && k < 3; ++k) btext(4, max_digits.substr(k, 1), px + 36 + 8.0f * static_cast<float>(k), py + 26, 0x8A8A8A);

    const bool out = unit.stamina < 0;
    const int stamina = std::min(std::abs(unit.stamina), 999);
    add_stamina_bar(i, px, py);
    const float text_y = jp ? py + 38.5f : py + 37.8f;
    btext(out ? (jp ? 0x10082 : 0x82) : (jp ? 0x10005 : 5), out ? kOutLabel[lang] : kStaLabel[lang], out ? px + 22 : px + 26, text_y, 0x8A8A8A);
    const int digit_style = out ? 0x82 : 5;
    float digit_x = px + 42;
    if (stamina >= 100) {
      btext(digit_style, digits_u32(stamina / 100), px + 30, text_y, 0x8A8A8A);
      digit_x += 5;
    }
    btext(digit_style, digits_u32((stamina / 10) % 10), digit_x, text_y, 0x8A8A8A);
    btext(digit_style, U".", digit_x + 5, text_y, 0x8A8A8A);
    btext(digit_style, digits_u32(stamina % 10), digit_x + 10, text_y, 0x8A8A8A);

    for (int row = 0; row < data::kGridRows; ++row)
      for (int slot = 0; slot < data::kGridCols; ++slot) {
        const size_t idx = static_cast<size_t>(row * data::kGridCols + slot);
        if ((unit.cells[idx] & 0x3FFF) == 0 || !unit.usable[idx]) continue;
        const int gauge_state = unit.gauge < 0 ? 2 : row == unit.gauge ? 1 : row < unit.gauge ? 3 : 2;
        const bool first = gauge_state == 3 || (gauge_state == 1 && (tick_count_ & 0x3F) < 32);
        const float cell_x = (px + 18 + 4.0f * static_cast<float>(row)) * kPs1Px, cell_y = (upper + 6 + 2.0f * static_cast<float>(slot)) * kRowScale;
        add_img(first ? hud_[kHGg1] : hud_[kHGg2], cell_x, cell_y, 5 * kPs1Px, 3 * kRowScale);
      }
    static constexpr u32 kIconMask[6] = {0x00B00008u, 0x00000B01u, 0xB0000020u, 0x0B000010u, 0x0000F000u, 0x000F0000u};
    const u32 status = visual.status_shown & 0xBBBFFB39u;
    int icon_count = 0;
    for (int k = 0; k < 6 && status; ++k) {
      if (!(status & kIconMask[k])) continue;
      const float u0 = 0.0075f + 0.3f * static_cast<float>(k % 3), v0 = 0.0075f + 0.3125f * static_cast<float>(k / 3);
      add_img(hud_[kHStatus], (px + 6 + 8.0f * static_cast<float>(icon_count++)) * kPs1Px, (upper - 8) * kRowScale, 6 * kPs1Px, 5 * kRowScale, u0, v0, u0 + 0.285f, v0 + 0.2975f);
    }
  }
}

// Status plates (status_plates.h), the same art in both modes: the colour triangle is a 3 x 6 PS1 px cell of battle_34.png's bottom row
// (12 x 24 texels from texel row 40), the name the status's cmnmes text in style 2 (the JP font in Japanese), colour 0x757575.
void BattleView::build_status_plates(int unit_index, bool right) {
  if (unit_index < 0 || unit_index >= battle::kUnits) return;
  build_status_plate_column(bunit(unit_index).lo, right);
}

// ------------------------------------------------------------------------------------------------------- floating text
namespace {

// A glyph's ink box in its own texels: of its outline ring (G, which holds the fill) or of its fill alone (R); invalid for no glyph or no
// ink.
struct InkBox {
  float x0 = 1e9f, x1 = -1e9f, y0 = 1e9f, y1 = -1e9f;
  bool valid() const { return x1 > x0 && y1 > y0; }
};

InkBox ink_box(const import::SpriteFont& font, const import::SfGlyph* glyph, bool fill_only = false) {
  InkBox box;
  if (!glyph) return box;
  for (int y = 0; y < glyph->height(); ++y)
    for (int x = 0; x < glyph->width(); ++x) {
      u8 texel[4];
      if (!font.texel(static_cast<u32>(glyph->left + x), static_cast<u32>(glyph->top + y), texel) || texel[fill_only ? 0 : 1] * texel[3] < 16 * 255)
        continue;
      box.x0 = std::min(box.x0, static_cast<float>(x));
      box.x1 = std::max(box.x1, static_cast<float>(x + 1));
      box.y0 = std::min(box.y0, static_cast<float>(y));
      box.y1 = std::max(box.y1, static_cast<float>(y + 1));
    }
  return box;
}

}  // namespace

void BattleView::init_label_art(const vfs::Vfs& vfs, int miss_top, int miss_bottom, int miss_width) {
  namespace ft = ui::font;
  label_scale_ = 0;
  const bool jp = lang_ == import::Lang::Jp;
  label_font_ = ft::load(vfs, ft::member(jp ? ft::kKb : ft::kBn, false));
  label_spare_ = jp ? nullptr : ft::load(vfs, ft::member(ft::kKb, false));
  if (!label_font_) return;
  // The triangles' size: the face's lowercase x over the triangle's height (fills: both get the face's ring width around them). The ring
  // width: how far the x's ring reaches past its fill, the mean of the four sides.
  const InkBox x_ring = ink_box(*label_font_, label_font_->find(U'x')), x_fill = ink_box(*label_font_, label_font_->find(U'x'), true);
  float ring_width = 0;
  if (x_ring.valid() && x_fill.valid()) ring_width = 0.25f * ((x_fill.x0 - x_ring.x0) + (x_ring.x1 - x_fill.x1) + (x_fill.y0 - x_ring.y0) + (x_ring.y1 - x_fill.y1));
  if (const import::SpriteFont* mark_font = jp ? label_font_.get() : label_spare_.get()) {
    const InkBox mark_fill = ink_box(*mark_font, mark_font->find(U'▲'), true);
    if (x_fill.valid() && mark_fill.valid()) label_mark_scale_ = (x_fill.y1 - x_fill.y0) / (mark_fill.y1 - mark_fill.y0);
  }
  // The face's "miss!": the ink box of its outline ring (G, fill included) from the pen and the line top, in font texels.
  float left = 1e9f, right = -1e9f, top = 1e9f, bottom = -1e9f, pen = 0;
  for (const char32_t ch : std::u32string_view(U"miss!")) {
    const import::SfGlyph* glyph = label_font_->find(ch);
    if (!glyph) return;
    pen += glyph->x_offset;
    for (int y = 0; y < glyph->height(); ++y)
      for (int x = 0; x < glyph->width(); ++x) {
        u8 texel[4];
        if (!label_font_->texel(static_cast<u32>(glyph->left + x), static_cast<u32>(glyph->top + y), texel) || texel[1] * texel[3] < 16 * 255) continue;
        left = std::min(left, pen + static_cast<float>(x));
        right = std::max(right, pen + static_cast<float>(x + 1));
        top = std::min(top, glyph->y_offset + static_cast<float>(y));
        bottom = std::max(bottom, glyph->y_offset + static_cast<float>(y + 1));
      }
    pen += static_cast<float>(glyph->width()) + glyph->x_advance;
  }
  if (right <= left) return;
  label_scale_ = static_cast<float>(miss_width) / (right - left);
  label_top_ = static_cast<float>(kLabelMargin + miss_top) - top * label_scale_;
  label_mark_mid_ = 0.5f * (top + bottom);
  label_ring_ = ring_width * label_scale_;
  log::debug("battle: label scale {:.4f} (sheet miss! {} x {} texels, face {:.0f} x {:.0f})", label_scale_, miss_width, miss_bottom - miss_top + 1,
             right - left, bottom - top);
  if (!label_atlas_.set) {
    const std::vector<u8> clear(static_cast<size_t>(kLabelAtlasW) * kLabelSlotH * kLabelSlots * 4, 0);
    if (label_atlas_.tex.create(*ctx_, kLabelAtlasW, kLabelSlotH * kLabelSlots, render::TextureFormat::Rgba8, clear.data())) {
      label_atlas_.set = render::TexRef(label_atlas_.tex, linear_);
      label_atlas_.w = static_cast<float>(kLabelAtlasW);
      label_atlas_.h = static_cast<float>(kLabelSlotH * kLabelSlots);
    }
  }
}

int BattleView::bake_label(const std::u32string& text, u32 colour, float& width) {
  if (!label_font_ || !label_atlas_.set || label_scale_ <= 0) return -1;
  int slot = 0;
  while (slot < kLabelSlots && label_used_[static_cast<size_t>(slot)]) ++slot;
  if (slot == kLabelSlots) return -1;
  struct Placed {
    const import::SpriteFont* font;
    const import::SfGlyph* glyph;
    // The glyph box's left and top in the line (font texels); glyph texels -> font texels.
    float x, y;
    float size;
    u32 colour;
  };
  std::vector<Placed> placed;
  float pen = 0, left = 1e9f, right = -1e9f;
  u32 current = colour;
  for (const char32_t ch : text) {
    if (bfloat::is_mark(ch)) {
      current = ch >= bfloat::kColourMark ? bfloat::kColourRgb[static_cast<size_t>(ch - bfloat::kColourMark)]
                                          : tone_colour(static_cast<int>(ch - bfloat::kToneMark));
      continue;
    }
    const import::SpriteFont* font = label_font_.get();
    const import::SfGlyph* glyph = font->find(static_cast<u32>(ch));
    if (!glyph && label_spare_ && (glyph = label_spare_->find(static_cast<u32>(ch)))) font = label_spare_.get();
    if (!glyph) glyph = font->find_or_default(static_cast<u32>(ch));
    if (!glyph) continue;
    const bool triangle = bfloat::is_triangle(ch);
    const float size = triangle ? label_mark_scale_ : 1.0f;
    pen += glyph->x_offset * size;
    if (glyph->width() > 0 && glyph->height() > 0) {
      float top = glyph->y_offset;
      if (triangle)
        if (const InkBox ink = ink_box(*font, glyph); ink.valid()) top = label_mark_mid_ - 0.5f * (ink.y0 + ink.y1) * size;
      placed.push_back({font, glyph, pen, top, size, current});
      left = std::min(left, pen);
      right = std::max(right, pen + static_cast<float>(glyph->width()) * size);
    }
    pen += (static_cast<float>(glyph->width()) + glyph->x_advance) * size;
  }
  if (placed.empty()) return -1;
  const float scale = label_scale_;
  constexpr int kPad = 4, kSub = 3;
  const int w = std::min(kLabelAtlasW, static_cast<int>(std::ceil((right - left) * scale)) + 2 * kPad);
  // Per atlas texel: the fill (R) and outline ring (G) coverage, the mean of kSub x kSub samples, and the fill's colour; overlapping
  // glyphs keep the larger.
  std::vector<float> fill(static_cast<size_t>(w) * kLabelSlotH), ring(fill.size()), mark_fill(fill.size());
  std::vector<u32> fill_colour(fill.size(), colour);
  for (const Placed& item : placed) {
    const import::SfGlyph& glyph = *item.glyph;
    const import::SpriteFont& font = *item.font;
    const int x0 = std::max(0, static_cast<int>(std::floor((item.x - left) * scale)) + kPad - 1);
    const int x1 = std::min(w, static_cast<int>(std::ceil((item.x + static_cast<float>(glyph.width()) * item.size - left) * scale)) + kPad + 1);
    const int y0 = std::max(0, static_cast<int>(std::floor(label_top_ + item.y * scale)) - 1);
    const int y1 = std::min(kLabelSlotH, static_cast<int>(std::ceil(label_top_ + (item.y + static_cast<float>(glyph.height()) * item.size) * scale)) + 1);
    for (int oy = y0; oy < y1; ++oy)
      for (int ox = x0; ox < x1; ++ox) {
        float fill_sum = 0, ring_sum = 0;
        for (int sy = 0; sy < kSub; ++sy)
          for (int sx = 0; sx < kSub; ++sx) {
            const float fx = ((static_cast<float>(ox - kPad) + (static_cast<float>(sx) + 0.5f) / kSub) / scale + left - item.x) / item.size;
            const float fy = ((static_cast<float>(oy) + (static_cast<float>(sy) + 0.5f) / kSub - label_top_) / scale - item.y) / item.size;
            if (fx < 0 || fy < 0 || fx >= static_cast<float>(glyph.width()) || fy >= static_cast<float>(glyph.height())) continue;
            u8 texel[4];
            if (!font.texel(static_cast<u32>(glyph.left + static_cast<int>(fx)), static_cast<u32>(glyph.top + static_cast<int>(fy)), texel)) continue;
            fill_sum += static_cast<float>(texel[0] * texel[3]) / (255.0f * 255.0f);
            ring_sum += static_cast<float>(texel[1] * texel[3]) / (255.0f * 255.0f);
          }
        const size_t index = static_cast<size_t>(oy) * static_cast<size_t>(w) + static_cast<size_t>(ox);
        if (fill_sum / (kSub * kSub) > fill[index]) {
          fill[index] = fill_sum / (kSub * kSub);
          fill_colour[index] = item.colour;
        }
        if (item.size != 1.0f) mark_fill[index] = std::max(mark_fill[index], fill_sum / (kSub * kSub));
        else ring[index] = std::max(ring[index], ring_sum / (kSub * kSub));
      }
  }
  // A resized glyph (a triangle) would shrink its ring with it: its ring is its fill grown by the face's own ring width instead, so it
  // matches the letters' (and the numbers') outline.
  if (std::any_of(mark_fill.begin(), mark_fill.end(), [](float v) { return v > 0; })) {
    const float radius = label_ring_;
    const int reach = static_cast<int>(std::ceil(radius)) + 1;
    for (int oy = 0; oy < kLabelSlotH; ++oy)
      for (int ox = 0; ox < w; ++ox) {
        float best = 0;
        for (int dy = -reach; dy <= reach; ++dy)
          for (int dx = -reach; dx <= reach; ++dx) {
            const int nx = ox + dx, ny = oy + dy;
            if (nx < 0 || ny < 0 || nx >= w || ny >= kLabelSlotH) continue;
            const float edge = std::clamp(radius + 0.5f - std::sqrt(static_cast<float>(dx * dx + dy * dy)), 0.0f, 1.0f);
            best = std::max(best, edge * mark_fill[static_cast<size_t>(ny) * static_cast<size_t>(w) + static_cast<size_t>(nx)]);
          }
        float& out = ring[static_cast<size_t>(oy) * static_cast<size_t>(w) + static_cast<size_t>(ox)];
        out = std::max(out, best);
      }
  }
  // The sheet's ring is about kGrowX texels wider than the face's at this scale beside a stroke and kGrowY above and below it: the ring
  // grows outward (an ellipse of those radii), behind the fill, so the letters keep their weight.
  constexpr int kGrowX = 2, kGrowY = 1;
  std::vector<float> grown(ring.size());
  for (int oy = 0; oy < kLabelSlotH; ++oy)
    for (int ox = 0; ox < w; ++ox) {
      float best = 0;
      for (int dy = -kGrowY; dy <= kGrowY; ++dy)
        for (int dx = -kGrowX; dx <= kGrowX; ++dx) {
          const int nx = ox + dx, ny = oy + dy;
          if (dx * dx * kGrowY * kGrowY + dy * dy * kGrowX * kGrowX > kGrowX * kGrowX * kGrowY * kGrowY || nx < 0 || ny < 0 || nx >= w ||
              ny >= kLabelSlotH)
            continue;
          best = std::max(best, ring[static_cast<size_t>(ny) * static_cast<size_t>(w) + static_cast<size_t>(nx)]);
        }
      grown[static_cast<size_t>(oy) * static_cast<size_t>(w) + static_cast<size_t>(ox)] = best;
    }
  // The fill in its colour inside the sheet's near-black (16) ring, straight alpha.
  std::vector<u8> rgba(fill.size() * 4);
  for (size_t i = 0; i < fill.size(); ++i) {
    const float alpha = std::clamp(grown[i], 0.0f, 1.0f);
    const float share = alpha > 0 ? std::clamp(fill[i] / alpha, 0.0f, 1.0f) : 0.0f;
    for (int channel = 0; channel < 3; ++channel) {
      const float level = static_cast<float>((fill_colour[i] >> (8 * channel)) & 0xFF);
      rgba[i * 4 + static_cast<size_t>(channel)] = static_cast<u8>(16.0f + (level - 16.0f) * share);
    }
    rgba[i * 4 + 3] = static_cast<u8>(255.0f * alpha);
  }
  if (!label_atlas_.tex.update_region(*ctx_, rgba.data(), 0, static_cast<u32>(slot * kLabelSlotH), static_cast<u32>(w), kLabelSlotH)) return -1;
  label_used_[static_cast<size_t>(slot)] = true;
  width = static_cast<float>(w) / 4.0f;
  return slot;
}

int BattleView::flat_label_slot(const std::u32string& text) const {
  namespace ft = ui::font;
  if (lang_ == import::Lang::Jp) return ft::kKb;
  if (label_font_ && label_spare_)
    for (const char32_t ch : text)
      if (!bfloat::is_mark(ch) && !label_font_->find(static_cast<u32>(ch)) && label_spare_->find(static_cast<u32>(ch))) return ft::kKb;
  return ft::kBn;
}

u32 BattleView::tone_colour(int tone) const { return float_tone_[static_cast<size_t>(std::clamp(tone, 0, bfloat::kToneCount - 1))]; }

void BattleView::float_mark(const Pop& host, const std::u32string& text, u32 colour) {
  float width = 0;
  const int slot = bake_label(text, colour, width);
  if (slot < 0) return;
  Pop mark;
  mark.kind = 4;
  mark.code = host.code;
  mark.ax = host.ax;
  mark.ay = host.ay;
  mark.slot = slot;
  mark.width = width;
  mark.tint = 0xFFFFFFu;
  mark.size = host.size;
  mark.delay = host.delay;
  if (host.kind == 3 || host.kind == 4) {
    // Before the miss glyph (x -1), 2 px clear.
    mark.dx = -3.0f - 0.5f * width - 20.5f;
  } else {
    // One more digit in front of the number: spawned where a digit left of its leftmost would be (digit k of n at 192 n - 384 (n - 1 - k)
    // world units, so k = -1 at -192 n), centred in that digit's cell, a wider mark moved left so it stays clear of the first digit; it
    // flies one digit step before the leftmost. A label stands on the miss glyph's rows; a digit's frame is that many rows lower.
    const int digits = static_cast<int>(std::to_string(std::max(0, host.value)).size());
    mark.x0 = -192.0f * static_cast<float>(digits) * host.size;
    const bnum::Glyph& cell = bnum::numf_glyph(1);
    mark.dx = static_cast<float>(cell.x) + 0.5f * static_cast<float>(cell.w) - 20.5f - std::max(0.0f, 0.5f * (width - static_cast<float>(cell.w)));
    mark.dy = static_cast<float>(cell.y - bnum::numf_glyph(11).y);
  }
  mark.end = bnum::digit_ticks(bnum::flight_for_code(mark.code), mark.delay);
  mark.unit = host.unit;
  mark.row = host.row;
  mark.hud = host.hud;
  mark.tick = host.tick;
  pops_.push_back(mark);
}

void BattleView::float_status_miss(int unit, const std::u32string& text, bool panel) {
  const u32 faded = tone_colour(bfloat::kMuted);
  if (panel) {
    panel_line_miss(unit, text, faded);
    return;
  }
  // The hit's own miss pop (spawned this tick, not yet a steal's or another status's), else one of its own.
  Pop* miss = nullptr;
  for (Pop& pop : pops_)
    if (pop.kind == 3 && !pop.hud && pop.unit == unit && pop.age == 0 && pop.tint == 0xFFFFFFu) miss = &pop;
  if (!miss) {
    spawn_pop(unit, 0, 3, 2, true);
    miss = &pops_.back();
  }
  miss->tint = faded;
  float_mark(*miss, text, faded);
}

namespace {

// HUD rows (216 down the canvas) -> the numbers' buffer rows (Letterbox::field: kFieldCrop .. kLayerH - kFieldCrop over kFieldRows).
float hud_to_buffer_row(float row) {
  return (row * kRowScale / (kCanvasH / render::kLayerH) - render::kFieldCrop) * render::kFieldRows / (render::kLayerH - 2.0f * render::kFieldCrop);
}

// A panel line's rows: labels stack upward from 1 px above the panel's top edge, kPanelRow apart (the sheet's 15 rows and a gap); status
// ticks from the panel's name row. Digit cells are 12 PS1 px, as a number over a unit spaces them.
constexpr float kPanelRow = 14.0f, kDigitCell = 12.0f;

}  // namespace

bool BattleView::panel_origin(int unit, float& px, float& py) const {
  if (ps1_hud_ || unit < 0 || unit >= battle::kPcSlots || !bunit(unit).present) return false;
  // build_party_panels' slots: the present members left to right.
  int count = 0, placed = 0;
  for (int i = 0; i < battle::kPcSlots; ++i)
    if (bunit(i).present) {
      if (i < unit) ++placed;
      ++count;
    }
  px = kPanelX[std::min(count, 3) - 1][std::min(placed, 2)];
  py = kPanelY;
  return true;
}

int BattleView::panel_row(int unit, bool tick) const {
  for (int row = 0;; ++row)
    if (std::none_of(pops_.begin(), pops_.end(), [&](const Pop& pop) { return pop.hud && pop.unit == unit && pop.tick == tick && pop.row == row; }))
      return row;
}

bool BattleView::panel_line_label(int unit, const std::u32string& text, u32 colour) {
  float px = 0, py = 0;
  if (!panel_origin(unit, px, py)) return false;
  float width = 0;
  const int slot = bake_label(text, colour, width);
  if (slot < 0) return false;
  Pop pop;
  pop.kind = 4;
  pop.unit = unit;
  pop.hud = true;
  pop.row = panel_row(unit, false);
  pop.slot = slot;
  pop.width = width;
  // Centred on the panel (64 px from px; the picture's centre is 20.5 px right of its anchor); its ink rows (the miss glyph's, from its y) end 1 px above the panel.
  const float ink_top = py - 16.0f - kPanelRow * static_cast<float>(pop.row);
  pop.ax = static_cast<int>(std::lround(px + 32.0f - 20.5f));
  pop.ay = static_cast<int>(std::lround(hud_to_buffer_row(ink_top))) - bnum::numf_glyph(11).y;
  pop.end = bnum::digit_ticks(bnum::flight_for_code(0), 0);
  pops_.push_back(pop);
  return true;
}

bool BattleView::panel_line_tick(int unit, int number) {
  float px = 0, py = 0;
  if (!panel_origin(unit, px, py) || number == 0) return false;
  // HP lost: a PC's damage number; gained: a heal (its own flight and colour).
  Pop pop;
  pop.value = std::min(std::abs(number), 9999);
  pop.kind = number < 0 ? 1 : 2;
  pop.code = number < 0 ? 0 : 3;
  pop.unit = unit;
  pop.hud = true;
  pop.tick = true;
  pop.row = panel_row(unit, true);
  // The leftmost digit (k = 0 of n: 12 - 6 n px from the anchor, its frame at x - 1) at px + 40, the digits' top on the name row.
  const int digits = static_cast<int>(std::to_string(pop.value).size());
  const float top = py + 4.0f - kPanelRow * static_cast<float>(pop.row);
  pop.ax = static_cast<int>(std::lround(px + 40.0f - (12.0f - 6.0f * static_cast<float>(digits)) - static_cast<float>(bnum::numf_glyph(1).x)));
  pop.ay = static_cast<int>(std::lround(hud_to_buffer_row(top))) - bnum::numf_glyph(1).y;
  pop.end = bnum::digit_ticks(bnum::flight_for_code(pop.code), 4 * digits);
  pops_.push_back(pop);
  return true;
}

bool BattleView::panel_line_damage(int unit, const std::u32string& mark, u32 colour, int damage) {
  float px = 0, py = 0;
  if (!panel_origin(unit, px, py) || damage <= 0) return false;
  Pop pop;
  pop.value = std::min(damage, 9999);
  pop.kind = 1;
  pop.unit = unit;
  pop.hud = true;
  pop.row = panel_row(unit, false);
  // The mark in the digit cell at px + 4, the number from the next cell; the line on the labels' rows (the digits' frame 3 rows lower, as
  // over a unit).
  const int digits = static_cast<int>(std::to_string(pop.value).size());
  const float ink_top = py - 16.0f - kPanelRow * static_cast<float>(pop.row);
  pop.ax = static_cast<int>(std::lround(px + 4.0f + kDigitCell - (12.0f - 6.0f * static_cast<float>(digits)) - static_cast<float>(bnum::numf_glyph(1).x)));
  pop.ay = static_cast<int>(std::lround(hud_to_buffer_row(ink_top))) - bnum::numf_glyph(11).y;
  pop.end = bnum::digit_ticks(bnum::flight_for_code(0), 4 * digits);
  pops_.push_back(pop);
  float_mark(pops_.back(), mark, colour);
  return true;
}

bool BattleView::panel_line_miss(int unit, const std::u32string& mark, u32 colour) {
  float px = 0, py = 0;
  if (!panel_origin(unit, px, py)) return false;
  Pop pop;
  pop.kind = 3;
  pop.code = 2;
  pop.unit = unit;
  pop.hud = true;
  pop.row = panel_row(unit, false);
  pop.tint = colour;
  // The two rows free.
  const auto used = [&](int row) {
    return std::any_of(pops_.begin(), pops_.end(), [&](const Pop& other) { return other.hud && other.unit == unit && !other.tick && other.row == row; });
  };
  while (used(pop.row) || used(pop.row + 1)) ++pop.row;
  // Two lines, each centred on the panel (64 px from px; a picture's centre is 20.5 px right of its anchor, the miss glyph's): the
  // miss glyph, and the mark (the status's name) on the row above it. One line would be wider than the panel.
  const auto ink_row = [&](int row) {
    return static_cast<int>(std::lround(hud_to_buffer_row(py - 16.0f - kPanelRow * static_cast<float>(row)))) - bnum::numf_glyph(11).y;
  };
  pop.ax = static_cast<int>(std::lround(px + 32.0f - 20.5f));
  pop.ay = ink_row(pop.row);
  pop.end = bnum::digit_ticks(bnum::flight_for_code(2), 0);
  pops_.push_back(pop);
  const size_t miss = pops_.size() - 1;
  float_mark(pops_.back(), mark, colour);
  if (pops_.size() > miss + 1) {
    Pop& name = pops_.back();
    name.dx = 0;
    name.row = pops_[miss].row + 1;
    name.ay = ink_row(name.row);
  }
  return true;
}

bool BattleView::unit_in_view(int unit) {
  std::array<float, 3> world{};
  float yaw = 0;
  if (!unit_ref_point(unit, 0xB, world, yaw)) return true;
  const float to_eye[3] = {world[0] - cam_.eye[0], world[1] - cam_.eye[1], world[2] - cam_.eye[2]};
  auto dot3 = [&](const std::array<float, 3>& axis) { return axis[0] * to_eye[0] + axis[1] * to_eye[1] + axis[2] * to_eye[2]; };
  const float depth = dot3(cam_.fwd);
  if (depth <= 0) return false;
  const float x = dot3(cam_.right) * cam_.h / depth, y = dot3(cam_.down) * cam_.h / depth;
  return std::abs(x) <= 130.0f && y >= -90.0f && y <= 40.0f;
}

void BattleView::float_pending_tick() {
  for (PendingLabel& pending : float_pending_) ++pending.waited;
  std::vector<PendingLabel> ready;
  std::erase_if(float_pending_, [&](PendingLabel& pending) {
    if (pending.waited < kFloatWaitTicks && !unit_in_view(pending.unit)) return false;
    ready.push_back(std::move(pending));
    return true;
  });
  for (PendingLabel& pending : ready) float_label(pending.unit, pending.kind, pending.tone, std::move(pending.text));
}

std::u32string BattleView::status_label(int set, int bit) {
  // The stats as the Status screen names them (cmnmes).
  if (set == 1 && bit >= 6 && bit <= 11) {
    static constexpr const char* kStatJp[6] = {"攻撃力", "命中率", "防御力", "回避率", "魔法攻撃", "魔法防御"};
    static constexpr const char32_t* kStat[6] = {U"ATK.", U"HIT%", U"DEF.", U"EVD%", U"MAG.", U"M. DEF."};
    return xlat(kStatJp[bit - 6], kStat[bit - 6]);
  }
  if (set != 0 || bit < 0 || bit > 31) return {};
  for (const bstat::Plate& plate : bstat::kPlates)
    if (plate.bit == 1u << bit) return xlat(plate.jp, plate.en);
  // Frozen (lo 0x20000000, st::kDefeated here) has no plate: the word its message (btmes row 6) colours.
  if ((1u << bit) == battle::st::kDefeated) {
    if (lang_ == import::Lang::Es) return bfloat::kWordFrozenEs;
    if (const std::string* row = lang_tables_.battle_message(6, lang_)) {
      const size_t open = row->find("{color(6)}"), close = row->find("{color(0)}");
      if (open != std::string::npos && close != std::string::npos && close > open + 10) return import::utf8_to_u32(row->substr(open + 10, close - open - 10));
    }
  }
  return {};
}

std::u32string BattleView::guard_label(int set, int bit) {
  if (set != 1) return {};
  const size_t lang = static_cast<size_t>(std::clamp(static_cast<int>(lang_), 0, 5));
  if ((1u << bit) == battle::st::kHiWeaponImmune) return bfloat::kWordPhysical[lang];
  if ((1u << bit) == battle::st::kHiImmune) return bfloat::kWordMagic[lang];
  return {};
}

std::u32string BattleView::resist_label(int set, int bit) {
  if (std::u32string name = status_label(set, bit); !name.empty()) return name;
  if (set != 0 || bit < 0) return {};
  const size_t lang = static_cast<size_t>(std::clamp(static_cast<int>(lang_), 0, 5));
  if ((1u << bit) == battle::st::kKO) return bfloat::kWordKo[lang];
  return {};
}

std::u32string BattleView::seal_label(int set, int bit) {
  // Lo bits 11 + 4 c, c in the menu text's colour order (green, white, black, red, yellow, blue).
  if (set != 0 || bit < 11 || bit > 31 || (bit - 11) % 4 != 0) return {};
  const int colour = (bit - 11) / 4;
  const int element = bfloat::kSealElement[static_cast<size_t>(colour)];
  if (static_cast<size_t>(element) >= tables_->elements.size()) return {};
  std::u32string name = import::utf8_to_u32(element_name(element));
  if (!name.empty() && name[0] >= 0x3B1 && name[0] <= 0x3B4) name.erase(0, 1);
  if (name.empty()) return {};
  return std::u32string(1, static_cast<char32_t>(bfloat::kColourMark + colour)) + name;
}

void BattleView::float_label(int unit, int kind, int tone, std::u32string text, int number, bool over, int damage) {
  if (unit < 0 || unit >= battle::kUnits) return;
  const int place = float_text_[static_cast<size_t>(kind)];
  if (place == bfloat::kOff) return;
  if (float_defer_ && over && number == 0 && !unit_in_view(unit)) {
    float_pending_.push_back({unit, kind, tone, std::move(text), 0});
    return;
  }
  log::debug("battle: label unit {} kind {} number {} at tick {}", unit, bfloat::kKindKeys[static_cast<size_t>(kind)], number, tick_count_);
  const bool party = near_side(unit);
  FloatLabel label;
  label.text = std::move(text);
  auto rows = [&](bool panel) {
    return static_cast<int>(std::count_if(float_labels_.begin(), float_labels_.end(),
                                          [&](const FloatLabel& other) { return other.unit == unit && other.panel == panel; }));
  };
  // The same label twice at once (two statuses of one cast resisted) shows once.
  auto shown = [&](bool panel) {
    return number == 0 && damage == 0 && std::any_of(float_labels_.begin(), float_labels_.end(), [&](const FloatLabel& other) {
      return other.unit == unit && other.panel == panel && other.age < 2.0f && other.text == label.text;
    });
  };
  label.unit = unit;
  label.tone = tone;
  label.number = number;
  if ((place & bfloat::kOnPanel) && party && !shown(true)) {
    // Flown at the panel as the numbers and labels over a unit are (panel_line_*); flat text when that cannot be drawn.
    FloatLabel line = label;
    line.panel = true;
    line.row = rows(true);
    const u32 colour = tone_colour(tone);
    line.popped = number != 0 ? panel_line_tick(unit, number)
                  : damage > 0 ? panel_line_damage(unit, line.text, colour, damage)
                               : panel_line_label(unit, line.text, colour);
    float_labels_.push_back(std::move(line));
  }
  if (!over || !(place & (party ? bfloat::kOverParty : bfloat::kOverEnemy))) return;
  if (number != 0) {
    spawn_pop(unit, std::abs(number), number > 0 ? 2 : bunit(unit).pc ? 1 : 0, number > 0 ? 3 : 0, true);
    return;
  }
  if (shown(false)) return;
  std::u32string plain = label.text;
  std::erase_if(plain, bfloat::is_mark);
  fonts_.prepare(lang_ == import::Lang::Jp ? ui::font::kKb : ui::font::kBn, plain);
  label.panel = false;
  label.row = rows(false);
  label.ay = -40;
  std::array<float, 3> world{};
  float yaw = 0;
  if (unit_ref_point(unit, 0xB, world, yaw)) {
    const float to_eye[3] = {world[0] - cam_.eye[0], world[1] - cam_.eye[1], world[2] - cam_.eye[2]};
    auto dot3 = [&](const std::array<float, 3>& axis) { return axis[0] * to_eye[0] + axis[1] * to_eye[1] + axis[2] * to_eye[2]; };
    const std::array<int, 2> anchor = bnum::anchor_px(dot3(cam_.right), dot3(cam_.down), dot3(cam_.fwd), cam_.h);
    label.ax = anchor[0];
    label.ay = anchor[1];
  }
  // Flown as the miss glyph is (damv), with the numbers' overlap delay (one 11-px digit cell per 11 px of width).
  float width = 0;
  if (const int slot = bake_label(label.text, tone_colour(tone), width); slot >= 0) {
    Pop pop;
    pop.kind = 4;
    pop.code = 0;
    // The whole label stays in the picture (320 PS1 px, 4 px clear of each side) at its settled size: the anchor clamp keeps a number's
    // point on screen, a label's width is clamped too. Its centre is the miss glyph's, 20.5 px right of the anchor.
    const float half = 0.5f * width, limit = 156.0f;
    const float centre = half >= limit ? 0.0f : std::clamp(static_cast<float>(label.ax) + 20.5f, half - limit, limit - half);
    pop.ax = static_cast<int>(std::lround(centre - 20.5f));
    pop.ay = label.ay;
    pop.slot = slot;
    pop.width = width;
    pop.tint = 0xFFFFFFu;
    pop.delay = pop_rects_.add(pop.ax, pop.ay, std::max(1, static_cast<int>(std::ceil(width / 11.0f))));
    pop.end = bnum::digit_ticks(bnum::flight_for_code(pop.code), pop.delay);
    pops_.push_back(pop);
    label.popped = true;
  }
  float_labels_.push_back(std::move(label));
}

void BattleView::float_text_event(const battle::TextEvent& text, const std::u32string* seal_name) {
  using Kind = battle::TextEvent::Kind;
  const bool stat = text.set == 1 && text.bit >= 6 && text.bit <= 11;
  const bool raised = text.value >= 100;
  const std::u32string name = status_label(text.set, text.bit);
  // No words but the game's: a stat is its Status screen name with an arrow; a status that leaves is its name after a dash; one the unit
  // is immune to is a cross before its name, one whose roll failed its name before a miss.
  const auto stat_text = [&](bool up) { return name + (up ? U" ↑" : U" ↓"); };
  const auto lost = [](const std::u32string& label) { return U"-" + label; };
  // The weak triangle in the weakness tone, then back to `tone` for the name.
  const auto weak_prefix = [](int tone) { return bfloat::tone_mark(bfloat::kWeak) + bfloat::kWeakMark + bfloat::tone_mark(tone); };
  // A colour seal (no plate) is a Seals label of its own: its Anti element's name in the seal's colour, whatever it tells; one that leaves
  // has the dash in that colour too.
  const std::u32string seal = seal_name ? *seal_name : seal_label(text.set, text.bit);
  // A guard effect (Negate Physical / Magic) is a Guard effects label: its short word, a gain; gone, faded.
  const std::u32string guard = guard_label(text.set, text.bit);
  const auto seal_lost = [&] { return !seal.empty() && bfloat::is_mark(seal[0]) ? seal.substr(0, 1) + U"-" + seal.substr(1) : U"-" + seal; };
  switch (text.kind) {
    case Kind::Applied:
      if (stat) float_label(text.unit, bfloat::kStats, raised ? bfloat::kGood : bfloat::kBad, stat_text(raised));
      // A status that landed on a target weak to it: the weak triangle before its name.
      else if (!seal.empty()) float_label(text.unit, bfloat::kSeals, bfloat::kBad, (text.weak ? weak_prefix(bfloat::kBad) : U"") + seal);
      else if (!guard.empty()) float_label(text.unit, bfloat::kGuards, bfloat::kGood, guard);
      else if (!name.empty()) float_label(text.unit, bfloat::kApplied, bfloat::kBad, (text.weak ? weak_prefix(bfloat::kBad) : U"") + name);
      break;
    case Kind::Resisted: {
      // A failed roll: the name before a miss in the faded tone (the weak triangle first on a target weak to it).
      const std::u32string what = seal.empty() ? resist_label(text.set, text.bit) : seal;
      const int place = float_text_[seal.empty() ? bfloat::kResisted : bfloat::kSeals];
      const bool party = near_side(text.unit);
      if (what.empty() || place == bfloat::kOff) break;
      const std::u32string line = (text.weak ? weak_prefix(bfloat::kMuted) : U"") + what;
      if ((place & bfloat::kOnPanel) && party) float_status_miss(text.unit, line, true);
      if (bfloat::shows_for(place & bfloat::kOverUnit, party)) float_status_miss(text.unit, line, false);
      break;
    }
    case Kind::Immune:
      // A target that takes no status at all (bit -1: Negate Magic holds) shows its guard effect, faded. KO (instant death) has no plate:
      // the labels' own word for it.
      if (text.bit < 0) float_label(text.unit, bfloat::kGuards, bfloat::kMuted, bfloat::kWordMagic[static_cast<size_t>(std::clamp(static_cast<int>(lang_), 0, 5))]);
      else if (!seal.empty()) float_label(text.unit, bfloat::kSeals, bfloat::kMuted, U"×" + seal);
      else if (const std::u32string what = resist_label(text.set, text.bit); !what.empty())
        float_label(text.unit, bfloat::kResisted, bfloat::kMuted, U"×" + what);
      break;
    case Kind::Cured:
      // A raised stat taken away is one that ran out (grey); a lowered one cured is a gain.
      if (stat) float_label(text.unit, bfloat::kStats, raised ? bfloat::kMuted : bfloat::kGood, lost(stat_text(raised)));
      else if (!seal.empty()) float_label(text.unit, bfloat::kSeals, bfloat::kGood, seal_lost());
      else if (!guard.empty()) float_label(text.unit, bfloat::kGuards, bfloat::kMuted, lost(guard));
      else if (!name.empty()) float_label(text.unit, bfloat::kCured, bfloat::kGood, lost(name));
      break;
    case Kind::Ended:
      if (stat) float_label(text.unit, bfloat::kStats, bfloat::kMuted, lost(stat_text(raised)));
      else if (!seal.empty()) float_label(text.unit, bfloat::kSeals, bfloat::kMuted, seal_lost());
      else if (!guard.empty()) float_label(text.unit, bfloat::kGuards, bfloat::kMuted, lost(guard));
      else if (!name.empty()) float_label(text.unit, bfloat::kEnded, bfloat::kMuted, lost(name));
      break;
    case Kind::Tick:
      float_label(text.unit, bfloat::kTicks, text.value > 0 ? bfloat::kGood : bfloat::kPlain, {}, text.value);
      break;
    case Kind::Stamina: {
      // Stamina in tenths, as the panel shows it, after the panel's own word ("Sta.").
      static constexpr const char32_t* kSta[6] = {U"Sta.", U"End.", U"Vig.", U"Asd.", U"Vit.", U"Sta."};
      const int tenths = std::abs(text.value);
      float_label(text.unit, bfloat::kStamina, bfloat::kPlain,
                  import::utf8_to_u32(std::format("{}{}.{} ", text.value < 0 ? '-' : '+', tenths / 10, tenths % 10)) +
                      kSta[std::clamp(static_cast<int>(lang_), 0, 5)]);
      break;
    }
    case Kind::Gauge:
      float_label(text.unit, bfloat::kGauge, bfloat::kGold, U"Lv " + import::utf8_to_u32(std::format("{:+}", text.value)));
      break;
    case Kind::Counter:
      float_label(text.unit, bfloat::kCounters, bfloat::kPlain, bfloat::kWordCounter[static_cast<size_t>(std::clamp(static_cast<int>(lang_), 0, 5))]);
      break;
  }
}

bool BattleView::event_labels_message(const battle::ActionEvent& event, int unit, int mode, bool cures) {
  using Kind = battle::TextEvent::Kind;
  const bool party = near_side(unit);
  for (const battle::TextEvent& text : event.texts) {
    if (text.unit != unit || text.after) continue;
    const bool stat = text.set == 1 && text.bit >= 6 && text.bit <= 11;
    if (mode == 7 && stat && text.kind == Kind::Applied && hide_status_messages_ && bfloat::shows_for(float_text_[bfloat::kStats], party)) return true;
    const Kind kind = mode == 1 && cures ? Kind::Cured : Kind::Applied;
    if (mode == 7 || stat || text.kind != kind) continue;
    if (!seal_label(text.set, text.bit).empty()) {
      if (hide_seal_messages_ && bfloat::shows_for(float_text_[bfloat::kSeals], party)) return true;
    } else if (!guard_label(text.set, text.bit).empty()) {
      if (kind == Kind::Applied && hide_guard_messages_ && bfloat::shows_for(float_text_[bfloat::kGuards], party)) return true;
    } else if (hide_status_messages_ && !status_label(text.set, text.bit).empty() &&
               bfloat::shows_for(float_text_[kind == Kind::Cured ? bfloat::kCured : bfloat::kApplied], party)) {
      return true;
    }
  }
  return false;
}

// A counter-attack floats when its action begins (the battle resolved the whole action already): over the unit that answers, before its
// action plays.
void BattleView::float_start_texts() {
  if (!float_any_) return;
  float_defer_ = true;
  for (const battle::ActionEvent& event : act_.ev)
    for (const battle::TextEvent& text : event.texts)
      if (text.kind == battle::TextEvent::Kind::Counter) float_text_event(text);
  float_defer_ = false;
}

// A cast caught in an element trap: over the caster once its preroll is over, as the trap's own effect starts (start_release): the trap
// icon (gamma, the font's trap icon) and the caught element's name without its own icon.
void BattleView::float_release_texts() {
  if (!float_any_) return;
  float_defer_ = true;
  for (const battle::ActionEvent& event : act_.ev) {
    if (!event.caught) continue;
    std::u32string name = import::utf8_to_u32(element_name(event.element));
    if (!name.empty() && name[0] >= 0x3B1 && name[0] <= 0x3B4) name.erase(0, 1);
    float_label(event.actor, bfloat::kTraps, bfloat::kLoot, U"γ" + name);
  }
  float_defer_ = false;
}

void BattleView::float_event_texts(const battle::ActionEvent& event, bool after) {
  if (!float_any_) return;
  // All six colour seals with one outcome on one unit (Seal-All) are one label: the element's name, in the label's tone.
  auto seals = [&](const battle::TextEvent& text) {
    return std::count_if(event.texts.begin(), event.texts.end(), [&](const battle::TextEvent& other) {
      return other.after == text.after && other.unit == text.unit && other.kind == text.kind && !seal_label(other.set, other.bit).empty();
    });
  };
  for (const battle::TextEvent& text : event.texts) {
    if (text.after != after || text.kind == battle::TextEvent::Kind::Counter) continue;
    if (!seal_label(text.set, text.bit).empty() && seals(text) == 6) {
      // The first seal (green, lo bit 11) floats the one label.
      if (text.bit != 11) continue;
      std::u32string name = import::utf8_to_u32(element_name(event.element));
      if (!name.empty() && name[0] >= 0x3B1 && name[0] <= 0x3B4) name.erase(0, 1);
      if (!name.empty()) float_text_event(text, &name);
      continue;
    }
    float_text_event(text);
  }
  if (after) return;
  // A weak / resisted element hit: on the panel its triangle and the damage; over the unit the triangle stands in front of the number
  // (on_damage).
  if (event.affinity != 0 && event.value > 0) {
    const bool weak = event.affinity > 0;
    float_label(event.target, bfloat::kAffinity, weak ? bfloat::kWeak : bfloat::kMuted, weak ? bfloat::kWeakMark : bfloat::kResistMark, 0, false,
                event.value);
  }
  // A critical hit over the unit is its number, coloured and a size up (on_damage); on the panel a star.
  if (event.crit && event.code == 0 && event.value > 0) float_label(event.target, bfloat::kCritical, bfloat::kGold, U"★", 0, false);
  // The steal message's "1 x <item>" without the thief's name (btmes rows 0 / 1); the name without its leading icon code (Greek
  // alpha..delta, the list icon), as the results screen shows it. A failed steal over the unit is its miss pop in the faded tone, a cross
  // before it when there was nothing to steal (on_damage); on the panel the same words.
  if (event.steal_msg == 0 || event.steal_msg == 1) {
    std::u32string name = import::utf8_to_u32(stolen_name(event));
    if (!name.empty() && name[0] >= 0x3B1 && name[0] <= 0x3B4) name.erase(0, 1);
    float_label(event.target, bfloat::kSteals, bfloat::kLoot, U"1 x " + name);
  } else if (event.steal_msg == 2) {
    float_label(event.target, bfloat::kSteals, bfloat::kMuted, U"miss!", 0, false);
  } else if (event.steal_msg == 3) {
    float_label(event.target, bfloat::kSteals, bfloat::kMuted, U"×miss!", 0, false);
  }
}

bool BattleView::steal_label_covers(const battle::ActionEvent& event) {
  return float_any_ && hide_steal_messages_ && event.steal_msg >= 0 && event.target >= 0 &&
         bfloat::shows_for(float_text_[bfloat::kSteals], near_side(event.target));
}

std::string BattleView::stolen_name(const battle::ActionEvent& event) {
  const int id = event.steal_word & 0x7FFF;
  if (event.steal_msg == 1) {
    const std::string* name = lang_tables_.sysmes((0x17u << 16) | static_cast<u32>(id), lang_);
    return name ? *name : tables_->element_name(id);
  }
  return import::u32_to_utf8(lang_tables_.item_name(id, lang_));
}

// The held events whose action is over: their action-end labels, and all the labels of an event that plays no hit (Defend, Run, Swap).
void BattleView::release_after_texts() {
  if (float_after_.empty()) return;
  const int open = queue_.empty() ? std::numeric_limits<int>::max() : queue_.front().front().action;
  std::erase_if(float_after_, [&](const battle::ActionEvent& event) {
    if (event.action >= open) return false;
    if (event.target < 0) float_event_texts(event, false);
    float_event_texts(event, true);
    return true;
  });
}

// A party member's panel lines that could not be flown at the panel (panel_line_*: no label picture): flat text in the label font, a tick
// right of the HP row, anything else above the panel's top edge, one row (8 PS1 px) above each earlier live line, rising and fading.
void BattleView::build_panel_labels(int unit, float px, float py) {
  namespace ft = ui::font;
  const bool jp = lang_ == import::Lang::Jp;
  for (const FloatLabel& label : float_labels_) {
    if (!label.panel || label.popped || label.unit != unit) continue;
    const int slot = flat_label_slot(label.text);
    const float life = label.age / kFloatTicks;
    const u8 alpha = static_cast<u8>(255.0f * std::clamp((1.0f - life) * 4.0f, 0.0f, 1.0f));
    const float y = py + 13.0f - 8.0f * static_cast<float>(label.row) - 6.0f * life;
    std::u32string text = label.number != 0 ? digits_u32(std::min(std::abs(label.number), 999)) : label.text;
    std::erase_if(text, bfloat::is_mark);
    fonts_.prepare(slot, text);
    const u32 colour = tone_colour(label.tone);
    const ft::Ink ink{render::pack_rgba(static_cast<u8>(colour & 0xFF), static_cast<u8>((colour >> 8) & 0xFF), static_cast<u8>((colour >> 16) & 0xFF), alpha), render::pack_rgba(20, 20, 20, alpha), false, false};
    const float text_x = label.number != 0 ? px + 46.0f : px + 4.0f, text_y = label.number != 0 ? y : y - 22.0f;
    add_text_op(slot, text, text_x * kPs1Px, text_y * kRowScale, ink, ft::slot(slot).scale * (jp ? 1.0f : 0.7f), ft::kLeft);
  }
}

void BattleView::build_status_plate_column(u32 lo, bool right) {
  const bool jp = lang_ == import::Lang::Jp;
  const size_t first = op_count();
  for (const bstat::Placed& placed : bstat::place(lo, right)) {
    const bstat::Plate& plate = bstat::kPlates[static_cast<size_t>(placed.plate)];
    if (ps1_hud_) {
      // Disc mode: one frame of the status sheet 0x78 per plate (triangle and name).
      add_sheet(0x78, bstat::sheet_frame(plate.bit), static_cast<float>(placed.x), static_cast<float>(placed.y));
      continue;
    }
    const float u0 = (12.0f * static_cast<float>(plate.colour) + 0.5f) / 80.0f, u1 = u0 + 11.0f / 80.0f;
    add_img(hud_[kHStatus], static_cast<float>(placed.x) * kPs1Px, static_cast<float>(placed.y + 1) * kRowScale, 3 * kPs1Px, 6 * kRowScale, u0,
            40.5f / 64.0f, u1, 63.5f / 64.0f);
    btext(jp ? 0x10002 : 2, xlat(plate.jp, plate.en), static_cast<float>(placed.x + 4), static_cast<float>(placed.y), 0x757575);
  }
  if (right) set_group(first, 1);
}

// One tick of the element list's slide machine. Opening starts "in from the right";
// a level change (Right: dir 1) first slides the shown plates out (left for Right, right for Left), then loads the new level's plates and slides them in from
// the opposite side. Every input of the menu waits for state 0. Returns whether the menu takes input this tick.
bool BattleView::elem_slide_step(int level) {
  // Just opened.
  if (elem_shown_ < 0) {
    elem_shown_ = level;
    elem_dir_ = 1;
    elem_age_ = 0;
    elem_state_ = 1;
    elem_idx_ = 20;
  } else if (elem_state_ == 0 && level != elem_shown_) {
    elem_state_ = 3;
    elem_idx_ = elem_dir_ ? 60 : 0;
  } else if (elem_state_ == 4) {
    elem_shown_ = level;
    elem_state_ = 1;
    elem_idx_ = elem_dir_ ? 20 : 40;
  }
  if (elem_state_ == 1 || elem_state_ == 3) {
    elem_x_ = kSlideX[elem_idx_];
    ++elem_idx_;
    if (kSlideX[elem_idx_] == 0) elem_state_ = elem_state_ == 1 ? 0 : 4;
  }
  elem_age_ = std::min(elem_age_ + 1, 8);
  return elem_state_ == 0;
}

// ---------------------------------------------------------------------------------------------------------- targeting
// Element record byte 4 (battle::target_spec): 0x40 party, 0x80 enemies, 0xC0 either side (the ring spans all nine units), 0x10 = the whole range,
// 0x04 = the caster only, 0x01 = knocked-out units only.
// Tgt::Ally means a party-only ring, Tgt::Enemy anything else; target_candidates reads the element itself.
BattleView::Tgt BattleView::target_mode(int cell) const {
  const int id = cell_element(active_pc_, cell);
  if (id <= 0 || static_cast<size_t>(id) >= tables_->elements.size()) return Tgt::Enemy;
  const data::ElemRec& elem = tables_->elements[static_cast<size_t>(id)];
  const battle::TargetSpec ts = battle::target_spec(elem);
  const bool ally = ts.party && !ts.enemies;
  const bool all = ts.all;
  return ally ? (all ? Tgt::AllyAll : Tgt::Ally) : (all ? Tgt::EnemyAll : Tgt::Enemy);
}

std::vector<int> BattleView::target_candidates() const {
  std::vector<int> out;
  // The ring: the units of the element's sides (Attack: the enemies), standing ones (frozen ones included), or only the knocked-out ones for bit 0x01; bit 0x04 pins the
  // cursor to the caster. Kept left to right on screen; the cursor walks it by bhud::target_step.
  battle::TargetSpec ts;
  if (pending_cmd_.kind == battle::Command::Kind::Element && pending_cmd_.cell >= 0) {
    const int id = cell_element(pending_cmd_.actor, pending_cmd_.cell);
    if (id > 0 && static_cast<size_t>(id) < tables_->elements.size()) ts = battle::target_spec(tables_->elements[static_cast<size_t>(id)]);
  }
  for (int i = ts.party ? 0 : battle::kPcSlots; i < (ts.enemies ? battle::kUnits : battle::kPcSlots); ++i) {
    const battle::Unit& unit = bunit(i);
    if (!unit.present) continue;
    // Off-stage units (ops 34 / 35 / 5B) are never on the ring.
    if (untargetable(i)) continue;
    if (ts.self_only && i != pending_cmd_.actor) continue;
    if (ts.ko_only ? unit.standing() : !unit.standing()) continue;
    out.push_back(i);
  }
  {
    std::sort(out.begin(), out.end(), [&](int lhs, int rhs) {
      float ax = 0, ay = 0, bx = 0, by = 0;
      cam_.project(vis_[static_cast<size_t>(lhs)].x, 0, vis_[static_cast<size_t>(lhs)].z, ax, ay);
      cam_.project(vis_[static_cast<size_t>(rhs)].x, 0, vis_[static_cast<size_t>(rhs)].z, bx, by);
      return ax < bx;
    });
  }
  return out;
}

// The ring index the cursor moves to for a left (-1) / right (+1) press, under the current camera mode.
int BattleView::target_step(int dir) const {
  if (targets_.empty()) return 0;
  const size_t cursor = static_cast<size_t>(std::clamp(target_cursor_, 0, static_cast<int>(targets_.size()) - 1));
  std::vector<bhud::RingUnit> ring;
  for (const int unit : targets_) {
    const Visual& visual = vis_[static_cast<size_t>(unit)];
    const float view_x = cam_.right[0] * (visual.x - cam_.eye[0]) - cam_.right[1] * cam_.eye[1] + cam_.right[2] * (visual.z - cam_.eye[2]);
    ring.push_back({unit, view_x, visual.home_x, visual.home_z});
  }
  std::sort(ring.begin(), ring.end(), [](const bhud::RingUnit& lhs, const bhud::RingUnit& rhs) { return lhs.unit < rhs.unit; });
  const int unit = bhud::target_step(ring, targets_[cursor], dir, cam_dynamic_);
  return static_cast<int>(std::find(targets_.begin(), targets_.end(), unit) - targets_.begin());
}

// Where the cursor starts, by unit id (target_step moves it afterwards); the first id of the order on the ring wins.
int BattleView::target_start(const std::vector<int>& targets) const {
  battle::TargetSpec ts;
  if (pending_cmd_.kind == battle::Command::Kind::Element && pending_cmd_.cell >= 0) {
    const int id = cell_element(active_pc_, pending_cmd_.cell);
    if (id > 0 && static_cast<size_t>(id) < tables_->elements.size()) ts = battle::target_spec(tables_->elements[static_cast<size_t>(id)]);
  }
  const int last = active_pc_ >= 0 && active_pc_ < battle::kPcSlots ? tgt_mem_[active_pc_] : battle::kPcSlots;
  for (const int id : battle::target_cursor_order(ts, active_pc_, last)) {
    const auto it = std::find(targets.begin(), targets.end(), id);
    if (it != targets.end()) return static_cast<int>(it - targets.begin());
  }
  return 0;
}

void BattleView::enter_target(Tgt mode) {
  tgt_mode_ = mode;
  targets_ = target_candidates();
  target_cursor_ = 0;
  if (targets_.empty()) {
    ui_ = Ui::Top;
    return;
  }
  target_cursor_ = target_start(targets_);
  ui_ = Ui::Target;
  // The command setup rewrote the acting list the menu camera's `zen0` / DYNAMIC shots are framed on; a cast leaves the pack's last shot (framed
  // on the caster) and its 7A/86 unit behind, so the previous PC's frame must not survive.
  script_actor_ = -1;
  anchor_actors_ = {active_pc_};
}

// ------------------------------------------------------------------------------------------------------------- input
// Command pick of the auto battle. The player's auto battle (F5) only attacks: the PC whose menu is open aims at its remembered target (the
// ring's first living enemy from there when that one is gone), never runs, defends or rotates. The test driver (BattleAuto) keeps the older
// heuristics, off unless OC_BATTLE_AUTO_HEURISTICS is set.
void BattleView::auto_pick() {
  if (auto_delay_ > 0) {
    --auto_delay_;
    return;
  }
  if (active_pc_ < 0) return;
  static const bool heuristics = std::getenv("OC_BATTLE_AUTO_HEURISTICS") != nullptr;
  if (auto_confirm_ && heuristics) {
    auto_pick_heuristic();
    return;
  }
  pending_cmd_ = {};
  pending_cmd_.actor = active_pc_;
  pending_cmd_.kind = battle::Command::Kind::Attack;
  targets_ = target_candidates();
  if (targets_.empty()) return;
  const int target = targets_[static_cast<size_t>(target_start(targets_))];
  tgt_mem_[active_pc_] = target;
  log::info("battle: auto pc {} attacks unit {}", active_pc_, target);
  auto_delay_ = 20;
  begin_engage(active_pc_, target);
}

void BattleView::auto_pick_heuristic() {
  // Rotation: keep one PC while it can still open its menu and chain Weak -> Strong -> Fierce on one target (the single attacks of
  // one PC on one target keep the chain accuracy bonus); when its stamina is spent, the ready PC with the most stamina takes over.
  const bool keep = auto_pc_ == active_pc_;
  if (!keep) {
    int best = active_pc_;
    for (int i = 0; i < battle::kPcSlots; ++i)
      if (can_act(i) && bunit(i).stamina > bunit(best).stamina) best = i;
    assign_active_pc(best);
    auto_pc_ = best;
    auto_step_ = 0;
  }
  const battle::Unit& unit = bunit(active_pc_);
  if (auto_target_ < battle::kPcSlots || !bunit(auto_target_).standing() || untargetable(auto_target_)) {
    auto_target_ = -1;
    // Finish the weakest enemy first.
    int lowest = 1 << 30;
    for (int i = battle::kPcSlots; i < battle::kUnits; ++i)
      if (bunit(i).standing() && !untargetable(i) && bunit(i).hp < lowest) lowest = bunit(i).hp, auto_target_ = i;
  }
  int hp = 0, mx = 0;
  for (int i = 0; i < battle::kPcSlots; ++i)
    if (bunit(i).present) hp += std::max(0, bunit(i).hp), mx += bunit(i).max_hp;
  battle::Command cmd;
  cmd.actor = active_pc_;
  cmd.target = auto_target_;
  // A weak hit must be payable to open the HIT% menu.
  const int weak_payable = battle_->chain_cost(0, unit) <= unit.stamina ? 0 : -1;
  if (auto_target_ < 0) {
    cmd.kind = battle::Command::Kind::Defend;
  } else if (weak_payable < 0) {
    cmd.kind = battle::Command::Kind::Defend;
    auto_pc_ = -1;
  } else if (hp * 100 < mx * 12 && unit.stamina < 30 && !std::getenv("OC_BATTLE_NORUN")) {
    // Last resort; OC_BATTLE_NORUN=1 fights to the end instead.
    cmd.kind = battle::Command::Kind::Run;
  } else {
    // Auto-battle: Attack on the remembered target, then the HIT% menu runs auto_chain() for every hit until the stamina is spent.
    if (active_pc_ < battle::kPcSlots) tgt_mem_[active_pc_] = auto_target_;
    auto_delay_ = 20;
    begin_engage(active_pc_, auto_target_);
    return;
  }
  auto_delay_ = 20;
  execute(cmd);
}

// The HIT% menu with Auto on: the pick (strongest hit above 79 % whose stamina need is met, else weak) every time the menu opens, until
// weak cannot be paid (stamina < 10, or a dead target: update() then leaves the menu); then the PC returns and auto_pick() rotates. The
// pick is judged by the stamina but paid from the visit's budget: a pick above the budget is refused in silence and pressed again, so
// a PC whose no-stamina-cost status ran out partway through a hit stays in the menu until Auto is turned off.
void BattleView::auto_chain() {
  if (auto_delay_ > 0) {
    --auto_delay_;
    return;
  }
  const int hit_level = auto_hit_level(active_pc_, engaged_target_, true);
  auto_delay_ = 12;
  if (hit_level < 0) {
    auto_pc_ = -1;
    begin_disengage();
    ui_ = Ui::Wait;
    return;
  }
  const int cost = battle_->chain_cost(hit_level, bunit(active_pc_));
  if (cost > hit_budget_) return;
  hit_budget_ -= cost;
  hit_meter_pick(hit_level);
  chain_pick(hit_level);
}

// The HIT% box: 1 / 2 / 3 hit (percentages) + Element, from the target confirm on. Up / Down move the cursor at any time. While the PC runs
// up to the target a strength pick or the Element row is dropped, and the leave keys work: Cross keeps the menu on this PC with its window
// still open (no new entry), Right / R1 and Left / L1 pass it to the next / previous PC that can act once the PC is home. While a hit runs
// or picks wait, a strength pick the visit's budget pays is taken at the press (its sound, the budget spent) and waits for the running
// hit's end, up to kHitQueue waiting picks (one more is dropped in silence); the leave keys and an Element row that is not dim are dropped.
void BattleView::hit_box_input(bool ok, bool cancel, int vdir, int hit_pass) {
  const battle::Unit& unit = bunit(active_pc_);
  const bool run_up = ui_ == Ui::Wait && engage_arrive_;
  const bool hit_running = (ui_ == Ui::Wait && !run_up) || !hit_queue_.empty();
  if (companion_row_ >= 0) chain_cursor_ = std::min(companion_row_, 3);
  companion_row_ = -1;
  chain_cursor_ = ((chain_cursor_ + vdir) % 4 + 4) % 4;
  if (vdir != 0) audio_.play_menu(1);
  if (cancel || hit_pass != 0) {
    if (!hit_running) leave_hit_menu(cancel ? 0 : hit_pass);
    return;
  }
  if (!ok || run_up) return;
  if (chain_cursor_ == 3) {
    if (hit_running) {
      if (unit.gauge < 0 || unit.stamina <= 0 || elem_open_level(unit, tables_->elements.size()) < 0) audio_.play_menu(0x18);
      return;
    }
    open_element_menu_now();
    const int first = elem_open_cell(unit, tables_->elements.size());
    // Dim row: nothing selectable.
    if (first < 0 || unit.stamina <= 0) {
      audio_.play_menu(0x18);
      return;
    }
    audio_.play_menu(8);
    pending_cmd_ = {};
    pending_cmd_.actor = active_pc_;
    pending_cmd_.kind = battle::Command::Kind::Element;
    cell_ = first;
    hit_box_ = false;
    ui_ = Ui::Element;
    return;
  }
  if (hit_running && hit_queue_.size() >= kHitQueue) return;
  const int cost = battle_->chain_cost(chain_cursor_, unit);
  if (cost > hit_budget_) {
    audio_.play_menu(0x18);
    return;
  }
  // A hit row plays SFX 0x27 - row.
  audio_.play_menu(0x27 - chain_cursor_);
  hit_budget_ -= cost;
  hit_meter_pick(chain_cursor_);
  if (hit_running) hit_queue_.push_back(chain_cursor_);
  else chain_pick(chain_cursor_);
}

void BattleView::handle_input(const platform::Input& in) {
  auto key = [&](int scancode) { return in.key_pressed[static_cast<size_t>(scancode)]; };
  auto pad = [&](int button) { return in.pad_pressed[static_cast<size_t>(button)]; };
  // Camera debug overlay: F9 in the game, F3 too in ocbattleview.
  if (key(SDL_SCANCODE_F9) || (dbg_.overlay_key && key(SDL_SCANCODE_F3))) dbg_.overlay = !dbg_.overlay;
  {
    // Pad input selects pad glyphs, any key press keyboard glyphs (keyboard wins when both happen in one frame).
    bool any_pad = false, any_key = false;
    for (bool pressed : in.pad_pressed) any_pad = any_pad || pressed;
    for (bool pressed : in.key_pressed) any_key = any_key || pressed;
    if (any_pad) kb_mode_ = false;
    if (any_key) kb_mode_ = true;
  }
  if (desc_.enabled) scroll_keys_.poll(in);
  using platform::Action;
  auto act = [&](Action action) { return platform::action_pressed(in, action); };
  const bool companion_tap = std::exchange(companion_ok_, false);
  if (!companion_tap) companion_row_ = -1;
  const bool ok = act(Action::Ok) || pad(SDL_GAMEPAD_BUTTON_SOUTH) || companion_tap;
  const bool cancel = act(Action::Cancel) || pad(SDL_GAMEPAD_BUTTON_EAST);
  const bool up = act(Action::Up) || pad(SDL_GAMEPAD_BUTTON_DPAD_UP);
  const bool down = act(Action::Down) || pad(SDL_GAMEPAD_BUTTON_DPAD_DOWN);
  const bool left = act(Action::Left) || pad(SDL_GAMEPAD_BUTTON_DPAD_LEFT);
  const bool right = act(Action::Right) || pad(SDL_GAMEPAD_BUTTON_DPAD_RIGHT);
  // In the top command menu Right / Square / R1 = next PC, Left / L1 = previous PC.
  const int swap = (act(Action::SelectRight) || act(Action::Item) || pad(SDL_GAMEPAD_BUTTON_RIGHT_SHOULDER) || pad(SDL_GAMEPAD_BUTTON_WEST) || right ? 1 : 0) -
                   (act(Action::SelectLeft) || pad(SDL_GAMEPAD_BUTTON_LEFT_SHOULDER) || left ? 1 : 0);
  // PS1 Triangle: camera mode in target selection.
  const bool triangle = act(Action::Menu) || pad(SDL_GAMEPAD_BUTTON_NORTH);
  // A running overlay reads pad 0's new presses.
  if (ok || auto_confirm_) fx_pad_edge_ |= 0x20;

  // The cast header float steps once per tick while the Element command is in target selection / waiting for its action (cast_header.h).
  if (hdr_on_) {
    if (ui_ == Ui::Target || ui_ == Ui::Wait || ui_ == Ui::Dopple) hdr_.step(60 + 15 * (hdr_cell_ % data::kGridCols));
    // Back in the list or a menu: the float restarts at the next confirm.
    else hdr_on_ = false;
  }
  if (ui_ == Ui::Intro) return;
  // A battle-script message window takes the buttons.
  if (smsg_input(ok || cancel || auto_confirm_)) return;
  if (ui_ == Ui::Result) {
    const float hold = versus_ ? kVersusPlateHold : 0.4f;
    if (((ok || auto_confirm_) && result_age_ > hold) || (versus_ && result_age_ > kVersusPlateSeconds)) {
      // A versus win's victory song plays on until the field's own song replaces it.
      if (!(versus_ && versus_result_ == VersusResult::Won)) audio_.stop_music();
    audio_.stop_sounds();
      finished_ = true;
    }
    return;
  }
  // The HIT% menu's leave keys: Cross, and Right / R1 and Left / L1 to pass the menu to the next / previous PC that can act.
  const int hit_pass = (act(Action::SelectRight) || pad(SDL_GAMEPAD_BUTTON_RIGHT_SHOULDER) || right ? 1 : 0) -
                       (act(Action::SelectLeft) || pad(SDL_GAMEPAD_BUTTON_LEFT_SHOULDER) || left ? 1 : 0);
  // The HIT% box is up from the target confirm, through the run-up and the hits it starts.
  if (ui_ == Ui::Wait && hit_box_ && !auto_ && active_pc_ >= 0) {
    hit_box_input(ok, cancel, (down ? 1 : 0) - (up ? 1 : 0), hit_pass);
    return;
  }
  if (ui_ == Ui::Wait) return;
  // A versus battle's random player commands this game's side by itself (BattleView::versus_pump).
  if (versus_ && auto_) return;
  // Op AF: no command input until the script unlocks the menu.
  if (ui_ == Ui::Top && battle_->menu_locked()) return;

  // The acting PC: first one with an open menu; Q / E (or the shoulders) switch between ready PCs in the top menu.
  auto ready = [&](int pc_slot) { return can_act(pc_slot); };
  if (active_pc_ < 0 || !ready(active_pc_)) {
    // The slot after the last actor first, the actor itself last. A top menu whose PC was knocked out or got a blocking status is
    // re-entered from that PC on instead, with no sound; the re-entry restarts the idle of the PC it goes to, or the PC's own when nobody
    // can act.
    const bool blocked = ui_ == Ui::Top && battle::is_pc_slot(active_pc_) &&
                         (!bunit(active_pc_).alive() || (bunit(active_pc_).lo & battle::st::kCannotMenuLo) != 0);
    const int from = blocked ? active_pc_ : last_actor_;
    assign_active_pc(next_pc_after(from));
    if (blocked) start_idle(active_pc_ >= 0 ? active_pc_ : from, true);
    if (active_pc_ < 0) {
      // While the menu is disabled (nobody can act) the chime is armed ...
      menu_chime_ = true;
      return;
    }
    ui_ = Ui::Top;
    chain_.clear();
    // ... and SFX 0x16 plays once when the menu is enabled again (battle start ~1.4 s in, after a stamina wait). A
    // weak hit that leaves the PC engaged or kills the target re-opens the menu without it.
    if (menu_chime_ || entry_chime_) {
      menu_chime_ = entry_chime_ = false;
      if (!auto_) audio_.play_menu(0x16);
    }
    begin_menu_entry(active_pc_);
  }
  // The saved PC's top menu runs as soon as the menu is back on it after the enemy actions, without waiting for its window: it attacks
  // the saved target again, or clears the meter's record once a HIT% leave key has dropped the target.
  if (ui_ == Ui::Top && !versus_ && saved_pc_ >= 0 && active_pc_ == saved_pc_ && entry_pc_ == active_pc_ && !enemy_turn_pending()) {
    if (!saved_ok_) hit_meter_clear();
    else if (resume_saved_attack()) return;
  }
  // The top menu takes no input until its entry is over; what is pressed before is dropped.
  if (ui_ == Ui::Top && !menu_live()) return;
  if (ui_ == Ui::Top) hit_budget_ = hit_budget(active_pc_);
  if (auto_ && ui_ == Ui::Top) {
    auto_pick();
    return;
  }
  if (auto_ && ui_ == Ui::Chain) {
    auto_chain();
    return;
  }
  if (debug_ui_ != 0 && debug_ui_ != 7 && ui_ == Ui::Top) {
    // Open every grid row.
    if (debug_ui_ != 2) bunit_mut(active_pc_).gauge = bunit(active_pc_).gauge_max;
    pending_cmd_ = {};
    pending_cmd_.actor = active_pc_;
    // Run away.
    if (debug_ui_ == 5) {
      debug_ui_ = 0;
      pending_cmd_.kind = battle::Command::Kind::Run;
      execute(pending_cmd_);
      return;
    }
    // Knock out the whole party.
    if (debug_ui_ == 6) {
      debug_ui_ = 0;
      for (int i = 0; i < battle::kPcSlots; ++i) {
        battle::Unit& pu = bunit_mut(i);
        pu.hp = 0;
        pu.lo |= battle::st::kKO;
      }
      battle_->check_end();
      collect_events();
      return;
    }
    // Cast the first usable damage element of any ready PC (else the first usable one) at once.
    if (debug_ui_ == 4) {
      int pick = -1, pc = active_pc_;
      for (int slot = 0; slot < battle::kPcSlots && pick < 0; ++slot) {
        if (!can_act(slot)) continue;
        bunit_mut(slot).gauge = bunit(slot).gauge_max;
        for (int cell = 0; cell < data::kGridCells && pick < 0; ++cell)
          if (element_usable(slot, cell)) {
            const int id = bunit(slot).cells[static_cast<size_t>(cell)] & 0x3FFF;
            if (id > 0 && static_cast<size_t>(id) < tables_->elements.size() && tables_->elements[static_cast<size_t>(id)].mode() == 0) {
              pick = cell;
              pc = slot;
            }
          }
      }
      assign_active_pc(pc);
      pending_cmd_.actor = pc;
      for (int cell = 0; cell < data::kGridCells && pick < 0; ++cell)
        if (element_usable(pc, cell)) pick = cell;
      debug_ui_ = 0;
      if (pick >= 0) {
        pending_cmd_.kind = battle::Command::Kind::Element;
        pending_cmd_.cell = pick;
        tgt_mode_ = target_mode(pick);
        targets_ = target_candidates();
        if (!targets_.empty()) {
          pending_cmd_.target = targets_.front();
          execute(pending_cmd_);
        }
      }
      return;
    }
    // The creature list of the first PC that has element 238 on its grid (ocbattleview --ui 8 --party 26).
    if (debug_ui_ == 8) {
      pending_cmd_.kind = battle::Command::Kind::Element;
      for (int cell = 0; cell < data::kGridCells; ++cell)
        if ((bunit(active_pc_).cells[static_cast<size_t>(cell)] & 0x3FFF) == 0xEE) {
          cell_ = pending_cmd_.cell = cell;
          break;
        }
      debug_ui_ = 0;
      // As the cell confirm: the banner floats above the list.
      hdr_on_ = true, hdr_cell_ = cell_, hdr_.reset(0);
      open_dopple();
      return;
    }
    if (debug_ui_ == 2) {
      pending_cmd_.kind = battle::Command::Kind::Attack;
      chain_.clear();
      chain_cursor_ = 0;
      enter_target(Tgt::Enemy);
    } else {
      pending_cmd_.kind = battle::Command::Kind::Element;
      cell_ = std::max(0, elem_open_cell(bunit(active_pc_), tables_->elements.size()));
      ui_ = Ui::Element;
      if (debug_ui_ == 3) {
        pending_cmd_.cell = cell_;
        hdr_on_ = true, hdr_cell_ = cell_, hdr_.reset(0);
        enter_target(target_mode(cell_));
      }
    }
    debug_ui_ = 0;
    return;
  }
  // Switching PC plays SFX 0x16, restarts the idle script and restores the cursor memory; L1 / R1 count from the second tick of the top menu.
  if (ui_ == Ui::Top && swap != 0 && entry_live_ >= 1 && !versus_run_ask_) {
    switch_active_pc(swap);
    return;
  }
  // The next opening slides in again.
  if (ui_ != Ui::Element) elem_shown_ = -1, elem_state_ = 0;
  const battle::Unit& unit = bunit(active_pc_);
  auto step = [](int& cursor, int count, int dir) { cursor = count > 0 ? ((cursor + dir) % count + count) % count : 0; };
  const int vdir = (down ? 1 : 0) - (up ? 1 : 0);
  const int hdir = (right ? 1 : 0) - (left ? 1 : 0);

  switch (ui_) {
    case Ui::Top: {
      // A versus Run asks first: Yes surrenders the battle.
      if (versus_run_ask_) {
        if (vdir != 0 || hdir != 0) {
          versus_run_cursor_ ^= 1;
          audio_.play_menu(1);
        }
        if (cancel || (ok && versus_run_cursor_ == 1)) {
          versus_run_ask_ = false;
          audio_.play_menu(6);
        } else if (ok) {
          versus_run_ask_ = false;
          audio_.play_menu(8);
          top_command_camera();
          pending_cmd_ = {};
          pending_cmd_.actor = active_pc_;
          pending_cmd_.kind = battle::Command::Kind::Run;
          execute(pending_cmd_);
        }
        break;
      }
      const int rows = battle_->swap_enabled() || versus_ ? 5 : 4;
      // A cursor remembered on the Swap row of a fight that has none.
      if (top_cursor_ >= rows) top_cursor_ = 0;
      if (companion_row_ >= 0) top_cursor_ = std::min(companion_row_, rows - 1);
      companion_row_ = -1;
      step(top_cursor_, rows, vdir);
      // Menu SFX 1 is the cursor tick.
      if (vdir != 0) audio_.play_menu(1);
      if (!ok) break;
      if (cursor_memory_ && active_pc_ >= 0 && active_pc_ < battle::kPcSlots) top_mem_[active_pc_] = top_cursor_;
      // Attack / Element confirmed (the element row may still be refused with 0x18 below); silent for the saved PC.
      if (top_cursor_ <= 1 && active_pc_ != saved_pc_) audio_.play_menu(8);
      const int command = top_row_command(top_cursor_, rows == 5, versus_);
      pending_cmd_ = {};
      pending_cmd_.actor = active_pc_;
      // Every command confirm turns the PC to the unit an enemy target cursor would start on (Defend and Run too; Defend keeps the yaw).
      // Swap does not: its list keeps the orbit, whose angle follows the PC's yaw.
      if (const std::vector<int> enemies = target_candidates(); command != kSwapCommand && command != kEndTurnCommand && !enemies.empty()) {
        vis_[static_cast<size_t>(active_pc_)].turn.on = false;
        face_toward(active_pc_, enemies[static_cast<size_t>(target_start(enemies))]);
      }
      if (command == 0) {
        pending_cmd_.kind = battle::Command::Kind::Attack;
        chain_.clear();
        // Target first, the PC runs up to it, then the hit percentages.
        enter_target(Tgt::Enemy);
        if (ui_ == Ui::Target) top_command_camera();
      } else if (command == 1) {
        pending_cmd_.kind = battle::Command::Kind::Element;
        open_element_menu_now();
        cell_ = elem_open_cell(unit, tables_->elements.size());
        // The row is dim (gauge below level 1 / nothing selectable): the menu does not open.
        if (cell_ < 0 || unit.stamina <= 0) {
          cell_ = 0;
          audio_.play_menu(0x18);
          break;
        }
        top_command_camera();
        ui_ = Ui::Element;
      } else if (command == 2) {
        top_command_camera();
        pending_cmd_.kind = battle::Command::Kind::Defend;
        execute(pending_cmd_);
      } else if (command == 3 && versus_) {
        audio_.play_menu(8);
        versus_run_ask_ = true;
        versus_run_cursor_ = 1;
      } else if (command == 3) {
        top_command_camera();
        pending_cmd_.kind = battle::Command::Kind::Run;
        execute(pending_cmd_);
      } else if (command == kEndTurnCommand) {
        audio_.play_menu(8);
        top_command_camera();
        pending_cmd_.kind = battle::Command::Kind::EndTurn;
        execute(pending_cmd_);
      } else if (battle_->swap_candidates(active_pc_).empty()) {
        // Nobody can come in: refused.
        audio_.play_menu(0x18);
      } else {
        audio_.play_menu(8);
        open_swap();
      }
      break;
    }
    // The HIT% box with the PC standing at the enemy and no hit running: a pick starts at once.
    case Ui::Chain:
      hit_box_input(ok, cancel, vdir, hit_pass);
      break;
    case Ui::Element: {
      // The plates are sliding: no input.
      if (!elem_slide_step(cell_ / data::kGridCols)) break;
      if (desc_.enabled) desc_text_.move(scroll_keys_.step);
      // Left / Right = previous / next pickable level (wrap, levels above the gauge or without a valid cell are skipped),
      // the slot index is kept and snapped to the nearest valid slot (up first); Up / Down = previous / next valid slot over the ten slots with
      // wrap (used cells are valid); confirm on a used cell is refused with SFX 0x18.
      const size_t nel = tables_->elements.size();
      int level = cell_ / data::kGridCols, slot = cell_ % data::kGridCols;
      if (hdir != 0) {
        const int nl = elem_step_level(unit, nel, level, hdir);
        if (nl >= 0) {
          level = nl;
          slot = std::max(0, elem_near_slot(unit, nel, level, slot));
        }
      } else if (vdir != 0) {
        const int ns = elem_step_slot(unit, nel, level, slot, vdir);
        if (ns >= 0) slot = ns;
      }
      // The grid cursor tick.
      if (level * data::kGridCols + slot != cell_) audio_.play_menu(1);
      cell_ = level * data::kGridCols + slot;
      // Leaving the list or opening the target ring ends the list's shot.
      if (cancel) {
        audio_.play_menu(6);
        end_camera_tasks();
        ui_ = engaged_ ? Ui::Chain : Ui::Top;
        break;
      }
      if (ok) {
        if (elem_valid(unit, nel, level, slot) && element_usable(active_pc_, cell_)) {
          pending_cmd_.cell = cell_;
          const bool creature_list = (unit.cells[static_cast<size_t>(cell_)] & 0x3FFF) == 0xEE;
          // Nobody on the ring (Revive with no one knocked out): refused, the list stays open.
          if (!creature_list && target_candidates().empty()) {
            audio_.play_menu(0x18);
            break;
          }
          // The cell confirmed.
          audio_.play_menu(0x28);
          // Element 0xEE opens the creature list, no target ring.
          if (creature_list) {
            // The header float runs as for any element: the element-name
            // banner floats to (8, 22) above the open list.
            hdr_on_ = true, hdr_cell_ = cell_, hdr_.reset((tick_count_ >> 2) & 3);
            open_dopple();
            break;
          }
          // The header float takes over the drawing of the plate (starting from the list's pulse index).
          hdr_on_ = true;
          hdr_cell_ = cell_;
          hdr_.reset((tick_count_ >> 2) & 3);
          end_camera_tasks();
          enter_target(target_mode(cell_));
        } else {
          audio_.play_menu(0x18);
        }
      }
      break;
    }
    // The cursor (col, row, first row) walks the 2 x 6 window, empty cells too
    // (confirm refuses an empty entry), and the window scrolls one row:
    case Ui::Dopple: {
      //  Right: col 0 -> 1; col 1 -> col 0 of the next row; past row 5 -> col 0, row 5 and the scroll step below.
      //  Down: row + 1; past row 5 -> row 5 and the scroll step.
      //  scroll step: if (named - 11) / 2 < top + 1 nothing more; else top + 1, at most dop_max_.
      //    `named` counts the finished inline names, so once the names are in the gate is (names - 11) / 2 = the last row that
      //    leaves no empty row: max top = (n + 1 - 11) / 2 for n creatures.
      //  Left: col 1 -> 0; col 0 -> col 1 and the Up step.  Up: row - 1; at row 0 top - 1; at top 0 nothing.
      // Example (32 pool bits): Down x 18 from the top: row 0..5, then top 1..11 one per press, top stays 11 = (33 - 11) / 2;
      // Right at (1, 5) top 11 -> (0, 5); Up walks back row 5..0 then top 11..0. With all 256 bits the byte count wraps to 0: no scroll.
      dop_type_step();
      const int entry_count = static_cast<int>(dop_list_.size());
      const int before = dop_top_ * 2 + dop_cur_;
      int col = dop_cur_ & 1, row = dop_cur_ >> 1;
      auto scroll_down = [&] {
        row = 5;
        if ((dop_named_ - 11) / 2 < dop_top_ + 1) return;
        dop_top_ = std::min(dop_top_ + 1, dop_max_);
      };
      auto step_up = [&] {
        if (row > 0) --row;
        else if (dop_top_ > 0) --dop_top_;
      };
      if (hdir > 0) {
        if (col == 0) {
          col = 1;
        } else {
          col = 0;
          if (row < 5) ++row;
          else scroll_down();
        }
      } else if (vdir > 0) {
        if (row < 5) ++row;
        else scroll_down();
      } else if (hdir < 0) {
        if (col == 1) col = 0;
        else col = 1, step_up();
      } else if (vdir < 0) {
        step_up();
      }
      dop_cur_ = row * 2 + col;
      if (dop_top_ * 2 + dop_cur_ != before) audio_.play_menu(1);
      const int pick = dop_top_ * 2 + dop_cur_;
      // Cancel: back to the element list.
      if (cancel) {
        audio_.play_menu(6);
        ui_ = Ui::Element;
        break;
      }
      if (!ok) break;
      // Confirm: an entry (not an empty cell) is taken unless it is the character's own form while the character already wears it.
      // A pool slot past the 220-row creature table (forged saves only) is refused here as well.
      if (pick >= entry_count || (pick == 0 && unit.form < 0) || (dop_list_[static_cast<size_t>(pick)] >= static_cast<int>(battle::kDoppleTable.size()))) {
        audio_.play_menu(0x18);
        break;
      }
      audio_.play_menu(0x28);
      pending_form_ = dop_list_[static_cast<size_t>(pick)];
      pending_form_unit_ = active_pc_;
      // The header floats since the cell confirm and keeps floating.
      if (!hdr_on_) hdr_on_ = true, hdr_cell_ = cell_, hdr_.reset((tick_count_ >> 2) & 3);
      // The caster only.
      pending_cmd_.target = active_pc_;
      execute(pending_cmd_);
      break;
    }
    case Ui::Swap: {
      const int before = swap_cur_;
      step(swap_cur_, static_cast<int>(swap_list_.size()), vdir);
      if (swap_cur_ != before) audio_.play_menu(1);
      if (cancel) {
        audio_.play_menu(6);
        ui_ = Ui::Top;
        break;
      }
      if (!ok || swap_list_.empty()) break;
      audio_.play_menu(0x28);
      top_command_camera();
      pending_cmd_.kind = battle::Command::Kind::Swap;
      pending_cmd_.swap_in = swap_list_[static_cast<size_t>(swap_cur_)];
      execute(pending_cmd_);
      break;
    }
    case Ui::Target:
      if (tgt_mode_ == Tgt::Enemy || tgt_mode_ == Tgt::Ally) {
        const int before = target_cursor_;
        target_cursor_ = target_step(hdir);
        // The target cursor tick.
        if (target_cursor_ != before) {
          audio_.play_menu(1);
          log::debug("battle: target cursor unit {}", targets_[static_cast<size_t>(target_cursor_)]);
        }
      }
      // Triangle in the attack / element target selection flips the camera mode (NORMAL <-> DYNAMIC), ends the running camera shot and plays
      // SFX 0x16; the menu camera glides to the new mode's shot.
      if (triangle) {
        cam_dynamic_ = !cam_dynamic_;
        camera_.kill_shot();
        audio_.play_menu(0x16);
      }
      if (cancel) {
        audio_.play_menu(6);
        hdr_on_ = false;
        if (pending_cmd_.kind == battle::Command::Kind::Attack) saved_pc_ = -1;
        ui_ = pending_cmd_.kind == battle::Command::Kind::Element ? Ui::Element : Ui::Top;
        pending_cmd_.chain.clear();
        break;
      }
      // L1 / R1 in the attack target ring pass the menu to the previous / next PC (switch_active_pc).
      if (const int shoulder = (act(Action::SelectRight) || pad(SDL_GAMEPAD_BUTTON_RIGHT_SHOULDER) ? 1 : 0) -
                               (act(Action::SelectLeft) || pad(SDL_GAMEPAD_BUTTON_LEFT_SHOULDER) ? 1 : 0);
          shoulder != 0 && pending_cmd_.kind == battle::Command::Kind::Attack) {
        switch_active_pc(shoulder);
        break;
      }
      if (ok && !targets_.empty()) {
        pending_cmd_.target = targets_[static_cast<size_t>(target_cursor_)];
        // The saved PC confirms its attack target in silence and stays saved on the saved target; any other confirm ends the saving.
        const bool saved = pending_cmd_.kind == battle::Command::Kind::Attack && active_pc_ == saved_pc_;
        if (!saved) audio_.play_menu(0x28);
        if (!saved || pending_cmd_.target != saved_target_) saved_pc_ = -1;
        // The caster remembers its last confirmed enemy; a party target leaves the memory alone.
        if (active_pc_ >= 0 && active_pc_ < battle::kPcSlots && pending_cmd_.target >= battle::kPcSlots) tgt_mem_[active_pc_] = pending_cmd_.target;
        if (pending_cmd_.kind == battle::Command::Kind::Attack) begin_engage(active_pc_, pending_cmd_.target);
        else {
          if (engaged_) engaged_after_cast_ = true;
          execute(pending_cmd_);
        }
      }
      break;
    default: break;
  }
}

// ------------------------------------------------------------------------------------------------------------ menus
// Run every time the HIT% menu is (re)opened and its percentages are recomputed: with the
// option "Accuracy Selection" = Auto the cursor jumps to the
// strongest hit k = 2, 1, 0 whose chance is above 79 % and whose stamina need is met: 10 * (k + 1), or when fatigued
// (status 0x2000) 35 / 22 / 10 (1000 / 40 + 10, 500 / 40 + 10, 10). No such strength: the cursor stays where it is.
// With the option on Manual nothing happens. The rule lives in Battle::auto_hit_level.
void BattleView::chain_auto_cursor() {
  const battle::Unit& unit = bunit(active_pc_);
  // A versus battle never reopens the menu on a dim Element row (a cursor left there on an earlier turn): it goes to the hits.
  if (versus_ && chain_cursor_ == 3 && (elem_open_level(unit, tables_->elements.size()) < 0 || unit.gauge < 0 || unit.stamina == 0)) chain_cursor_ = 2;
  if (!auto_accuracy_) {
    if (versus_)
      while (chain_cursor_ > 0 && battle_->chain_cost(chain_cursor_, unit) > unit.stamina) --chain_cursor_;
    return;
  }
  const int hit_level = auto_hit_level(active_pc_, engaged_target_, false);
  if (hit_level >= 0) {
    chain_cursor_ = hit_level;
    return;
  }
  // Never rest on a row that cannot be paid.
  while (chain_cursor_ > 0 && battle_->chain_cost(chain_cursor_, unit) > unit.stamina) --chain_cursor_;
}

// The PS1 battle window (the HD 'win1' skin = battle_04.tim, 64 x 16 PS1 px,
// drawn at 4 HD px per PS1 px): around an interior rect the eight skin pieces of 8 px (u 0..16 top / bottom edge halves, 16..24 left, 24..32 right,
// 32..40 / 40..48 the corner pairs, v 0..8 upper / 8..16 lower) and the interior tile (u 48..64). A primitive with the semi-transparency flag is drawn
// subtractive (ABR 2, 0x40 in the tpage word) only on the texels with the STP bit (the grey 156 fill and edge bodies: B - 156); the others (the 131
// grey frame line and the 222 / 205 / 205 highlight) are opaque. Outer rect in canvas units.
void BattleView::add_skin_box(float x, float y, float w, float h) {
  // Shared edge coordinates (the neighbouring quads use the very same floats, no rounding seam) and UVs inset by half a texel (the sampler is linear: a quad
  // must not blend in the texels of the next tile, which are the opaque frame lines / the other STP class and showed as thin gaps in the fill).
  const float ex = 8 * kPs1Px, ey = 8 * kRowScale, x0 = x, x1 = x + ex, x2 = x + w - ex, x3 = x + w, y0 = y, y1 = y + ey, y2 = y + h - ey, y3 = y + h;
  struct Piece {
    float x, y, w, h;
    // Texels / 256, 64.
    float u0, v0, u1, v1;
  };
  constexpr float hu = 0.5f / 256.0f, hv = 0.5f / 64.0f;
  auto pc = [&](float ax, float ay, float bx, float by, float tu0, float tv0, float tu1, float tv1) {
    return Piece{ax, ay, bx - ax, by - ay, tu0 + hu, tv0 + hv, tu1 - hu, tv1 - hv};
  };
  const Piece pieces[9] = {pc(x1, y1, x2, y2, 192 / 256.f, 0, 1, 1),
                           pc(x1, y0, x2, y1, 0, 0, 64 / 256.f, 0.5f),
                           pc(x1, y2, x2, y3, 0, 0.5f, 64 / 256.f, 1),
                           pc(x0, y1, x1, y2, 64 / 256.f, 0, 96 / 256.f, 1),
                           pc(x2, y1, x3, y2, 96 / 256.f, 0, 128 / 256.f, 1),
                           pc(x0, y0, x1, y1, 128 / 256.f, 0, 160 / 256.f, 0.5f),
                           pc(x2, y0, x3, y1, 160 / 256.f, 0, 192 / 256.f, 0.5f),
                           pc(x0, y2, x1, y3, 128 / 256.f, 0.5f, 160 / 256.f, 1),
                           pc(x2, y2, x3, y3, 160 / 256.f, 0.5f, 192 / 256.f, 1)};
  // The interior is drawn as the same subtractive grey as the status panels' base (waku-99: B - 153) from a flat white texture, whatever classes the skin
  // texture's texels fall in (a replaced battle_04 without the STP bit would otherwise make the fill opaque).
  add_img(white_, pieces[0].x, pieces[0].y, pieces[0].w, pieces[0].h, 0, 0, 1, 1, 0xFF999999u, 3);
  for (size_t i = 1; i < 9; ++i) add_img(hud_[kHSkinSemi], pieces[i].x, pieces[i].y, pieces[i].w, pieces[i].h, pieces[i].u0, pieces[i].v0, pieces[i].u1, pieces[i].v1, 0xFFFFFFFFu, 3);
  for (size_t i = 1; i < 9; ++i) add_img(hud_[kHSkinOpaque], pieces[i].x, pieces[i].y, pieces[i].w, pieces[i].h, pieces[i].u0, pieces[i].v0, pieces[i].u1, pieces[i].v1);
}

// battle_11.png holds the two frames side by side: the full diamond in the left 9 of 16 columns, the turned one in the right 7. Both frames
// share the top-left corner.
void BattleView::add_menu_cursor(float x, float y) {
  if (ps1_hud_) {
    // The disc's cursor sheet 0x0C, frames 1 / 2.
    add_sheet_at(0x0C, ((tick_count_ >> 4) & 1) + 1, x / kPs1Px, y / kRowScale);
    return;
  }
  if (((tick_count_ >> 4) & 1) == 0)
    add_img(hud_[kHDiamond], x, y, 9 * kPs1Px, 8 * kRowScale, 0, 0, 0.5625f, 1);
  else
    add_img(hud_[kHDiamond], x, y, 7 * kPs1Px, 8 * kRowScale, 0.5625f, 0, 1, 1);
}

// The command window opening: its rect (x 36, bottom y 204) grows 3 px wide and 3 x 36 / 52 px high per tick up to 52 x 36, and every tick
// before it is full draws only the white chamfered outline from (x - 6, y - h - 6) to (x + w + 4, y + 5); the box itself comes with the top menu.
void BattleView::build_entry_outline() {
  if (entry_pc_ < 0 || entry_live_ >= 0 || entry_age_ < 1 || entry_age_ >= kEntryGrowTicks || finish_ != Finish::None) return;
  constexpr int kX = 36, kBottom = 204, kW = 52, kH = 36;
  const int w = std::min(3 * entry_age_, kW), h = std::min((3 * entry_age_ * ((kH << 8) / kW)) >> 8, kH);
  const size_t outline0 = op_count();
  add_box(static_cast<float>(kX - 6) * kPs1Px, static_cast<float>(kBottom - h - 6) * kRowScale, static_cast<float>(w + 11) * kPs1Px, static_cast<float>(h + 12) * kRowScale, false);
  set_group(outline0, -1, -21 * kPs1Px);
}

void BattleView::build_command_ui() {
  const battle::Battle& battle_state = *battle_;
  const int li = std::clamp(static_cast<int>(lang_), 0, 5);
  const bool jp = li == 5;
  // While an element plays, its name plate stays on screen at the top-left with the tech title
  // (style 0x80081 = 0x81 on layer 1, centred, colour 0x757575, y = plate + 3).
  // Header plate art: the element colour's battle_08_<T>_3 plate (the same 120 x 16 sprite as the list's idle
  // plates) at PS1 (8, 22), or - for an item-like action (mode 5) - the battle_08_93 plate whatever the colour.
  auto header_plate = [&](const data::ElemRec& er, float y) {
    if (er.mode() == 5) {
      if (ps1_hud_) add_sheet(0xB4, 1, 8, y);
      else add_img(eplate_item_, 8 * kPs1Px, y * kRowScale, 120 * kPs1Px, 16 * kRowScale);
      return;
    }
    const int ci = data::colour_index_of_bit(er.colour_bit());
    const int pc = ci >= 0 && ci < 6 ? ci : (er.colour_bit() & 0xFC) == 0xFC ? 6 : -1;
    // The 140-plate table: unused set, frame 3 (steady).
    if (pc >= 0) add_name_plate(false, pc, 3, 8, y);
    add_plate_symbol(pc, 8, y);
  };
  const bool act_hdr = act_.phase != Act::Phase::None && !act_.ev.empty() && act_.ev.front().kind == battle::ActionEvent::Kind::Element && act_.actor >= 0;
  // Any unit: the action covers PCs and enemies. An element with record byte 0 bit 0x80 (death casts, form changes, boss moves such as the
  // Dragon God's dive) shows no header; one without a colour byte shows no title.
  if (act_hdr) {
    // The action start hands the same plate over, fixed at (8, 22).
    hdr_on_ = false;
    cast_header_from_ = op_count();
    const int id = act_.ev.front().element;
    if (id > 0 && static_cast<size_t>(id) < tables_->elements.size() && !(tables_->elements[static_cast<size_t>(id)].b(0) & 0x80)) {
      header_plate(tables_->elements[static_cast<size_t>(id)], 22);
      // Header: title text x 0x44, y = plate + 3: name + "%+d".
      if (element_colour(id, act_.actor) & 0xFC)
        btext(0x81, import::utf8_to_u32(elem_label(element_name(id), tables_->elements[static_cast<size_t>(id)], act_.ev.front().row)),
              0x44, 22 + 3, 0x757575);
    }
    cast_header_to_ = op_count();
  } else if (hdr_on_ && hdr_cell_ >= 0 && hdr_cell_ < data::kGridCells && active_pc_ >= 0) {
    // Cast header float: from the confirm in the list the chosen plate floats to (8, 22) and stays through the
    // target ring; in state 0 the other plates of the level fold away.
    const battle::Unit& cu = bunit(active_pc_);
    const int id = cell_element(active_pc_, hdr_cell_);
    if (id > 0 && static_cast<size_t>(id) < tables_->elements.size()) {
      const int row_y = 60 + 15 * (hdr_cell_ % data::kGridCols);
      const float y = static_cast<float>(hdr_.plate_y(row_y));
      if (hdr_.state == 0 && hdr_.fold_frame() > 0) {
        for (const int idx : level_slots(hdr_cell_ / data::kGridCols)) {
          if (idx == hdr_cell_) continue;
          const data::ElemRec& oe = tables_->elements[static_cast<size_t>(cell_element(active_pc_, idx))];
          const int oci = data::colour_index_of_bit(oe.colour_bit());
          const int opc = oci >= 0 && oci < 6 ? oci : (oe.colour_bit() & 0xFC) == 0xFC ? 6 : -1;
          const bool used = cu.used[static_cast<size_t>(idx)] || element_greyed(active_pc_, idx);
          if (opc >= 0)
            add_name_plate(used, opc, hdr_.fold_frame(), 8, 60.0f + 15.0f * static_cast<float>(idx % data::kGridCols));
        }
      }
      header_plate(tables_->elements[static_cast<size_t>(id)], y);
      btext(0x81, import::utf8_to_u32(elem_label(element_name(id), tables_->elements[static_cast<size_t>(id)], hdr_cell_ / data::kGridCols)), 0x44, y + 3, 0x757575);
    }
  }
  if (active_pc_ >= 0 && ui_ == Ui::Dopple) build_dopple_ui();
  if (active_pc_ >= 0 && ui_ == Ui::Swap) build_swap_ui();
  build_entry_outline();
  build_hit_meter();
  if (active_pc_ < 0 || !(ui_ == Ui::Top || hit_box_shown() || ui_ == Ui::Element || ui_ == Ui::Target)) return;
  const battle::Unit& unit = bunit(active_pc_);
  // Command window (white-bordered black box at PS1 (28, 160), 68 x 51.2; rows 10 px apart, the animated red diamond cursor left of the row).
  // The box is the PS1's own line box in both art modes. Top: Attack / Element / Defend / Run Away (sheet 0x04 g1..4,
  // XLAT 0x10002 -> style 2, gn_70 x 0.425). Engaged (the PC stands at its target): "1-(92%)" "2-(79%)" "3-(69%)" + Element, with the "HIT%"
  // caption; a strength the stamina cannot pay is dimmed.
  const size_t cmd0 = op_count();
  if (menu_live() || hit_box_shown()) {
    // A pickable level exists (used cells count).
    const bool any_element = elem_open_level(unit, tables_->elements.size()) >= 0;
    // Row colours (PS1 colour words 0x808080 white / 0x8080 yellow / 0x404040 dim, remapped for the HD text):
    //  top menu: Attack dim at stamina 0; Element dim when the gauge is below 0, at stamina 0 or when no cell is usable; the cursor row is
    //  not recoloured.
    //  chain menu: by stamina / 10 and row -> dim when the row's cost exceeds the whole stamina points, YELLOW for the row whose
    //  cost equals them (the last affordable hit), white below; fatigued (status 0x2000): thresholds 1.2 / 2.5 / 3.7 (dim below, yellow within
    //  +1.2, white above), and without their red part while the PC has hi status 0x20000 (no stamina cost). Element: dim when gauge < 0 /
    //  stamina 0 / no usable cell.
    constexpr u32 kDim = 0x404040, kYellowWord = 0x008080, kWhiteWord = 0x808080;
    // Party swap, or a versus battle's End Turn, adds a fifth top row: the box grows upward by one row pitch.
    const int rows = ui_ == Ui::Top && (battle_state.swap_enabled() || versus_) ? 5 : 4;
    const float lift = 10.0f * static_cast<float>(rows - 4);
    const float bx = 28 * kPs1Px, by = (160 - lift) * kRowScale, bw = 68 * kPs1Px;
    // The PS1's box at (28, 160), 52 rows tall, growing up by the 10-row pitch.
    add_skin_box(bx, by, bw, (52 + lift) * kRowScale);
    const int cur = ui_ == Ui::Top ? top_cursor_ : chain_cursor_;
    const bool fatigued = (unit.lo & battle::st::kFatigued) != 0;
    const u32 hit_row_mask = battle_->costs_waived(unit) ? 0xFFFF00u : 0xFFFFFFu;
    // The translated text clears bit 16; JP keeps the JP font.
    const int cmd_flags = jp ? 0x10002 : 2;
    for (int k = 0; k < rows; ++k) {
      // PS1 row of the HD text.
      const float yl = 166.2f - lift + 10.0f * static_cast<float>(k);
      const bool sel = k == cur;
      u32 row_colour = kWhiteWord;
      std::u32string label;
      const int command = top_row_command(k, rows == 5, versus_);
      if (ui_ == Ui::Top && command == kEndTurnCommand) {
        label = kEndTurnLabel[li];
      } else if (ui_ == Ui::Top && command == kSwapCommand) {
        label = kSwapLabel[li];
        if (battle_state.swap_candidates(active_pc_).empty()) row_colour = kDim;
      } else if (ui_ == Ui::Top) {
        label = kCommand[li][command];
        if (command == 0 && unit.stamina == 0) row_colour = kDim;
        if (command == 1 && (!any_element || unit.gauge < 0 || unit.stamina == 0)) row_colour = kDim;
      } else if (k < 3) {
        const int pct = hit_chance_shown_for(active_pc_, engaged_target_, k);
        // JP: the cmnmes key 弱－(　　％) / 中 / 強 with the percentage in its blanks; else the frame's glyphs below.
        static const char32_t* kStrengthJp[3] = {U"弱－(", U"中－(", U"強－("};
        label = jp ? kStrengthJp[k] + digits_u32(pct) + U" ％)" : std::u32string();
        if (fatigued) {
          static const int kThr[3] = {12, 25, 37};
          row_colour = unit.stamina < kThr[k] ? kDim : unit.stamina < kThr[k] + 12 ? kYellowWord : kWhiteWord;
        } else {
          const int pts = std::clamp(unit.stamina / 10, 0, 7), cost = k + 1;
          row_colour = cost > pts ? kDim : cost == pts ? kYellowWord : kWhiteWord;
        }
      } else {
        label = kCommand[li][1];
        if (!any_element || unit.gauge < 0 || unit.stamina == 0) row_colour = kDim;
      }
      const u32 mask = ui_ != Ui::Top && k < 3 ? hit_row_mask : 0xFFFFFFu;
      // Disc mode: the row is a battle-font frame (top menu 1..4; HIT% rows 7..9 "N-(  %)" with the percentage's digits at x 63 / 70,
      // Element 2) at PS1 (44, 166 + 10 row), in the row's colour word; the cursor's top-left at (34, the row's y).
      const int row_frame = ui_ == Ui::Top ? (command <= 3 ? command + 1 : 0) : k < 3 ? k + 7 : 2;
      const float row_y = 166.0f + 10.0f * static_cast<float>(k) - lift;
      if (sel && ps1_hud_) add_menu_cursor(34 * kPs1Px, row_y * kRowScale);
      else if (sel) add_menu_cursor(32.5f * kPs1Px, (yl + 0.58f) * kRowScale);
      if (ps1_hud_ && row_frame > 0) {
        add_sheet(0x04, row_frame, 44, row_y, row_colour & mask);
        if (ui_ != Ui::Top && k < 3) {
          // The sheet frame has room for two digits only.
          const int pct = std::min(hit_chance_shown_for(active_pc_, engaged_target_, k), 99);
          if ((pct / 10) % 10 != 0) add_sheet(0x04, (pct / 10) % 10 + 101, 63, row_y, row_colour & mask);
          add_sheet(0x04, pct % 10 + 101, 70, row_y, row_colour & mask);
        }
        continue;
      }
      if (!jp && ui_ != Ui::Top && k < 3) {
        // The HIT% row as RDE writes the sheet frame "N-(  %)": character c of it at x 44 + c x pitch (6.73 PS1 px in HD art, 6.45 in
        // Classic art, whatever the glyph's own advance), the percentage's digits at x 63 / 70 as the frame's digit sprites (no tens digit
        // when it is 0). The always-hit cheat's 100 packs three digits at a 5.5 pitch from x 62, with "%)" moved 2 px right after them.
        const int pct = hit_chance_shown_for(active_pc_, engaged_target_, k);
        const u32 ink = remap_text_colour(row_colour) & mask;
        const float pitch = hd_ ? 6.73f : 6.45f;
        const std::u32string frame = std::u32string(1, static_cast<char32_t>(U'1' + k)) + U"-(  %)";
        const float tail_shift = pct >= 100 ? 2.0f : 0.0f;
        for (size_t c = 0; c < frame.size(); ++c) {
          if (frame[c] == U' ') continue;
          const float shift = c >= 5 ? tail_shift : 0.0f;
          btext(cmd_flags, std::u32string(1, frame[c]), 44 + pitch * static_cast<float>(c) + shift, yl, ink);
        }
        if (pct >= 100) {
          const std::u32string text = digits_u32(pct);
          for (size_t c = 0; c < text.size(); ++c) btext(cmd_flags, text.substr(c, 1), 62 + 5.5f * static_cast<float>(c), yl, ink);
          continue;
        }
        if ((pct / 10) % 10 != 0) btext(cmd_flags, digits_u32((pct / 10) % 10), 63, yl, ink);
        btext(cmd_flags, digits_u32(pct % 10), 70, yl, ink);
        continue;
      }
      // Disc mode: a row the sheet lacks (party swap, End Turn) in the PS1 font, level with the sheet rows (the USA font's capitals
      // start one pixel below the line, the Japanese glyphs on it).
      btext(cmd_flags, label, 44, ps1_hud_ ? row_y - (jp ? 0.0f : 1.0f) : yl, remap_text_colour(row_colour) & mask);
    }
    if (hit_box_shown() && ps1_hud_) {
      add_sheet(0x04, 10, 84, 166);
    } else if (hit_box_shown()) {
      // "HIT%" caption: battle-osak-010 (50 x 9 PS1 px leader line, drawn at (x, y - 8)) with the caption
      // (命中率 / "HIT%" per language, flags 0x10002, colour 0x757575) above it; the JP glyphs stand 4 lines higher, clear of the line.
      add_img(hud_[kHOsak], 82 * kPs1Px, 153.6f * kRowScale, 62 * kPs1Px, 10 * kRowScale);
      btext(cmd_flags, kHitCaption[li], 93, 149 - (jp ? 3.7f : 0.0f), 0x757575);
    }
  }
  // WideHudEdges: the command box (PS1 x 28, HIT% caption to 144) moves 21 px further out so its left margin equals the field-effect ring's (7 PS1 px).
  set_group(cmd0, -1, -21 * kPs1Px);
  // Top menu: the command under the cursor as a headline (sheet 0x00 g1..4, style 0xA) right-aligned at PS1 (300, 22); Japanese shows the
  // English words. The right group.
  if (ui_ == Ui::Top) {
    if (menu_live()) {
      const size_t caption0 = op_count();
      const int command = top_row_command(top_cursor_, battle_state.swap_enabled(), versus_);
      const char32_t* caption = command == kEndTurnCommand ? kEndTurnLabel[jp ? 0 : li]
                                : command == kSwapCommand  ? kSwapLabel[jp ? 0 : li]
                                : jp                       ? kCommandCaptionJp[command & 3]
                                                           : kCommand[li][command & 3];
      // Disc mode: the headline sheet 0x00 (frames 1..4), added at a dim grey.
      if (ps1_hud_ && command <= 3) add_sheet(0x00, command + 1, 300, 22, 0x606060, 2);
      else btext(0xA, caption, 300, 22, 0);
      set_group(caption0, 1);
    }
    build_status_plates(active_pc_, true);
  }
  if (ui_ == Ui::Element) build_element_ui();
  if (ui_ == Ui::Target) build_target_ui();
}

// [Cheats] EnemyHpBars. `over_enemy` asks for the bars over the units, else for the target window's; the setting's placement decides which
// of the two are on.
bool BattleView::enemy_hp_bar_on(int unit, bool over_enemy) const {
  const platform::Cheats& cheats = platform::cheats();
  if (cheats.enemy_hp_mode == platform::EnemyHpMode::Off) return false;
  if (cheats.enemy_hp_place == (over_enemy ? platform::EnemyHpPlace::Window : platform::EnemyHpPlace::Enemies)) return false;
  const battle::Unit& tu = bunit(unit);
  const bool defeated = cheats.enemy_hp_mode == platform::EnemyHpMode::Defeated && enemy_defeated_ && enemy_defeated_(tu.src_id);
  return tu.present && bhud::enemy_hp_shown(static_cast<int>(cheats.enemy_hp_mode), !tu.pc, versus_, defeated);
}

// The bar copies the stamina bar's build: a black 1 px frame round a track, the fill inside it in the HP bar tone (green, yellow at half,
// orange at a quarter, red at an eighth); the track is dark grey so the lost part shows. It shows the HP the numbers have shown.
void BattleView::add_enemy_hp_bar(int unit, float x, float y, float width) {
  const battle::Unit& tu = bunit(unit);
  const int hp = vis_[static_cast<size_t>(unit)].hp_shown;
  const float bar_x = x * kPs1Px, bar_y = y * kRowScale, track = width - 2;
  add_rect(bar_x, bar_y, width * kPs1Px, 4 * kRowScale, col(0, 0, 0));
  add_rect(bar_x + kPs1Px, bar_y + kRowScale, track * kPs1Px, 2 * kRowScale, col(60, 60, 60));
  const int fill = bhud::enemy_hp_fill(hp, tu.max_hp, static_cast<int>(track));
  add_bar_fill(bar_x + kPs1Px, bar_y + kRowScale, track, static_cast<float>(fill), hp_flash_offset(unit, track), hp_bar_tone(hp, tu.max_hp));
}

// [Game] PartyHpBars: the stamina bar's build (a black 52 x 4 frame, a black track one pixel in and the fill) at (px + 8, py + 22), in the
// rows the grown panel frees between the lifted grid / level block and the HP digits. The fill is the shown HP's share of the maximum in
// the HP bar tones.
void BattleView::add_party_hp_bar(int unit, float px, float py) {
  constexpr float kWidth = 52, kTrack = kWidth - 2;
  const battle::Unit& unit_rec = bunit(unit);
  const int hp = vis_[static_cast<size_t>(unit)].hp_shown;
  const float bar_x = (px + 8) * kPs1Px, bar_y = (py + 22) * kRowScale;
  add_rect(bar_x, bar_y, kWidth * kPs1Px, 4 * kRowScale, col(0, 0, 0));
  add_rect(bar_x + kPs1Px, bar_y + kRowScale, kTrack * kPs1Px, 2 * kRowScale, col(0, 0, 0));
  const int fill = bhud::enemy_hp_fill(hp, unit_rec.max_hp, static_cast<int>(kTrack));
  add_bar_fill(bar_x + kPs1Px, bar_y + kRowScale, kTrack, static_cast<float>(fill), hp_flash_offset(unit, kTrack), hp_bar_tone(hp, unit_rec.max_hp));
}

// The panel frame's ops from `from` on, cut into three bands by the panel's rows: above py + kPanelSplitTop (the slanted corner) the band
// moves up by `lift` rows, below py + kPanelSplitBottom (the HP digits, the stamina bar and the art's slot under it) it stays, and the
// band between, plain side edges only, stretches to fill the rows freed.
void BattleView::stretch_panel_frame(size_t from, float py, float lift) {
  if (lift <= 0.0f || from >= ops_.size()) return;
  const float split_top = (py + kPanelSplitTop) * kRowScale, split_bottom = (py + kPanelSplitBottom) * kRowScale, rise = lift * kRowScale;
  const float stretch = (split_bottom - split_top + rise) / (split_bottom - split_top);
  auto moved = [&](float y) { return y >= split_bottom ? y : y <= split_top ? y - rise : split_bottom - (split_bottom - y) * stretch; };
  std::vector<Op> frame(std::make_move_iterator(ops_.begin() + static_cast<std::ptrdiff_t>(from)), std::make_move_iterator(ops_.end()));
  ops_.resize(from);
  for (const Op& op : frame) {
    const float bounds[4] = {op.y, std::clamp(split_top, op.y, op.y + op.h), std::clamp(split_bottom, op.y, op.y + op.h), op.y + op.h};
    for (int band = 0; band < 3; ++band) {
      if (bounds[band + 1] <= bounds[band] || op.h <= 0.0f) continue;
      Op piece = op;
      const float t0 = (bounds[band] - op.y) / op.h, t1 = (bounds[band + 1] - op.y) / op.h;
      piece.v0 = op.v0 + (op.v1 - op.v0) * t0;
      piece.v1 = op.v0 + (op.v1 - op.v0) * t1;
      piece.y = moved(bounds[band]);
      piece.h = moved(bounds[band + 1]) - piece.y;
      ops_.push_back(std::move(piece));
    }
  }
}

void BattleView::add_stamina_bar(int unit, float px, float py) {
  const float bar_x = (px + 8) * kPs1Px, bar_y = (py + 35) * kRowScale;
  add_rect(bar_x, bar_y, 52 * kPs1Px, 4 * kRowScale, col(0, 0, 0));
  add_rect(bar_x + kPs1Px, bar_y + kRowScale, 50 * kPs1Px, 2 * kRowScale, col(0, 0, 0));
  const bhud::StaminaFill fill = bhud::stamina_fill(bunit(unit).stamina);
  const u32 bar_colour = fill.colour == bhud::BarColour::Red ? col(255, 0, 0) : fill.colour == bhud::BarColour::Yellow ? col(255, 255, 0) : col(0, 255, 255);
  const float edge_offset = bar_flash_ ? stamina_flash_[static_cast<size_t>(unit)].edge(time_) - static_cast<float>(fill.width) : 0.0f;
  add_bar_fill(bar_x + kPs1Px, bar_y + kRowScale, 50, static_cast<float>(fill.width), edge_offset, bar_colour);
}

// The fill from canvas (left, top), then the flash's mark: a light red over the part lost, a light green over the part gained, lighter than
// the red and green fills so a mark still shows next to them.
void BattleView::add_bar_fill(float left, float top, float track, float fill, float edge_offset, u32 colour) {
  const bhud::FlashSpan span = bhud::flash_span(fill, edge_offset, track);
  if (span.fill > 0) add_rect(left, top, span.fill * kPs1Px, 2 * kRowScale, colour);
  if (span.mark_to > span.mark_from)
    add_rect(left + span.mark_from * kPs1Px, top, (span.mark_to - span.mark_from) * kPs1Px, 2 * kRowScale, span.gain ? col(160, 255, 160) : col(255, 110, 110));
}

float BattleView::hp_flash_offset(int unit, float track) const {
  const int max_hp = bunit(unit).max_hp;
  if (!bar_flash_ || max_hp <= 0) return 0.0f;
  const float shown = static_cast<float>(vis_[static_cast<size_t>(unit)].hp_shown);
  return (hp_flash_[static_cast<size_t>(unit)].edge(time_) - shown) * track / static_cast<float>(max_hp);
}

// [Game] BarChangeFlash: every unit's HP flash follows its shown HP and every party panel's stamina flash its bar's fill, whether a bar is
// drawn or not, so a bar shows a change from the moment it happened. Off: the flashes rest and the next value is taken as it is.
void BattleView::follow_bar_flashes() {
  for (int i = 0; i < battle::kUnits; ++i) {
    bhud::BarFlash& hp_flash = hp_flash_[static_cast<size_t>(i)];
    if (!bar_flash_ || !bunit(i).present) {
      hp_flash = {};
      if (i < battle::kPcSlots) stamina_flash_[static_cast<size_t>(i)] = {};
      continue;
    }
    hp_flash.follow(static_cast<float>(vis_[static_cast<size_t>(i)].hp_shown), time_);
    if (i < battle::kPcSlots) stamina_flash_[static_cast<size_t>(i)].follow(static_cast<float>(bhud::stamina_fill(bunit(i).stamina).width), time_);
  }
}

void BattleView::reset_bar_flashes(int unit) {
  hp_flash_[static_cast<size_t>(unit)] = {};
  if (unit < battle::kPcSlots) stamina_flash_[static_cast<size_t>(unit)] = {};
}

// The bars of the whole battle: above the head of each living enemy that is on stage, centred, 40 PS1 px wide, with "HP / max" over it when
// the numbers are on. Pinned to the 4:3 picture (group 2) like the target cursor, so they follow the unit with the camera.
void BattleView::build_enemy_hp_bars() {
  constexpr float kWidth = 40.0f;
  for (int i = 0; i < battle::kUnits; ++i) {
    const battle::Unit& tu = bunit(i);
    const Visual& visual = vis_[static_cast<size_t>(i)];
    // A bar whose number took the last HP stays while its flash shows the loss.
    if (!tu.present || tu.pc || !visual.has_model || !enemy_hp_bar_on(i, true)) continue;
    if (visual.hp_shown <= 0 && hp_flash_offset(i, kWidth - 2) <= 0.0f) continue;
    if (visual.fade <= 0.0f || fx_hidden_[static_cast<size_t>(i)] || unplaced_[static_cast<size_t>(i)] || anm_hidden(i)) continue;
    if (ghosted(i) && !entry_shown_[static_cast<size_t>(i)]) continue;
    const std::array<float, 3> world = unit_world(i, 1.0f);
    float cx = 0, cy = 0;
    if (!cam_.project(world[0], world[1] + visual.height, world[2], cx, cy)) continue;
    const float x = cx / kPs1Px, y = cy / kRowScale - 8.0f;
    const size_t from = op_count();
    add_enemy_hp_bar(i, x - kWidth / 2, y, kWidth);
    if (platform::cheats().enemy_hp_numbers) {
      const int hp = std::clamp(visual.hp_shown, 0, 99999);
      const std::u32string text = digits_u32(hp) + U"/" + digits_u32(std::clamp(tu.max_hp, 0, 99999));
      btext(0x85, text, x, y - 9.0f, hp_colour(hp, tu.max_hp));
    }
    set_group(from, 2);
  }
}

// Target selection, identical in both art modes:
//  * cursor: for every unit of the target list a camera-facing quad at the model's attach point 14, the four constant vertices
//    (-192, -704, -192) (192, -704, -192) (192, -320, -192) (-192, -320, -192) (y up = negative, z toward the camera) through the perspective
//    projection: a 384 x 384 square from 320 to 704 units above the point, 192 units closer to the eye, sized by the perspective (H / z); textured
//    with the battle_21.dds strips 0 / 2 / 1 / 3 for (frame counter >> 2) & 3;
//  * info window: waku-03 (96 x 48, subtractive) at (6, 163); the target label: the unit name in
//    style 0x85 (centred on x 0x37, shrunk to 86 px, colour 0x8A8A8A) or XLAT(敵全体 / 味方全体) in 0x10085 colour 0x959595; single target:
//    "HP" (10, 0xB3) style 0x10004 and "/" (0x37, 0xBB) style 4, the four "?" glyphs of each unknown value at x 0x1F + 6 k / 0x3F + 6 k, y 0xBB
//    (style 2), the sex glyph (at (0x1E, 0xC5): XLAT(♂ / ♀) has no rows, so 0x10002 keeps the JP font, x - 12,
//    y + 1), XLAT("属性:") at (0x30, 0xC6) with the language nudge, and the innate "●" (colour dot at (0x48, 0xC5), x + 7, y + 2, style 0xB);
//  * camera hint: at (0xF6, 0xE) the "NORMAL" / "DYNAMIC" text at (+27, +3) (flags 0x20003, colour 0x757575) and the camera icon at (+15, 0),
//    plus the button glyph of the camera key (12 x 12 at (0xF6, 0xE)): the pad icon, or in keyboard mode the key cap of the bound key from
//    ui/keyboard_<l>.png.
// [Cheats] EnemyColours: an enemy's innate colour icon is shown for every enemy, or only for those the collection has seen defeated.
bool BattleView::enemy_colour_shown(const battle::Unit& unit) const {
  if (unit.pc || data::colour_index_of_bit(static_cast<u8>(unit.innate & 0xFC)) < 0) return false;
  switch (platform::cheats().enemy_colours) {
    case platform::EnemyColours::Always: return true;
    case platform::EnemyColours::Defeated: return enemy_defeated_(unit.src_id);
    default: return false;
  }
}

void BattleView::build_target_ui(bool cam_hint) {
  if (targets_.empty()) return;
  // The name + HP block shows when the ring holds ONE living unit,
  // so a whole-range element on the last enemy shows that enemy; otherwise the side label picked by the element's target byte & 0xC0.
  const bool all = (tgt_mode_ == Tgt::EnemyAll || tgt_mode_ == Tgt::AllyAll) && targets_.size() > 1;
  bool both_sides = false;
  if (pending_cmd_.kind == battle::Command::Kind::Element && pending_cmd_.cell >= 0 && pending_cmd_.actor >= 0) {
    const int eid = cell_element(pending_cmd_.actor, pending_cmd_.cell);
    if (eid > 0 && static_cast<size_t>(eid) < tables_->elements.size()) {
      const battle::TargetSpec sp = battle::target_spec(tables_->elements[static_cast<size_t>(eid)]);
      both_sides = sp.party && sp.enemies;
    }
  }
  const int li = std::clamp(static_cast<int>(lang_), 0, 5);
  const bool jp = li == 5;
  // The DYNAMIC target camera draws no target cursor unless the element takes the whole range (record byte 4 bit 0x10); element targeting
  // then shows no status plates either (Attack targeting keeps them).
  const bool dynamic_bare = cam_dynamic_ && tgt_mode_ != Tgt::EnemyAll && tgt_mode_ != Tgt::AllyAll;
  static const int kStrip[4] = {0, 2, 1, 3};
  const int strip = kStrip[(tick_count_ >> 2) & 3];
  for (size_t k = 0; k < targets_.size() && !dynamic_bare; ++k) {
    if (!all && static_cast<int>(k) != target_cursor_) continue;
    const int target = targets_[k];
    const Visual& visual = vis_[static_cast<size_t>(target)];
    const std::array<float, 3> world = unit_world(target, 1.0f);
    std::array<float, 3> point{world[0], world[1] + visual.height, world[2]};
    float mx = 0, my = 0, mz = 0;
    // Model space (y down) -> world, as anchor_frame().
    if (visual.has_model && visual.pose.attach_now(14, 1.0f, mx, my, mz)) {
      const float yaw = std::atan2(-visual.face_x, -visual.face_z), cs = std::cos(yaw), sn = std::sin(yaw);
      point = {world[0] + mx * cs + mz * sn, world[1] - my, world[2] - mx * sn + mz * cs};
    }
    const std::array<float, 3> to_eye{point[0] - cam_.eye[0], point[1] - cam_.eye[1], point[2] - cam_.eye[2]};
    const float zc = dot(cam_.fwd, to_eye) - 192.0f;
    if (zc < 1.0f) continue;
    // PS1 px per unit at the quad's depth.
    const float kk = cam_.h / zc;
    // GTE screen (offset (160, 112)).
    const float cx = cam_.ox + cam_.h * dot(cam_.right, to_eye) / zc, cy = cam_.oy + cam_.h * dot(cam_.down, to_eye) / zc;
    // Columns at kPs1Px and rows at kRowScale, as every HUD sprite: the HUD rows are the picture's rows, so it lands on the enemy in
    // widescreen (x < 0 or > 1280 for the extra columns) and in 4:3.
    const float qx = (cx - 192.0f * kk) * kPs1Px, qy = (cy - 704.0f * kk) * kRowScale;
    const float qw = 384.0f * kk * kPs1Px, qh = 384.0f * kk * kRowScale;
    add_img(hud_[kHCursor], qx, qy, qw, qh, static_cast<float>(strip) * 0.25f + 0.0078125f, 0.04f, static_cast<float>(strip) * 0.25f + 0.25f, 0.96f);
    // Rides a unit of the 4:3 picture: never moved by the HUD edge groups.
    set_group(op_count() - 1, 2);
  }
  // info window
  if (!ps1_hud_) add_img(hud_[kHWaku03], 6 * kPs1Px, 163 * kRowScale, 96 * kPs1Px, 48 * kRowScale, 0, 0, 1, 1, 0xFFFFFFFFu, 1);
  const int tu_i = targets_[static_cast<size_t>(std::clamp(target_cursor_, 0, static_cast<int>(targets_.size()) - 1))];
  const battle::Unit& tu = bunit(tu_i);
  if (ps1_hud_) {
    const std::u32string side = !all ? std::u32string() : both_sides ? xlat("敵・味方全体", U"All Enemies/Allies")
                                                   : tgt_mode_ == Tgt::AllyAll ? xlat("味方全体", U"All Allies") : xlat("敵全体", U"All Enemies");
    ps1_target_info(tu_i, side);
    if (side.empty() && enemy_colour_shown(tu)) add_icon(data::colour_index_of_bit(static_cast<u8>(tu.innate & 0xFC)), 94.0f * kPs1Px, 0xAD * kRowScale, 36.0f);
  }
  // Side labels: 0xC0 = 敵・味方全体, 0x80 = 敵全体, 0x40 = 味方全体; translated: All Enemies/Allies | All Enemies | All Allies.
  if (all && !ps1_hud_)
    btext(jp ? 0x10085 : 0x85,
          both_sides ? xlat("敵・味方全体", U"All Enemies/Allies") : tgt_mode_ == Tgt::AllyAll ? xlat("味方全体", U"All Allies") : xlat("敵全体", U"All Enemies"), 0x37,
          0xA9, 0x959595);
  else if (!ps1_hud_) {
    // Script op 7D 1 shows the enemy's letter: "-A" outside JP, "・" + the full-width letter in JP.
    std::u32string nm = import::utf8_to_u32(tu.name);
    if (!tu.pc && tu.letter != 0 && brain_.vm() && brain_.vm()->menu_entry100()) {
      const char32_t letter = static_cast<char32_t>(U'A' + tu.letter - 1);
      nm += jp ? std::u32string(U"・") + static_cast<char32_t>(letter - U'A' + U'Ａ') : std::u32string(U"-") + letter;
    }
    btext(0x85, nm, 0x37, 0xA9, 0x8A8A8A);
    if (enemy_colour_shown(tu)) {
      const int slot = jp ? ui::font::kBattleJp : ui::font::kBattle;
      fonts_.prepare(slot, nm);
      const float width = std::min(fonts_.measure(slot, nm, ui::font::slot(slot).scale), 86.0f * kPs1Px);
      add_icon(data::colour_index_of_bit(static_cast<u8>(tu.innate & 0xFC)), std::min(0x37 * kPs1Px + width * 0.5f + 24.0f, 98.0f * kPs1Px), 0xAD * kRowScale, 36.0f);
    }
  }
  // The HP / sex / innate block needs status lo 0x400, the HP digits status lo 0x400000. Every unit has 0x400,
  // so the block is always drawn; 0x400000 (HP known) is a PC's from the start and an enemy's only from its
  // record or after an Infoscope (element 66) landed. Known HP: current right-aligned in six 8 px slots from x 5,
  // max left-aligned from 0x3F, all in the HP colour (<= 1/4 max 0x4080, <= 1/8 max 0x3080, else 0x808080); else "????". The sex glyph is group
  // `U+0x14 >> 14` (1 male, 2 female; rolled at spawn when the record has none); a second dot at x 0x50 shows the colour of the colour shield (merged hi
  // & 0x3F, U+1B4).
  if (!ps1_hud_ && !all && (tu.pc || (tu.lo & 0x400u))) {
    btext(jp ? 0x10004 : 4, xlat("ＨＰ", U"HP"), 10, 0xB3, 0x8A8A8A);
    // [Cheats] EnemyHpBars: the bar beside the HP label, and with the numbers on the digits even before an Infoscope.
    const bool hp_bar = enemy_hp_bar_on(tu_i, false);
    if (hp_bar) add_enemy_hp_bar(tu_i, 0x1E, 0xB5, 68);
    // HP known: every PC, an enemy only once an Infoscope landed on it. A versus battle never shows the other party's.
    if (versus_ ? tu_i < battle::kPcSlots : (tu.pc || (tu.lo & 0x400000u) || (hp_bar && platform::cheats().enemy_hp_numbers))) {
      // With the bar on the digits show the HP the numbers have shown, as the bar does.
      const int hp = std::clamp(hp_bar ? vis_[static_cast<size_t>(tu_i)].hp_shown : tu.hp, 0, 99999), mhp = std::clamp(tu.max_hp, 0, 99999);
      const u32 hpc = hp_colour(hp, mhp);
      btext(4, U"/", 0x37, 0xBB, hpc);
      const std::u32string cur = digits_u32(hp), mx = digits_u32(mhp);
      for (size_t k = 0; k < cur.size(); ++k) btext(4, cur.substr(k, 1), 5 + 8.0f * static_cast<float>(6 - cur.size() + k), 0xBB, hpc);
      for (size_t k = 0; k < mx.size(); ++k) btext(4, mx.substr(k, 1), 0x3F + 8.0f * static_cast<float>(k), 0xBB, hpc);
    } else {
      btext(4, U"/", 0x37, 0xBB, 0x8A8A8A);
      // HP unknown until an Infoscope landed.
      for (int k = 0; k < 4; ++k) {
        btext(2, U"?", 0x1F + 6.0f * static_cast<float>(k), 0xBB, 0x8A8A8A);
        btext(2, U"?", 0x3F + 6.0f * static_cast<float>(k), 0xBB, 0x8A8A8A);
      }
    }
    const int sex = tu.gender >> 14;
    if (sex == 1 || sex == 2) btext(0x10002, sex == 2 ? U"♀" : U"♂", 0x1E - 12, 0xC5 + 1, 0x8A8A8A);
    btext(jp ? 0x10002 : 2, kInnateLabel[li], 0x30 + kInnateDx[li], static_cast<float>(0xC6) - (jp ? 0.0f : 1.0f), 0x8A8A8A);
    // The innate byte's colour mask is bits 2..7 (bit 1 = absorbs its own colour).
    const int ci = data::colour_index_of_bit(static_cast<u8>(tu.innate & 0xFC));
    // Style 0xB: the colour word is not remapped.
    if (ci >= 0 && ci < 6 && element_symbols()) add_icon(ci, 0x53 * kPs1Px, 0xCA * kRowScale, 32.0f);
    else if (ci >= 0 && ci < 6) btext(0xB, U"●", 0x48 + 7, 0xC5 + 2, kInnateDot[ci]);
    const int cs = data::colour_index_of_bit(static_cast<u8>((tu.hi & 0x3Fu) << 2));
    // The colour shield's dot uses the same +7 / +2 nudge.
    if (cs >= 0 && cs < 6 && element_symbols()) add_icon(cs, 0x5B * kPs1Px, 0xCA * kRowScale, 32.0f);
    else if (cs >= 0 && cs < 6) btext(0xB, U"●", 0x50 + 7, 0xC5 + 2, kInnateDot[cs]);
  }
  // Camera mode hint and the cursor unit's status plates: not shown under the Dopplegang list. An element's ring shows the plates only while
  // it holds one unit and the cursor is drawn (not under the DYNAMIC camera, above).
  if (!cam_hint) return;
  if (pending_cmd_.kind != battle::Command::Kind::Element || (!all && !dynamic_bare)) build_status_plates(tu_i, false);
  const size_t hint0 = op_count();
  {
    const float hx = 0xF6, hy = 0xE;
    // Keyboard: the key cap of the Triangle (Menu) key.
    const int menu_button = platform::map_source(platform::active_map(), 3) & 7;
    if (ps1_hud_) {
      // Disc mode: the camera sheet 0x84: the glyph of the button on the camera function (frames 1..4 circle square triangle cross,
      // 7..10 L1 L2 R1 R2) and the camera icon with NORMAL / DYNAMIC (frames 5 / 6).
      static constexpr std::array<int, 8> kButtonFrame = {1, 4, 2, 3, 7, 9, 8, 10};
      add_sheet(0x84, kButtonFrame[static_cast<size_t>(menu_button)], hx, hy);
      add_sheet(0x84, cam_dynamic_ ? 6 : 5, hx, hy);
    } else if (kb_mode_) {
      const int cell = platform::keyboard_cell(platform::action_vk(platform::button_action(menu_button)));
      add_img(hud_[kHKeys], hx * kPs1Px, hy * kRowScale, 12 * kPs1Px, 12 * kRowScale, static_cast<float>(cell & 15) / 16.0f, static_cast<float>(cell >> 4) / 7.0f,
              static_cast<float>((cell & 15) + 1) / 16.0f, static_cast<float>((cell >> 4) + 1) / 7.0f);
    } else {
      // Pad: the glyph of the button on the Triangle function (Y by default: gamepad.png column 10, row 1).
      const int cell = platform::pad_glyph_cell(menu_button);
      const float col = static_cast<float>(cell % 13), row = static_cast<float>(cell / 13 * 2 + 1);
      add_img(hud_[kHPad], hx * kPs1Px, hy * kRowScale, 12 * kPs1Px, 12 * kRowScale, col / 13.0f, row / 4.0f, (col + 1.0f) / 13.0f, (row + 1.0f) / 4.0f);
    }
    if (!ps1_hud_) {
      add_img(hud_[kHCam], (hx + 15) * kPs1Px, hy * kRowScale, 12 * kPs1Px, 12 * kRowScale);
      btext(0x20003, cam_dynamic_ ? kCamDynamic[li] : kCamNormal[li], hx + 27, hy + 3, 0x757575);
    }
  }
  // The top-right hint: the right group.
  set_group(hint0, 1);
}

std::vector<int> BattleView::level_slots(int level) const {
  std::vector<int> out;
  if (active_pc_ < 0 || level < 0 || level >= data::kGridRows) return out;
  const battle::Unit& unit = bunit(active_pc_);
  for (int slot = 0; slot < data::kGridCols; ++slot) {
    const int idx = level * data::kGridCols + slot;
    const int id = unit.cells[static_cast<size_t>(idx)] & 0x3FFF;
    if (id != 0 && static_cast<size_t>(id) < tables_->elements.size() && unit.usable[static_cast<size_t>(idx)]) out.push_back(idx);
  }
  return out;
}

// The battle element menu (PS1 px), the same art in both modes except the minimap plates:
//  * grid minimap at (160 + 15 * level, 72 + 7 * slot), cells = grid plates in the element colour (HD art menuelem_N at 16 x 8, each
//    plate overlapping the top row of the next; Classic art the PS1 sheet's); the selected level's column blinks to
//    the empty plate, levels above the gauge are semi-transparent;
//  * the level's elements as name plates (battle-win4-large base + frame, 114 x 14 at x 11, one per valid slot at PS1 y 60 + 15 * slot, no
//    scrolling; coloured ends in the element colour; the selected slot's plate is the bright one); the names are tech-title entries (style
//    0x80081: 0x81 centred on the plate, y + 3; colour 0x757575, used cells 0x404040) with a "%+d" level-offset suffix;
//  * the description window at (160, 10) 152 x 52: the three sysmes 0x1A rows of the element (target type, description; style 1,
//    x 0xAB (JP 0xBB), y = row * 13 + 0x10, colour 0x757575).
//  No message window and no command box while it is open.
void BattleView::build_element_ui() {
  const battle::Unit& unit = bunit(active_pc_);
  const int sel_lvl = cell_ / data::kGridCols;
  // The plates on screen belong to the level the slide machine shows (elem_shown_: the old level while it slides out); the text, stock counts and the
  // selected highlight appear only once they rest (the slide machine is in state 0 and the shown level is the selected one).
  const int shown_lvl = elem_shown_ >= 0 ? elem_shown_ : sel_lvl;
  const bool rest = elem_state_ == 0 && shown_lvl == sel_lvl;
  const std::vector<int> slots = level_slots(shown_lvl);
  // Grid minimap: every cell of the battle copy as a grid plate (HD art menuelem_N, Classic art the PS1 sheet's plate; Chrono Cross the
  // rainbow one); the selected level's whole column swaps to the empty (dark) plate while (frame & 0x1f) > 0xf, whatever the cells'
  // colours, and back; levels above the gauge are drawn semi-transparent.
  const bool blink = (tick_count_ & 0x1f) > 0xf;
  // The minimap and the description window (PS1 x >= 158) form the right group.
  // One more level column appears per frame after opening, up to 8.
  for (int level = 0; level < std::min(data::kGridRows, elem_age_); ++level)
    for (int slot = 0; slot < data::kGridCols; ++slot) {
      const int idx = level * data::kGridCols + slot;
      const int id = unit.cells[static_cast<size_t>(idx)] & 0x3FFF;
      if (id == 0 || static_cast<size_t>(id) >= tables_->elements.size() || !unit.usable[static_cast<size_t>(idx)]) continue;
      const data::ElemRec& elem = tables_->elements[static_cast<size_t>(cell_element(active_pc_, idx))];
      const bool dark = blink && level == sel_lvl;
      const u8 a = level > unit.gauge ? 128 : 255;
      const float x = (160 + 15.0f * static_cast<float>(level)) * kPs1Px, y = (72 + 7.0f * static_cast<float>(slot)) * kRowScale;
      add_plate(dark ? -1 : plate_colour_of(elem.colour_bit()), x, y, 16 * kPs1Px, 8 * kRowScale, col(255, 255, 255, a));
      set_group(op_count() - 1, 1);
      if (element_symbols() && !dark) {
        add_icon(data::colour_index_of_bit(elem.colour_bit()), x + 8 * kPs1Px, y + 4 * kRowScale, 24.0f, level > unit.gauge ? 150 : 255);
        set_group(op_count() - 1, 1);
      }
    }
  // Name list: one plate per valid slot of the level at PS1 (11, 60 + 15 slot); the selected slot's plate is the
  // bright one; names are the tech-title entries with the level offset suffix; greyed (0x404040) when the cell is used.
  for (const int idx : slots) {
    const int slot = idx % data::kGridCols;
    // A tech that a party member's tech completes shows (and casts) the double / triple tech instead.
    const int id = cell_element(active_pc_, idx);
    const data::ElemRec& elem = tables_->elements[static_cast<size_t>(id)];
    // Used or colour-sealed = the greyed plate set + 0x404040 text.
    const bool used = unit.used[static_cast<size_t>(idx)] || element_greyed(active_pc_, idx);
    const bool sel = idx == cell_ && rest;
    // PS1 line of the plate.
    const float row_y = 60.0f + 15.0f * static_cast<float>(slot);
    // The plate is the battle_08_<T>_<n>.png sprite (used cells: battle_76; 120 x 16 PS1 px at (8, row_y)): the element colour (+ 7 when the cell
    // is greyed) names the sprite set, the frame n: the selected plate pulses 1, 2, 3, 2 every 4 ticks, the others stay on 3.
    // Every colour (0xFC) uses the rainbow set. The sprite plates cross-fade: each pulse frame is the keyframe of the middle of its
    // 4 ticks, and between two the next one is drawn over the current one by the share of the way there. The white set's frames 2 and 3
    // are both near white, so its 1, 2, 3, 2 cycle reads as a blink; it glows instead from frame 1 to frame 2 and back, frame 2 drawn
    // over frame 1 with an opacity that rises and falls linearly over the same 16 ticks.
    const int pc = plate_colour_of(elem.colour_bit());
    if (pc >= 0) {
      static const int kPulse[4] = {1, 2, 3, 2};
      constexpr int kWhitePlate = 1;
      // While sliding every plate (the selected one too) takes the slide table's frame at the step just taken, 4..10 = the unfolding frames.
      const int frame = sel ? kPulse[(tick_count_ >> 2) & 3] : elem_state_ == 1 || elem_state_ == 3 ? kSlideFrame[elem_idx_] : 3;
      if (sel && !ps1_hud_) {
        const float pulse = (static_cast<float>(tick_count_) + tick_alpha_) / 4.0f - 0.5f;
        const float step = std::floor(pulse);
        if (pc == kWhitePlate) {
          const float cycle = pulse - 4.0f * std::floor(pulse / 4.0f);
          add_name_plate(used, pc, 1, static_cast<float>(elem_x_), row_y);
          const u8 glow = static_cast<u8>(std::lround((1.0f - std::fabs(cycle - 2.0f) / 2.0f) * 255.0f));
          if (glow > 0) add_name_plate(used, pc, 2, static_cast<float>(elem_x_), row_y, glow);
        } else {
          const int from = static_cast<int>(static_cast<s64>(step) & 3);
          add_name_plate(used, pc, kPulse[from], static_cast<float>(elem_x_), row_y);
          const u8 share = static_cast<u8>(std::lround((pulse - step) * 255.0f));
          if (share > 0) add_name_plate(used, pc, kPulse[(from + 1) & 3], static_cast<float>(elem_x_), row_y, share);
        }
      } else {
        add_name_plate(used, pc, frame, static_cast<float>(elem_x_), row_y);
      }
    }
    if (!rest) continue;
    add_plate_symbol(pc, static_cast<float>(elem_x_), row_y, used ? 90 : 255);
    // The name's leading icon code (Greek alpha..delta) is drawn by the fonts as the list icon (alpha = the boxed "x1" of consumables).
    btext(0x81, import::utf8_to_u32(elem_label(element_name(id), elem, idx / data::kGridCols)), 11 + 57, row_y + 3, used ? 0x404040 : 0x757575);
    // Consumable stock (a cell without a counter, e.g. a debug party, shows none): "x" and the units digit as style-9 glyph text at
    // (x + 0x72 / 0x78, 63 + 15 slot + 2), 0x757575.
    if ((elem.flags0() & 0x10) && (unit.qty[static_cast<size_t>(idx)] > 0 || unit.used[static_cast<size_t>(idx)])) {
      btext(9, U"x", 122, row_y + 5, 0x757575);
      btext(9, digits_u32(std::clamp(static_cast<int>(unit.qty[static_cast<size_t>(idx)]), 0, 9)), 128, row_y + 5, 0x757575);
    }
  }
  // description window
  const size_t desc0 = op_count();
  if (!slots.empty()) {
    const int id = cell_element(active_pc_, cell_);
    {
      // Window at (0x136, 10): X = x - 0x98 + 4 (JP: 16 px further right, the sprite keeps its 152 x 56 size), Y = y - 4 -> subtractive
      // base + frame; the JP rows sit at x 0xBB, 16 right of the others.
      const float dw = 152.0f, dx = (lang_ == import::Lang::Jp ? 310.0f + 16.0f : 310.0f) - dw + 4.0f;
      if (ps1_hud_) {
        // Disc mode: the window sheet 0x70 drawn at its point (0x136, 10) in both builds (the USA sheet is wider), its grey body
        // subtracted.
        add_sheet(0x70, 1, 310.0f, 10, 0x808080, 3);
      } else {
        add_img(hud_[kHWin4Base], dx * kPs1Px, 6 * kRowScale, dw * kPs1Px, 56 * kRowScale, 0, 0, 1, 1, 0xFFFFFFFFu, 3);
        add_img(hud_[kHWin4Frame], dx * kPs1Px, 6 * kRowScale, dw * kPs1Px, 56 * kRowScale);
      }
    }
    // Disc mode: the USA rows start at x 0x93.
    const float text_x = lang_ == import::Lang::Jp ? 187.0f : ps1_hud_ ? 147.0f : 171.0f;
    if (desc_.enabled) {
      element_description(id, text_x);
    } else {
      for (int row = 0; row < 3; ++row) {
        const std::string* text = lang_tables_.sysmes((0x1Au << 16) | static_cast<u32>(id * 3 + row), lang_);
        if (text && !text->empty()) btext(1, import::utf8_to_u32(*text), text_x, static_cast<float>(row * 13 + 0x10), 0x757575);
      }
    }
  }
  set_group(desc0, 1);
}

// Detail panel tweaks (RDE only: the addon is off when played from the discs): the target text (row 0; with ConsumIcon a consumable's
// "(Consum.)" as its x1 icon), the status chance line (StatusChance) and rows 1 and 2 as one paragraph, wrapped to the window (its frame's
// right edge 314, JP 330, less kElemDescInset) in its three rows 13 apart, scrolled by line (desc_text_); the menu's scroll arrows
// (menutim_31, 9 x 5 menu px, bobbing as the menu's) inside the frame's right edge when there is more.
void BattleView::element_description(int id, float text_x) {
  constexpr float kElemDescInset = 14, kArrowW = 22.5f, kArrowH = 5.0f * 960.0f / 432.0f;
  constexpr int kRows = 3;
  const float right = lang_ == import::Lang::Jp ? 330.0f : 314.0f;
  const auto row_text = [&](int row) {
    const std::string* text = lang_tables_.sysmes((0x1Au << 16) | static_cast<u32>(id * 3 + row), lang_);
    return text ? *text : std::string();
  };
  std::u32string target = ui::join_rows({row_text(0)});
  if (desc_.consum_icon) target = ui::consum_icon_target(std::move(target), import::utf8_to_u32(element_name(id)));
  std::vector<std::u32string> paragraphs{std::move(target)};
  if (desc_.status_chance && id > 0 && static_cast<size_t>(id) < tables_->elements.size())
    paragraphs.push_back(ui::status_chance_line(tables_->elements[static_cast<size_t>(id)], lang_tables_, lang_));
  paragraphs.push_back(ui::join_rows({row_text(1), row_text(2)}));
  const auto measure = [&](std::u32string_view str) { return btext_width(1, std::u32string(str)); };
  std::vector<ui::TextLine> lines;
  for (const std::u32string& paragraph : paragraphs)
    if (!paragraph.empty())
      for (ui::TextLine& line : ui::wrap_spans({{paragraph}}, right - kElemDescInset - text_x, measure)) lines.push_back(std::move(line));
  desc_text_.show(std::move(lines), kRows);
  for (int row = 0; row < kRows; ++row) {
    const size_t index = static_cast<size_t>(desc_text_.top() + row);
    if (index >= desc_text_.lines().size()) break;
    std::u32string shown;
    for (const ui::TextSpan& span : desc_text_.lines()[index]) shown += span.text;
    btext(1, shown, text_x, static_cast<float>(row * 13 + 0x10), 0x757575);
  }
  const float bob = static_cast<float>((tick_count_ / 4) % 5) * 960.0f / 432.0f, arrow_x = (right - 12) * kPs1Px;
  if (desc_text_.more_above()) add_img(hud_[kHRoll], arrow_x, 11 * kRowScale - bob, kArrowW, kArrowH, 52.0f / 96, 0.5f, 88.0f / 96, 0.0f);
  if (desc_text_.more_below())
    add_img(hud_[kHRoll], arrow_x, (0x10 + 13 * kRows) * kRowScale + bob, kArrowW, kArrowH, 52.0f / 96, 0.0f, 88.0f / 96, 0.5f);
}

// Dopplegang's creature list: a 208 x 96 window at PS1 (0x38, 0x34),
// two columns, six rows, the first entry the character's own form, then one entry per pool slot (ascending) named by sysmes table 0x19.
// The entries and the cursor:
//  * entry s (0..11 on screen) at x = 0x40 + (s & 1) * 0x66, y = 0x38 + (s >> 1) * 16, style 0xB8 (the default battle font slot, inline segments);
//  * colour: the first entry of the first page (the character) 0x008000 = green, every creature 0x808080 - the cursor entry is NOT recoloured;
//  * cursor: at (0x36 + col * 0x68, 0x3A + row * 16), battle_11.png halves (9 x 8 / 7 x 8, top-left
//    at the point), the two halves alternate every 16 frames;
//  * the frame = interior + 8 px skin;
//  * scroll triangles: when the scroll maximum != 0 and the byte creature count > 11, flat red (0xFF, 0, 0)
//    triangles (0x109, 0x38) (0x114, 0x38) (0x10F, 0x3E) pointing down at the top right and (0x10F, 0x90) (0x114, 0x96) (0x109, 0x96)
//    pointing up at the bottom right; top row 0: only the top one, top row max - 1 (the last): only the bottom one, else both.
//    (32 pool bits): the small red down-triangle at the window's top-right corner at top 0, both from top 1, only the bottom one at top 11; none with
//    all 256 bits (the count wraps to 0);
//  * the target info window + target cursor of the caster; the camera hint is skipped. Example: the caster's name, HP 999 / 999,
//    the female sign and INNATE green under the list.
std::u32string BattleView::dop_name(int index) {
  const int entry = dop_list_.at(static_cast<size_t>(index));
  std::string nm;
  if (entry < 0) {
    const std::vector<battle::PartyMember>& party = battle_->party(versus_side_);
    nm = static_cast<size_t>(active_pc_) < party.size() ? party[static_cast<size_t>(active_pc_)].own_name : bunit(active_pc_).name;
  } else {
    // sysmes[0x190000 + low byte].
    const std::string* text = lang_tables_.sysmes((0x19u << 16) | static_cast<u32>(entry & 0xFF), lang_);
    nm = text && !text->empty() ? *text : tables_->enemy_name(entry);
  }
  return import::utf8_to_u32(nm);
}

// The list text is typed out: each pass uploads at most 4 glyphs (two passes every other frame); a finished inline name bumps the named
// count, the scroll gate. 33 names are all in after about 27 frames. The glyphs counted here are our names' code points.
void BattleView::dop_type_step() {
  const int name_count = static_cast<int>(dop_len_.size());
  for (int pass = 0; pass < ((tick_count_ & 1) ? 2 : 1); ++pass) {
    int glyphs = 0;
    while (glyphs < 4 && dop_typing_ < name_count) {
      if (dop_left_ > 0) {
        --dop_left_, ++glyphs;
      } else {
        ++dop_named_;
        if (++dop_typing_ < name_count) dop_left_ = dop_len_[static_cast<size_t>(dop_typing_)];
      }
    }
  }
}

void BattleView::build_dopple_ui() {
  constexpr float wx = 0x38, wy = 0x34, ww = 0xd0, wh = 0x60;
  // The rect is the INTERIOR; add_skin_box puts the 8 px skin outside it (222 x 110 PS1 px outer for the 208 x 96 rect, as the script
  // message window; 6 rows x 16 px fill the interior exactly).
  add_skin_box((wx - 8.0f) * kPs1Px, (wy - 8.0f) * kRowScale, (ww + 16.0f) * kPs1Px, (wh + 16.0f) * kRowScale);
  const int entry_count = static_cast<int>(dop_list_.size());
  const int cc = dop_cur_ & 1, row = dop_cur_ >> 1;
  add_menu_cursor((0x36 + 0x68 * static_cast<float>(cc)) * kPs1Px, (0x3A + 16 * static_cast<float>(row)) * kRowScale);
  for (int screen_slot = 0; screen_slot < 12; ++screen_slot) {
    const int index = dop_top_ * 2 + screen_slot;
    if (index >= entry_count) break;
    const bool own = dop_top_ == 0 && screen_slot == 0;
    btext(0xB8, dop_name(index), static_cast<float>(0x40 + (screen_slot & 1) * 0x66), static_cast<float>(0x38 + (screen_slot >> 1) * 16), own ? 0x008000u : 0x808080u);
  }
  // The flat triangles as one-canvas-row spans (PS1 x from the edges' interpolation).
  auto tri = [&](float y0, float y1, bool down) {
    const float ty = std::floor(y0 * kRowScale), by = std::ceil(y1 * kRowScale);
    for (float cy = ty; cy < by; cy += 1.0f) {
      // frac: 0 at y0 .. 1 at y1; width: the base at y0 (down) or at y1 (up).
      const float frac = (cy + 0.5f - y0 * kRowScale) / ((y1 - y0) * kRowScale);
      const float width = down ? 1.0f - frac : frac;
      const float left = 0x10F - (0x10F - 0x109) * width, right = 0x10F + (0x114 - 0x10F) * width;
      if (right > left) add_rect(left * kPs1Px, cy, (right - left) * kPs1Px, 1.0f, col(255, 0, 0));
    }
  };
  // The creature count is a byte.
  const int n8 = (entry_count - 1) & 0xFF;
  if (dop_max_ != 0 && n8 > 11) {
    const bool last = dop_top_ == dop_max_ - 1;
    if (!last) tri(0x38, 0x3E, true);
    if (last || dop_top_ != 0) tri(0x90, 0x96, false);
  }
  if (!targets_.empty()) build_target_ui(false);
}

// Party swap's list: a window at the Dopplegang list's place, one column, six rows of 16 px (scrolling with the cursor): each character
// that can come in, its innate colour dot (the target window's), name, HP / max HP and a colour triangle per status (white words, the
// cursor entry not recoloured, as the Dopplegang list); red triangles at the right edge when rows are hidden above / below, and the cursor
// character's status plates in the right column. The command box stays hidden while it is open.
// Opening the list reads the listed characters' models and weapons on the model cache's worker while the player picks: the swap's bind takes
// them from there.
void BattleView::open_swap() {
  swap_list_ = battle_->swap_candidates(active_pc_);
  swap_cur_ = swap_top_ = 0;
  ui_ = Ui::Swap;
  std::vector<std::string> stems;
  std::vector<std::pair<std::string, int>> weapon_parts;
  for (const battle::PartyMember& member : battle_->bench()) {
    if (std::find(swap_list_.begin(), swap_list_.end(), member.char_id) == swap_list_.end()) continue;
    battle::Unit reserve;
    reserve.pc = true;
    reserve.src_id = member.char_id;
    reserve.kind = member.kind >= 0 ? member.kind : member.char_id;
    stems.push_back(unit_model_stem(reserve));
    if (WeaponPick pick = pc_weapon(*vfs_, *tables_, member.eq.weapon_id, reserve.kind); pick.part >= 0) weapon_parts.emplace_back(std::move(pick.bin), pick.part);
  }
  model_cache_.prefetch(*vfs_, std::move(stems), std::move(weapon_parts));
}

void BattleView::build_swap_ui() {
  // Interior x 0x38..0xB0: dot at 0x40, name at 0x4A, HP at 0x80, status triangles from 0xA2.
  constexpr float wx = 0x38, wy = 0x34, ww = 0x78;
  constexpr int kRows = 6;
  const int count = static_cast<int>(swap_list_.size());
  const int shown = std::min(count, kRows);
  if (swap_cur_ < swap_top_) swap_top_ = swap_cur_;
  else if (swap_cur_ >= swap_top_ + kRows) swap_top_ = swap_cur_ - kRows + 1;
  swap_top_ = std::clamp(swap_top_, 0, std::max(0, count - kRows));
  const int top = swap_top_;
  const float wh = 16.0f * static_cast<float>(std::max(1, shown));
  add_skin_box((wx - 8.0f) * kPs1Px, (wy - 8.0f) * kRowScale, (ww + 16.0f) * kPs1Px, (wh + 16.0f) * kRowScale);
  add_menu_cursor(0x36 * kPs1Px, (0x3A + 16 * static_cast<float>(swap_cur_ - top)) * kRowScale);
  const std::vector<battle::PartyMember>& bench = battle_->bench();
  // A benched character's statuses: its battle state when it fought earlier in this battle, else its record's.
  auto statuses = [&](const battle::PartyMember& member) {
    const battle::Unit* benched = battle_->benched_unit(member.char_id);
    return benched ? benched->lo : member.lo_persist;
  };
  for (int row = 0; row < shown; ++row) {
    const int char_id = swap_list_[static_cast<size_t>(top + row)];
    const auto member = std::find_if(bench.begin(), bench.end(), [&](const battle::PartyMember& entry) { return entry.char_id == char_id; });
    if (member == bench.end()) continue;
    const float y = static_cast<float>(0x38 + row * 16);
    // Style 0xB with the target window's +7 / +2 nudge; the innate byte's colour mask is bits 2..7.
    const int ci = data::colour_index_of_bit(static_cast<u8>(member->innate & 0xFC));
    if (ci >= 0 && ci < 6) btext(0xB, U"●", 0x3A + 7, y + 2, kInnateDot[ci]);
    btext(0xB8, import::utf8_to_u32(member->name), 0x4A, y, 0x808080);
    btext(2, import::utf8_to_u32(std::format("{}/{}", member->hp, member->stat[0])), 0x80, y, 0x808080);
    float tx = 0xA2;
    for (const bstat::Placed& placed : bstat::place(statuses(*member), false)) {
      const bstat::Plate& plate = bstat::kPlates[static_cast<size_t>(placed.plate)];
      const float triangle_x = tx;
      tx += 4;
      // Disc mode: the triangle part (3 x 6 at (0, 1)) of the status's plate frame.
      if (ps1_hud_) {
        add_sheet_cut(0x78, bstat::sheet_frame(plate.bit), 0, 1, 3, 6, triangle_x, y + 5);
        continue;
      }
      const float u0 = (12.0f * static_cast<float>(plate.colour) + 0.5f) / 80.0f, u1 = u0 + 11.0f / 80.0f;
      add_img(hud_[kHStatus], triangle_x * kPs1Px, (y + 5) * kRowScale, 3 * kPs1Px, 6 * kRowScale, u0, 40.5f / 64.0f, u1, 63.5f / 64.0f);
    }
  }
  // The scroll triangles as one-canvas-row spans (the Dopplegang list's shape at this window's right edge).
  auto tri = [&](float y0, float y1, bool down) {
    const float ty = std::floor(y0 * kRowScale), by = std::ceil(y1 * kRowScale);
    const float centre = wx + ww + 7;
    for (float cy = ty; cy < by; cy += 1.0f) {
      const float frac = (cy + 0.5f - y0 * kRowScale) / ((y1 - y0) * kRowScale);
      const float width = down ? 1.0f - frac : frac;
      const float left = centre - 6 * width, right = centre + 5 * width;
      if (right > left) add_rect(left * kPs1Px, cy, (right - left) * kPs1Px, 1.0f, col(255, 0, 0));
    }
  };
  if (top > 0) tri(0x38, 0x3E, false);
  if (top + shown < count) tri(0x38 + 16.0f * static_cast<float>(shown) - 8, 0x38 + 16.0f * static_cast<float>(shown) - 2, true);
  // The cursor character's status plates.
  if (swap_cur_ >= 0 && swap_cur_ < count) {
    const int char_id = swap_list_[static_cast<size_t>(swap_cur_)];
    const auto member = std::find_if(bench.begin(), bench.end(), [&](const battle::PartyMember& entry) { return entry.char_id == char_id; });
    if (member != bench.end()) build_status_plate_column(statuses(*member), true);
  }
}

// ------------------------------------------------------------------------------------------------------------- results
void BattleView::build_result_ui() {
  if (versus_) {
    build_versus_plate();
    return;
  }
  const battle::Battle& battle_state = *battle_;
  const battle::Rewards& rewards = battle_state.rewards();
  const battle::Outcome outcome = battle_state.outcome();
  if (outcome == battle::Outcome::Victory) {
    const float x = 110, y = 60, w = 1060, h = 640;
    add_panel(x, y, w, h);
    add_rect(x + 8, y + 8, w - 16, h - 16, col(0, 0, 24, 170));
    add_text("Victory!", x + w / 2, y + 22, kYellow, 1, 1.3f);
    // left: gold + drops
    float ly = y + 120;
    add_text(std::format("Gold  {}", rewards.gold), x + 50, ly, kWhite);
    ly += 56;
    for (u16 drop : rewards.drops) {
      if (drop & 0x8000) add_text("Element  " + tables_->element_name(drop & 0x7FFF), x + 50, ly, kGreen, 0, 0.8f);
      else add_text("Item  " + tables_->item_name(drop), x + 50, ly, kWhite, 0, 0.8f);
      ly += 42;
    }
    if (rewards.drops.empty()) add_text("No drops", x + 50, ly, kGrey, 0, 0.8f);
    if (rewards.star_up) add_text("Star level up!", x + w / 2, y + 90, col(255, 200, 80), 1, 0.9f);
    // right / lower: stat growth per PC (battle::Battle::settle -> compute_rewards: minor growth, or the pending gains of a boss battle)
    static const char* kStat[7] = {"HP", "STR", "DEF", "HIT", "EVD", "MAG", "MDF"};
    const float tx = x + 430, ty = y + 120;
    add_text(rewards.star_up ? "Growth (star up)" : "Growth", tx, ty - 44, kGrey, 0, 0.7f);
    for (int k = 0; k < 7; ++k) add_text(kStat[k], tx + 190 + static_cast<float>(k) * 80, ty - 44, kGrey, 1, 0.65f);
    float py = ty;
    for (size_t i = 0; i < battle_state.party().size() && i < battle::kPcSlots; ++i) {
      const battle::PartyMember& member = battle_state.party()[i];
      const bool alive = bunit(static_cast<int>(i)).alive();
      add_text(member.name, tx, py, alive ? kWhite : kGrey, 0, 0.85f);
      for (int k = 0; k < 7; ++k) {
        const int gain = rewards.gains[i][static_cast<size_t>(k)];
        const float cx = tx + 190 + static_cast<float>(k) * 80;
        add_text(std::format("{}", member.stat[static_cast<size_t>(k)]), cx, py, kWhite, 1, 0.7f);
        add_text(gain > 0 ? std::format("+{}", gain) : std::string("-"), cx, py + 34, gain > 0 ? kGreen : col(110, 110, 120), 1, 0.6f);
      }
      py += 100;
    }
    add_text(std::format("Star {}   progress {}", battle_state.growth().star, battle_state.growth().progress), x + 50, y + h - 100, kGrey, 0, 0.65f);
    add_text("Press Enter", x + w / 2, y + h - 56, kGrey, 1, 0.8f);
  } else {
    // Defeat: the game-over flow is outside the battle overlays; a stub panel.
    add_rect(0, 0, kCanvasW, kCanvasH, col(0, 0, 0, 255));
    add_text(outcome == battle::Outcome::Wiped ? "GAME OVER" : "Battle stalled", kCanvasW / 2, 380, kRed, 1, 1.6f);
    add_text("The party was wiped out.", kCanvasW / 2, 480, kWhite, 1, 0.9f);
    add_text("Press Enter", kCanvasW / 2, 580, kGrey, 1, 0.8f);
  }
}

// ------------------------------------------------------------------------------------------------------ companion menu
// What the command menu shows for the CrossWalk companion (read-only; every field mirrors the draw code above).
BattleView::CompanionMenu BattleView::companion_menu() const {
  CompanionMenu out;
  if (!battle_ || tables_ == nullptr || active_pc_ < 0 || active_pc_ >= battle::kPcSlots) return out;
  const battle::Unit& unit = bunit(active_pc_);
  out.pc = active_pc_;
  const size_t nel = tables_->elements.size();
  const bool any_element = elem_open_level(unit, nel) >= 0;
  const bool swap_dim = battle_->swap_candidates(active_pc_).empty();
  auto mode_name = [](Tgt mode) -> const char* {
    switch (mode) {
      case Tgt::EnemyAll: return "enemy_all";
      case Tgt::Ally: return "ally";
      case Tgt::AllyAll: return "ally_all";
      case Tgt::Self: return "self";
      default: return "enemy";
    }
  };
  auto cell_mode = [&](int cell) -> std::string {
    const int id = cell_element(active_pc_, cell);
    if (id <= 0 || static_cast<size_t>(id) >= nel) return std::string();
    const battle::TargetSpec ts = battle::target_spec(tables_->elements[static_cast<size_t>(id)]);
    if (ts.self_only) return "self";
    // Both-sides rings are not party-only, so target_mode() reports Enemy. Publish the
    // opening side so companion highlight and tap-cast follow Cure / Heal / Turn.
    if (ts.party && ts.enemies) {
      if (ts.all) return "both_all";
      return ts.party_first ? "ally" : "enemy";
    }
    return mode_name(target_mode(cell));
  };
  auto fill_top_rows = [&]() {
    const bool five = battle_->swap_enabled() || versus_;
    const int rows = five ? 5 : 4;
    for (int k = 0; k < rows; ++k) {
      const int command = top_row_command(k, five, versus_);
      static const char* kNames[6] = {"attack", "element", "defend", "run", "swap", "end_turn"};
      out.rows.push_back(kNames[std::clamp(command, 0, 5)]);
      bool dim = false;
      if (command == 0) dim = unit.stamina == 0;
      else if (command == 1) dim = !any_element || unit.gauge < 0 || unit.stamina == 0;
      else if (command == kSwapCommand) dim = swap_dim;
      out.row_dim.push_back(dim ? 1 : 0);
    }
  };
  if (hit_box_shown()) {
    out.state = "hit";
    out.cursor = chain_cursor_;
#ifdef OC_FEATURE_HIT_MENU_EXTRAS
    out.hit_rows = chain_rows();
#else
    out.hit_rows = 4;
#endif
    const bool fatigued = (unit.lo & battle::st::kFatigued) != 0;
    static const int kThr[3] = {12, 25, 37};
    for (int k = 0; k < 3; ++k) {
      out.hit_pct[k] = hit_chance_shown_for(active_pc_, engaged_target_, k);
      const int pts = std::clamp(unit.stamina / 10, 0, 7);
      out.hit_dim[k] = (fatigued ? unit.stamina < kThr[k] : (k + 1) > pts) ? 1 : 0;
      out.hit_yellow[k] = !out.hit_dim[k] && (fatigued ? unit.stamina < kThr[k] + 12 : (k + 1) == pts) ? 1 : 0;
    }
    out.hit_element_dim = !any_element || unit.gauge < 0 || unit.stamina == 0;
    out.hit_swap_dim = swap_dim;
    out.target = engaged_target_;
    out.hit_meter_picks = meter_picks_;
    out.hit_meter_done = meter_done_;
    return out;
  }
  // Keep publishing the pick meter while bars linger after HIT% (empty otherwise).
  if (!meter_picks_.empty()) {
    out.hit_meter_picks = meter_picks_;
    out.hit_meter_done = meter_done_;
  }
  switch (ui_) {
    case Ui::Top:
      if (!menu_live()) return out;
      out.state = "top";
      out.cursor = top_cursor_;
      fill_top_rows();
      break;
    case Ui::Target:
      out.state = "target";
      out.cursor = top_cursor_;
      fill_top_rows();
      out.pending = pending_cmd_.kind == battle::Command::Kind::Element ? "element" : "attack";
      out.pending_cell = pending_cmd_.cell;
      out.target_mode = mode_name(tgt_mode_);
      if (pending_cmd_.kind == battle::Command::Kind::Element && pending_cmd_.cell >= 0) {
        const std::string special = cell_mode(pending_cmd_.cell);
        if (special == "self" || special == "both_all") out.target_mode = special;
      }
      out.targets = targets_;
      if (!targets_.empty()) out.target = targets_[static_cast<size_t>(std::clamp(target_cursor_, 0, static_cast<int>(targets_.size()) - 1))];
      // Both-sides single target: name the side the cursor is on so friendly cards light.
      if (pending_cmd_.kind == battle::Command::Kind::Element && pending_cmd_.cell >= 0 && out.target >= 0) {
        const int eid = cell_element(pending_cmd_.actor, pending_cmd_.cell);
        if (eid > 0 && static_cast<size_t>(eid) < nel) {
          const battle::TargetSpec ts = battle::target_spec(tables_->elements[static_cast<size_t>(eid)]);
          if (ts.party && ts.enemies && !ts.all && !ts.self_only)
            out.target_mode = out.target < battle::kPcSlots ? "ally" : "enemy";
        }
      }
      break;
    case Ui::Element:
      out.state = "element";
      out.cursor = cell_;
      out.cell_modes.reserve(static_cast<size_t>(data::kGridRows * data::kGridCols));
      for (int cell = 0; cell < data::kGridRows * data::kGridCols; ++cell) out.cell_modes.push_back(cell_mode(cell));
      break;
    case Ui::Swap: {
      out.state = "swap";
      out.swap_cursor = swap_cur_;
      for (const int char_id : swap_list_) {
        const auto& bench = battle_->bench();
        const auto member = std::find_if(bench.begin(), bench.end(), [&](const battle::PartyMember& entry) { return entry.char_id == char_id; });
        if (member == bench.end()) continue;
        CompanionSwapEntry entry;
        entry.char_id = char_id;
        entry.name = member->name;
        entry.hp = member->hp;
        entry.max_hp = member->stat[0];
        entry.colour_index = data::colour_index_of_bit(static_cast<u8>(member->innate & 0xFC));
        out.swap.push_back(std::move(entry));
      }
      break;
    }
    default:
      break;
  }
  return out;
}

BattleView::CompanionCast BattleView::companion_cast() const {
  CompanionCast out;
  if (!battle_ || !tables_) return out;
  // Match the in-game top-left cast plate window: Cast / Release of an Element (party or enemy tech).
  if (act_.phase != Act::Phase::Cast && act_.phase != Act::Phase::Release) return out;
  // Prefer the live action event (same source as the HUD cast header) so enemy techs fire too.
  // Fall back to last Element command for party allocate casts.
  int id = -1;
  int actor = act_.actor;
  if (!act_.ev.empty() && act_.ev.front().kind == battle::ActionEvent::Kind::Element) {
    id = act_.ev.front().element;
    if (act_.ev.front().actor >= 0) actor = act_.ev.front().actor;
  } else if (last_kind_ == battle::Command::Kind::Element) {
    id = last_element_id_;
    actor = last_actor_;
    if (id <= 0 && last_actor_ >= 0 && last_actor_ < battle::kUnits && last_cell_ >= 0) {
      id = cell_element(last_actor_, last_cell_);
    }
  }
  if (id <= 0 || id >= static_cast<int>(tables_->elements.size())) return out;
  // Death / form-change / boss dives (byte0 bit 0x80) skip the in-game header — same for companion.
  const auto& elem = tables_->elements[static_cast<size_t>(id)];
  if (elem.b(0) & 0x80) return out;
  out.active = true;
  out.element_id = id;
  out.enemy = actor >= battle::kPcSlots;
  out.colour_index = data::colour_index_of_bit(elem.colour_bit());
  // Name from game tables (sysmes path is non-const; tables_->element_name is the same English string).
  out.name = tables_->element_name(id);
  if (out.name.empty()) out.name = '#' + std::to_string(id);
  auto lower = [](std::string text) {
    for (char& ch : text) if (ch >= 'A' && ch <= 'Z') ch = static_cast<char>(ch - 'A' + 'a');
    return text;
  };
  // Classify by element colour first, then by name.
  const std::string name = lower(out.name);
  auto has = [&](const char* tok) { return name.find(tok) != std::string::npos; };
  const int ci = out.colour_index;
  // white
  if (ci == 1) {
    if (has("photon")) out.fx = "photon";
    else if (has("meteor") || has("ultranova")) out.fx = "meteor";
    else out.fx = "white";
  } else if (ci == 5) {  // blue
    if (has("aqua") || has("water") || has("deluge") || has("flood") || has("tide")) out.fx = "aqua";
    else if (has("ice") || has("freeze") || has("blizzard") || has("frost") || has("iceberg")) out.fx = "ice";
    else out.fx = "blue";
  } else if (ci == 3) {  // red
    if (has("magma") || has("lava") || has("volcano")) out.fx = "lava";
    else out.fx = "fire";
  } else if (ci == 4) {  // yellow
    out.fx = (has("electro") || has("thunder") || has("jolt") || has("volt") || has("thunda")) ? "electricity" : "stone";
  } else if (ci == 0) {  // green
    out.fx = "green-wind";
  } else if (ci == 2) {  // black
    out.fx = (has("gravity") || has("freefall") || has("black hole")) ? "gravity" : "hell";
  } else {
    out.fx = "generic";
  }
  return out;
}

bool BattleView::companion_back() {
  // Same path as the pad's Cancel / B: leave the open menu; the companion follows the resulting state.
  if (ui_ == Ui::Element) {
    audio_.play_menu(6);
    end_camera_tasks();
    ui_ = engaged_ ? Ui::Chain : Ui::Top;
    return true;
  }
  if (ui_ == Ui::Swap) {
    audio_.play_menu(6);
    ui_ = Ui::Top;
    return true;
  }
  if (ui_ == Ui::Dopple) {
    audio_.play_menu(6);
    ui_ = Ui::Element;
    return true;
  }
  if (ui_ == Ui::Target) {
    audio_.play_menu(6);
    hdr_on_ = false;
    ui_ = pending_cmd_.kind == battle::Command::Kind::Element ? Ui::Element : Ui::Top;
    pending_cmd_.chain.clear();
    return true;
  }
  if (hit_box_shown()) {
    const bool run_up = ui_ == Ui::Wait && engage_arrive_;
    const bool hit_running = (ui_ == Ui::Wait && !run_up) || !hit_queue_.empty();
    if (hit_running) return false;
    leave_hit_menu(0);
    return true;
  }
  return false;
}
}  // namespace oc::game
