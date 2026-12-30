#include "ui/title/name_entry.h"

#include "ui/menu/hand.h"
#include "ui/menu/ps1_art.h"

#include <algorithm>
#include <cmath>
#include <cstdio>

#include "import/tim.h"
#include "render/texture.h"

namespace oc::ui {

namespace {

constexpr int lang_index(import::Lang lang) { return static_cast<int>(lang); }

// Label tables, language order en fr it de es jp.
constexpr const char32_t* kTitle[6] = {U"Name", U"Nom", U"Nome", U"Name", U"Nombre", U"Name"};
constexpr const char32_t* kPrompt[6] = {U"Please enter a name...", U"Veuillez saisir un nom...", U"Inserisci un nome...",
                                        U"Bitte gib einen Namen ein...", U"Introduce un nombre...", U"名前を入力して下さい"};
constexpr const char32_t* kChange[6] = {U"Change Name", U"Changer le nom", U"Cambia nome", U"Namen ändern", U"Cambiar nombre", U"英数字"};
constexpr const char32_t* kConfirm[6] = {U"Confirm", U"Confirmer", U"Conferma", U"Bestätigen", U"Confirmar", U"決定"};
constexpr const char32_t* kDefault[6] = {U"Default", U"Par défaut", U"Predefinito", U"Zurücksetzen", U"Predeterminado", U"初期化"};

constexpr u32 kWhite = render::pack_rgba(255, 255, 255);

}  // namespace

void NameEntry::begin(const Setup& setup) {
  char_id_ = setup.char_id;
  lang_ = setup.lang;
  mode_ = setup.mode;
  disc_ = setup.disc;
  // Default restores the name the screen opened with: the custom name when there is one, else the language's name.
  default_ = setup.initial.empty() ? setup.default_name : setup.initial;
  // 12 characters non-JP, JP 6 (Viper 4), in both art modes; the USA disc's own limit.
  max_ = usa_grid() ? disc_->max_length : max_name_length(char_id_, lang_, true);
  done_ = false;
  result_.clear();
  flash_ = 0;
  time_ = 0;
  hand_init_ = false;
  have_pages_ = false;
  if (ps1_pages() && setup.glyphs) {
    for (int i = 0; i < 3; ++i) pages_[static_cast<size_t>(i)] = ps1_page(static_cast<Ps1Page>(i), *setup.glyphs);
    have_pages_ = true;
  }
  buttons_.clear();
  if (ps1_pages()) buttons_ = {Button::Katakana, Button::Hiragana, Button::Alnum};
  // RDE keyboard: the third button is "Change Name" (focus index 2; confirm returns to the grid).
  else buttons_ = {Button::Alnum};
  buttons_.push_back(Button::Confirm);
  buttons_.push_back(Button::Default);
  page_ = lang_ == import::Lang::Jp ? Ps1Page::Katakana : Ps1Page::Alnum;
  row_ = col_ = 0;
  // Both layouts open on the button column: the PS1 pages on the active page's tab, the RDE keyboard on Change Name.
  in_buttons_ = true;
  button_ = ps1_pages() ? static_cast<int>(page_) : 0;
  set_name(default_);
}

void NameEntry::set_name(const std::u32string& name) {
  const char32_t blank = lang_ == import::Lang::Jp ? U'　' : U' ';
  buf_ = name.substr(0, static_cast<size_t>(max_));
  buf_.resize(static_cast<size_t>(max_), blank);
  pos_ = 0;
}

char32_t NameEntry::cell(int grid_row, int grid_col) const {
  if (grid_row < 0 || grid_col < 0 || grid_row >= rows() || grid_col >= cols()) return 0;
  if (usa_grid()) return disc_->grid[static_cast<size_t>(grid_row)][static_cast<size_t>(grid_col)];
  if (!ps1_pages()) {
    const char32_t ch = latin_rows()[static_cast<size_t>(grid_row)][static_cast<size_t>(grid_col)];
    return ch == U' ' ? 0 : ch;
  }
  return have_pages_ ? pages_[static_cast<size_t>(page_)][static_cast<size_t>(grid_row)][static_cast<size_t>(grid_col)] : 0;
}

void NameEntry::insert(char32_t ch) {
  const char32_t blank = lang_ == import::Lang::Jp ? U'　' : U' ';
  buf_[static_cast<size_t>(pos_)] = ch ? ch : blank;
  if (pos_ < max_ - 1) ++pos_;
}

void NameEntry::press(NameKey key) {
  if (done_) return;
  const int nb = static_cast<int>(buttons_.size());
  auto focus_button = [&](int index) {
    button_ = (index + nb) % nb;
    const Button bt = buttons_[static_cast<size_t>(button_)];
    if (bt == Button::Katakana || bt == Button::Hiragana || bt == Button::Alnum) page_ = static_cast<Ps1Page>(static_cast<int>(bt));
    play(1);
  };
  switch (key) {
    case NameKey::Up:
      if (in_buttons_) focus_button(button_ - 1);
      else if (row_ > 0) --row_, play(1);
      else in_buttons_ = true, play(1);
      break;
    case NameKey::Down:
      if (in_buttons_) focus_button(button_ + 1);
      else if (row_ < rows() - 1) ++row_, play(1);
      else in_buttons_ = true, play(1);
      break;
    case NameKey::Left:
      if (in_buttons_) break;
      if (col_ > 0) --col_, play(1);
      else in_buttons_ = true, play(1);
      break;
    case NameKey::Right:
      if (in_buttons_) break;
      if (col_ < cols() - 1) ++col_, play(1);
      else in_buttons_ = true, play(1);
      break;
    case NameKey::Start:
      // First Start/Space focuses Confirm; the next press confirms.
      if (!in_buttons_ || buttons_[static_cast<size_t>(button_)] != Button::Confirm) {
        in_buttons_ = true;
        for (int i = 0; i < static_cast<int>(buttons_.size()); ++i)
          if (buttons_[static_cast<size_t>(i)] == Button::Confirm) button_ = i;
        play(1);
        break;
      }
      press(NameKey::Confirm);
      break;
    case NameKey::Confirm:
      if (!in_buttons_) {
        insert(cell(row_, col_));
        play(1);
        break;
      }
      switch (buttons_[static_cast<size_t>(button_)]) {
        case Button::Confirm: {
          std::u32string validated = validate_name(buf_, disc_.get());
          if (validated.empty()) {
            flash_ = 0.45f;
            play(0x18);
          } else {
            result_ = std::move(validated);
            done_ = true;
            play(8);
          }
          break;
        }
        case Button::Default: set_name(default_); play(8); break;
        // A tab button: back into the grid.
        default: in_buttons_ = false; play(8); break;
      }
      break;
    // Backspace works in the grid and on a page tab / Change Name, not on Confirm or Default.
    case NameKey::Backspace:
      if (in_buttons_ && (buttons_[static_cast<size_t>(button_)] == Button::Confirm || buttons_[static_cast<size_t>(button_)] == Button::Default)) break;
      buf_[static_cast<size_t>(pos_)] = lang_ == import::Lang::Jp ? U'　' : U' ';
      if (pos_ > 0) --pos_;
      play(1);
      break;
    case NameKey::PosLeft: pos_ = std::max(0, pos_ - 1); break;
    case NameKey::PosRight: pos_ = std::min(max_ - 1, pos_ + 1); break;
  }
}

void NameEntry::update(const Nav& nav, float dt) {
  time_ += dt;
  flash_ = std::max(0.0f, flash_ - dt);
  // Ease the needle toward the focused button's angle (11 frames), exact once settled.
  if (hand_init_) {
    if (button_ == hand_settled_) {
      hand_angle_ = hand_target_;
    } else {
      hand_angle_ += ((hand_target_ - hand_angle_) / 10) * hand_t_;
      if (hand_t_ < 10) ++hand_t_;
      else hand_t_ = 0, hand_settled_ = button_;
    }
  }
  if (nav.up) press(NameKey::Up);
  if (nav.down) press(NameKey::Down);
  if (nav.left) press(NameKey::Left);
  if (nav.right) press(NameKey::Right);
  if (nav.l1) press(NameKey::PosLeft);
  if (nav.r1) press(NameKey::PosRight);
  if (nav.cancel) press(NameKey::Backspace);
  if (nav.start) press(NameKey::Start);
  if (nav.confirm) press(NameKey::Confirm);
}

void NameEntry::draw(DrawList& dl, UiKit& kit, float reach) const {
  // Layout: the overlay uses a 512x432 list space, canvas X = 2.5 x, Y = 2.2222 y. Sizes below are canvas units.
  // Both art modes draw this screen; original art swaps the font files (small_font_*, kit.set_classic) and the playtim folder.
  const bool classic = mode_ == ArtMode::Original;
  kit.set_classic(classic);
  const int li = std::min(lang_index(lang_), 5);
  const bool jp = lang_ == import::Lang::Jp;
  const bool ps1 = ps1_pages();
  const render::FaceId gn_face = kit.face(mode_);
  // The language's default list font: bn_70 (slot 4), JP kb_70 (slot 0); gn when it is missing.
  const int list_slot = jp ? font::kKb : font::kBn;
  const render::FaceId list_face = kit.fonts().face(list_slot);
  const render::FaceId hd_face = list_face != render::kNoFace ? list_face : gn_face;
  const bool bn = hd_face != gn_face;
  // Text position: X = (x + dx) * sx + font.offX * scale, Y likewise (the slot's offsets).
  auto offset_x = [&](float sc) { return bn ? font::slot(list_slot).off_x * sc : 0.0f; };
  auto offset_y = [&](float sc) { return bn ? font::slot(list_slot).off_y * sc : 0.0f; };
  const render::FaceId cell_face = hd_face;
  // The button labels: bn_70 like the list, ik_70 in JP.
  const int label_slot = jp ? font::kIk : list_slot;
  const render::FaceId label_list_face = kit.fonts().face(label_slot);
  const render::FaceId label_face = label_list_face != render::kNoFace ? label_list_face : hd_face;
  const int label_offset_slot = label_list_face != render::kNoFace ? label_slot : list_slot;
  auto label_offset_x = [&](float sc) { return bn ? font::slot(label_offset_slot).off_x * sc : 0.0f; };
  auto label_offset_y = [&](float sc) { return bn ? font::slot(label_offset_slot).off_y * sc : 0.0f; };
  // The JP labels are drawn smaller and lower, so each stands on the leader line under it.
  const float label_scale = jp ? 0.30f : 0.365f, label_drop = jp ? 6.5f : 0.0f;
  // Every glyph the screen can show (all pages, the labels, the prompt, the name) goes into the face's atlas in one call: each cell is
  // its own string, and a new glyph rebuilds the atlas, so preparing them cell by cell stalls the first frame of every page.
  if (!disc_) {
    std::u32string all = buf_ + U"_" + kChange[li] + kConfirm[li] + kDefault[li] + kPrompt[li];
    if (jp) all += U"大佐";
    if (ps1_pages()) {
      for (const Ps1Grid& grid : pages_)
        for (const auto& row : grid)
          for (char32_t ch : row)
            if (ch) all += ch;
    } else {
      for (int grid_row = 0; grid_row < rows(); ++grid_row)
        for (int grid_col = 0; grid_col < cols(); ++grid_col)
          if (const char32_t ch = cell(grid_row, grid_col)) all += ch;
    }
    kit.text().prepare(hd_face, all);
    kit.text().prepare(label_face, std::u32string(kChange[li]) + kConfirm[li] + kDefault[li] + (jp ? U"カタカナひらがな" : U""));
  }
  // Spec font scale -> gn spritefont scale (0.35 <-> 0.42); the list fonts take the spec scale as is.
  const float gsc = bn ? 1.0f : 1.2f;
  auto lab_scale = [&](float spec) { return spec * gsc; };
  const render::TexRef white_set = kit.white();
  const u32 normal = render::pack_rgba(165, 165, 165), orange = render::pack_rgba(192, 120, 0), title_c = render::pack_rgba(206, 197, 197);
  auto canvas_x = [](float x) { return 2.5f * x; };
  auto canvas_y = [](float y) { return 2.2222f * y; };

  // ---- backdrop, dimmed portrait strip, decorative swirls (menutim_02.png)
  // The screen tiles the brown parchment (map/etc/tile.tim): 8 x 7 sprites of 64 x 64 texels at u 0, v 128 of the 256 x 256 4bpp
  // image; one 512 x 448 screen. Same art in both modes.
  // hd/map/etc/tile.tim is the 4x PS1 tile; the WHOLE 256 x 256 image is the tile. It is used in both art modes; the disc tile of
  // cdrom/map/etc/systim.bin (64 x 64, nearest) only when the HD file is missing. Drawn 8 x 7 times, no alpha; widescreen continues
  // the columns over the widened frame.
  auto ps1_pic = [&](const std::string& key, auto&& make) -> NameEntry::Pic {
    if (auto it = pics_.find(key); it != pics_.end()) return it->second;
    NameEntry::Pic loaded;
    const ps1::Rgba im = make();
    if (im) loaded.w = static_cast<float>(im.w), loaded.h = static_cast<float>(im.h), loaded.set = kit.upload_rgba(im.w, im.h, im.px.data(), false);
    pics_[key] = loaded;
    return loaded;
  };
  // Classic art + [Video] Ps1ResUi: the screen at the PS1 display (512 x 448 buffer, the 432-row list space -> a 512 x 432
  // target) with the disc tile and the disc portrait strip.
  const bool ps1_art = classic && ps1_menus();
  kit.request_lowres(dl, kNameMenu);
  NameEntry::Pic tile = ps1_art ? NameEntry::Pic{} : pic(kit, "hd/map/etc/tile.tim");
  if (!tile.set) tile = ps1_pic("ps1:tile", [&] { return ps1::parchment(kit.vfs()); });
  if (tile.set) {
    ps1::parchment_grid([&](float x, float y, float w, float h, float u0, float u1) { dl.image(tile.set, x, y, w, h, 0xFFFFFFFFu, u0, 0.0f, u1, 1.0f); },
                        kCanvasW, Canvas::kOverlayRows, -reach, kCanvasW + 1.0f + reach);
  } else {
    dl.rect(white_set, -reach, 0, kCanvasW + 2.0f * reach, Canvas::kOverlayRows, render::pack_rgba(60, 38, 18));
  }
  // Played from the discs the swirls and the dial are the compass meshes (square pictures centred on their draw points), added at a
  // quarter (the PS1's B + F / 4).
  const bool disc_art = !kit.vfs().has_archive("hd");
  auto mesh = [&](const char* name, int scale_x, int scale_y, float x, float y) {
    const NameEntry::Pic pic_mesh = ps1_pic("ps1:" + std::string(name) + std::to_string(scale_y),
                                            [&] { return ps1::mesh_picture(kit.vfs(), name, 0, scale_x, scale_y, 0x808080, true).rgba; });
    if (pic_mesh.set)
      dl.add(pic_mesh.set, canvas_x(x - pic_mesh.w / 2), canvas_y(y - pic_mesh.h / 2), canvas_x(pic_mesh.w), canvas_y(pic_mesh.h), render::pack_rgba(64, 64, 64));
  };
  if (disc_art) {
    mesh("deco", ps1::kMeshAspect, 0x1000, 0x48, 0x187);
    mesh("dec1", ps1::kMeshAspect * 0xCCC >> 12, 0xCCC, 0xD9, -0x10);
  }
  const NameEntry::Pic dial = disc_art ? NameEntry::Pic{} : pic(kit, "hd/menu/menutim/menutim_02.png");
  if (dial.set) {
    const u32 tint = render::pack_rgba(160, 160, 176);
    // Two decorative swirls, deco A and deco B.
    dl.image(dial.set, -140, 537.8f, 640, 662, tint);
    dl.image(dial.set, 287, -300, 512, 529, tint);
  }
  {
    // Portrait strip: hd/menu/playtim/<2021 | 1999>/pNN.png by art mode; the disc strip cdrom/menu/playtim/pNN.tim
    // (8bpp 128 x 224: left half = top rows, right half = bottom) only when the PNG is missing.
    char path[64];
    const int id = std::clamp(char_id_, 0, 49);
    std::snprintf(path, sizeof path, "hd/menu/playtim/%s/p%02d.png", classic ? "1999" : "2021", id);
    NameEntry::Pic strip = ps1_art ? NameEntry::Pic{} : pic(kit, path);
    if (!strip.set) strip = ps1_pic("ps1:portrait" + std::to_string(id), [&] { return ps1::portrait(kit.vfs(), id); });
    // Drawn as two 64x224 halves at (16, 0) and (16, 224), colour 0x404040.
    if (strip.set) {
      const u32 tint = render::pack_rgba(128, 128, 128);
      dl.image(strip.set, 40, 0, 160, canvas_y(224), tint, 0, 0, 0.5f, 1);
      dl.image(strip.set, 40, canvas_y(224), 160, canvas_y(224), tint, 0.5f, 0, 1, 1);
    }
  }
  // ---- grid panel (menu-main-121, 362x256 at (130,32)), name bar (menu-main-118 at (120,304)), prompt bar (menu-main-119 at (56,360))
  // Played from the discs (no HD art) the panel is the sheet frame itself, its caption included.
  auto panel = [&](int frame, float x, float y, float pw, float ph, float tab_x = 0, float tab_w = 0) {
    if (disc_art) {
      ps1::SheetBounds box;
      if (!ps1::sheet_bounds(kit.vfs(), "main", frame, box)) return;
      const NameEntry::Pic panel = ps1_pic("ps1:frame" + std::to_string(frame), [&] { return ps1::sheet_picture(kit.vfs(), "main", frame).rgba; });
      if (panel.set) dl.image(panel.set, canvas_x(x + static_cast<float>(box.x)), canvas_y(y + static_cast<float>(box.y)), canvas_x(static_cast<float>(box.w)),
                              canvas_y(static_cast<float>(box.h)));
      return;
    }
    char path[64];
    std::snprintf(path, sizeof path, "hd/menu/shapes/menu-main-%03d.png", frame);
    const NameEntry::Pic shape = pic(kit, path);
    const float cx = canvas_x(x), cy = canvas_y(y), cw = canvas_x(pw), ch = canvas_y(ph);
    // The panel interior is transparent (the parchment shows through the frame sprites). HD uses the frame sprite; classic +
    // Ps1ResUi and a missing PNG use the disc's pieces.
    if (shape.set && !ps1_art) {
      dl.image(shape.set, cx, cy, cw, ch);
    } else {
      const NameEntry::Pic wd = ps1_pic("ps1:wind", [&] { return ps1::menutim(kit.vfs(), "wind"); });
      if (wd.set)
        ps1::frame_pieces(
            [&](float dx, float dy, float dw, float dh, float sx, float sy, float sw, float sh) {
              dl.image(wd.set, dx, dy, dw, dh, 0xFFFFFFFFu, sx / wd.w, sy / wd.h, (sx + sw) / wd.w, (sy + sh) / wd.h);
            },
            cx, cy, cw, ch, 2.5f, 2.2222f, tab_x, tab_w);
    }
  };
  panel(121, 130, 32, 362, 256);
  // The name bar leaves a gap in the top edge for the "Name" tab (original art).
  panel(118, 120, 304, 128, 40, 14.0f, 76.0f);
  panel(119, 56, 360, 192, 40);
  if (!disc_art) {
    // Title "Name": the tab label of the name bar, in the notch at the top-left of the panel at (120, 304), left aligned. A frame
    // caption: bn_70 in every language.
    const std::u32string title = kTitle[li];
    const render::FaceId bn_face = kit.face_bn();
    const bool title_bn = bn_face != gn_face;
    const float sc = title_bn ? 0.30f : 0.30f * 1.2f;
    const float title_dx = title_bn ? font::slot(font::kBn).off_x * 0.30f : 0.0f;
    dl.text(bn_face, title, canvas_x(120) + 18.0f + title_dx, canvas_y(304) + 7.0f - 0.5f * kit.text().line_height(bn_face, sc), title_c, sc);
  }

  // ---- grid cells
  const int nr = disc_ ? 0 : rows(), nc = cols();
  if (disc_) draw_disc_text(dl, kit);
  for (int grid_row = 0; grid_row < nr; ++grid_row)
    for (int grid_col = 0; grid_col < nc; ++grid_col) {
      const char32_t ch = cell(grid_row, grid_col);
      const bool focus = !in_buttons_ && grid_row == row_ && grid_col == col_;
      if (!ps1) {
        // Cell glyphs are centred.
        const float cx = canvas_x(148.0f + 25.0f * static_cast<float>(grid_col)) + offset_x(0.35f),
                    cy = canvas_y(48.0f + 24.0f * static_cast<float>(grid_row)) + offset_y(0.35f);
        if (ch) dl.text(hd_face, std::u32string(1, ch), cx, cy, focus ? orange : normal, 0.35f * gsc, 1);
      } else {
        const float cx = canvas_x(158.0f + 32.0f * static_cast<float>(grid_col) + 16.0f * static_cast<float>(grid_col / 5)) + offset_x(0.35f),
                    cy = canvas_y(50.0f + 24.0f * static_cast<float>(grid_row)) + offset_y(0.35f);
        if (ch) dl.text(cell_face, std::u32string(1, ch), cx, cy, focus ? orange : normal, 0.35f * gsc, 1);
      }
    }
  // Cursor sprite (menu-main-120, 32x32) over the cell.
  if (!in_buttons_ && !disc_) {
    float x, y;
    if (!ps1) {
      x = 347.5f + 62.5f * static_cast<float>(col_), y = 100.0f + 53.33f * static_cast<float>(row_);
    } else {
      x = 2.5f * (32.0f * static_cast<float>(col_) + 16.0f * static_cast<float>(col_ / 5) + 149.0f), y = 2.2222f * (24.0f * static_cast<float>(row_) + 49.0f);
    }
    // (x, y) is the top-left of the cursor frame's parts (the disc's sheet frame 120, 32 x 32).
    const NameEntry::Pic cur = disc_art ? ps1_pic("ps1:sheet120", [&] { return ps1::sheet_picture(kit.vfs(), "main", 120).rgba; })
                                    : pic(kit, "hd/menu/shapes/menu-main-120.png");
    if (cur.set) dl.image(cur.set, x, y, 80, 71.1f);
    else dl.rect(white_set, x, y, 80, 71.1f, render::pack_rgba(255, 224, 128, 90));
  }

  // ---- compass dial (canvas (955,651) 320x331) with the needle pointing at the focused label
  if (disc_art) mesh("deco", ps1::kMeshAspect * 0x800 >> 12, 0x800, 446, 367);
  if (dial.set) dl.image(dial.set, 955, 651, 320, 331, render::pack_rgba(190, 190, 205));
  // ---- label leader lines (PS1 button strips): an underline below each label, a diagonal step and a run toward the dial
  // Played from the discs the leader lines (frame 0x70) and the button labels (0x71 + the PS1 button index; the USA sheet leaves the
  // kana tabs empty) are sheet frames at the dial's centre, the focused one in 0x004E77.
  auto sheet = [&](int frame, float x, float y, u32 colour) {
    ps1::SheetBounds box;
    if (!ps1::sheet_bounds(kit.vfs(), "main", frame, box)) return;
    const NameEntry::Pic pic_frame = ps1_pic("ps1:sheet" + std::to_string(frame), [&] { return ps1::sheet_picture(kit.vfs(), "main", frame).rgba; });
    if (pic_frame.set)
      dl.image(pic_frame.set, canvas_x(x + static_cast<float>(box.x)), canvas_y(y + static_cast<float>(box.y)), canvas_x(static_cast<float>(box.w)),
               canvas_y(static_cast<float>(box.h)), colour);
  };
  if (disc_art) sheet(0x70, 446, 367, 0xFFFFFFFFu);
  // Per PS1 button index 0..4: the underline's row and right end, the diagonal's end (where the needle points) and the run's end at
  // the dial's rim.
  struct Lead {
    float underline_y, underline_end, step_x, step_y, run_end;
  };
  static constexpr Lead kLead[5] = {{734.3f, 932, 961, 760.6f, 975},
                                    {769.0f, 899, 926, 795.3f, 966},
                                    {804.7f, 869, 897, 831.0f, 966},
                                    {840.5f, 837, 865, 866.8f, 974},
                                    {875.2f, 807, 835, 902.6f, 989}};
  // The RDE keyboard's underlines start at fixed points (Change Name, Confirm, Default); the kana pages' at their labels.
  static constexpr float kLatinLeadStart[3] = {672, 653, 631};
  // ---- button labels
  struct Lab {
    float x, y;
  };
  // Label text and position per button; the index matches buttons_.
  std::vector<std::pair<std::u32string, Lab>> labs;
  for (size_t i = 0; i < buttons_.size(); ++i) {
    const Button kind = buttons_[i];
    std::u32string label;
    if (kind == Button::Confirm) label = kConfirm[li];
    else if (kind == Button::Default) label = kDefault[li];
    else if (!ps1) label = kChange[li];
    else label = kind == Button::Katakana ? U"カタカナ" : kind == Button::Hiragana ? U"ひらがな" : U"英数字";
    // button_index is the PS1 button index 0..4 (Alnum / "Change Name" = 2, Confirm 3, Default 4).
    const int button_index = static_cast<int>(kind);
    // Rows 16 PS1 lines apart from 316; the kana pages' labels step 9 PS1 pixels left from 308, the keyboard's 8 from 285.
    const float label_x = ps1 ? 770.0f - 22.5f * static_cast<float>(button_index)
                              : canvas_x(285.0f - 8.0f * static_cast<float>(button_index)) + label_offset_x(label_scale);
    const Lab position = {label_x, canvas_y(316.0f + 16.0f * static_cast<float>(button_index)) + label_offset_y(label_scale) + label_drop};
    labs.push_back({std::move(label), position});
    // The leader line under the label: underline, a diagonal step down to the right, a run to the dial.
    if (!disc_art) {
      const Lead& lead = kLead[std::clamp(button_index, 0, 4)];
      const float start = ps1 ? position.x : kLatinLeadStart[std::clamp(button_index - 2, 0, 2)];
      const u32 lc = render::pack_rgba(205, 198, 190, 170);
      dl.rect(white_set, start, lead.underline_y, lead.underline_end - start, 2.0f, lc);
      const float dx = lead.step_x - lead.underline_end, dy = lead.step_y - lead.underline_y;
      const int steps = 12;
      for (int k = 0; k < steps; ++k)
        dl.rect(white_set, lead.underline_end + dx * static_cast<float>(k) / steps, lead.underline_y + dy * static_cast<float>(k) / steps,
                dx / steps + 2.0f, 2.0f, lc);
      dl.rect(white_set, lead.step_x, lead.step_y, lead.run_end - lead.step_x, 2.0f, lc);
    }
  }
  for (size_t i = 0; i < labs.size(); ++i) {
    // The focused button is highlighted whether or not the cursor is in the grid.
    const bool focus = static_cast<int>(i) == button_;
    const bool tab = buttons_[i] == Button::Katakana || buttons_[i] == Button::Hiragana || buttons_[i] == Button::Alnum;
    const bool active_tab = tab && static_cast<int>(buttons_[i]) == static_cast<int>(page_);
    // The discs light the focused label alone. RDE lights it too, and the active page's tab while the cursor is in the grid; the tab is
    // plain while another button has the focus.
    const bool lit = focus || (!disc_art && active_tab && ps1 && !in_buttons_);
    if (disc_art) sheet(0x71 + static_cast<int>(buttons_[i]), 446, 367, focus ? render::pack_rgba(0xEE, 0x9C, 0x00) : 0xFFFFFFFFu);
    else dl.text(label_face, labs[i].first, labs[i].second.x, labs[i].second.y, lit ? orange : normal, lab_scale(label_scale));
  }
  {
    // The needle (handle.png: 98x14 PS1 px quad, tip at the left) turned about the dial centre (446, 367) so its tip points at the
    // end of the focused button's diagonal step; resampled per angle (menu/hand.h).
    NameEntry::Pic hand;
    HandImage hi;
    const float px = 1115.0f, py = 816.0f;
    if (!labs.empty()) {
      const Lead& lead = kLead[std::clamp(static_cast<int>(buttons_[static_cast<size_t>(button_)]), 0, 4)];
      hand_target_ = hand_angle_toward(lead.step_x - px, lead.step_y - py, 2.5f, 2.2222f);
      // First frame: start on the focused button.
      if (!hand_init_) hand_init_ = true, hand_angle_ = hand_target_, hand_settled_ = button_, hand_t_ = 0;
      const int angle = hand_angle_;
      // One hand image, re-uploaded in place when the (eased) angle changes: a texture per angle would be wasteful.
      const std::string key = "hand";
      if (auto it = pics_.find(key); it != pics_.end() && (hand_pic_angle_ == angle || !it->second.set)) {
        hand = it->second;
      } else if (disc_art) {
        // The needle mesh, the same square at every angle.
        const ps1::SheetPicture needle = ps1::mesh_picture(kit.vfs(), "hari", angle, 0x1000, 0x1000, ps1::kNeedleGrey, false);
        if (needle.rgba) {
          if (auto jt = pics_.find(key); jt != pics_.end() && jt->second.set) {
            hand = jt->second;
            kit.update_rgba(hand.set, needle.rgba.px.data());
          } else {
            hand.set = kit.upload_rgba(needle.rgba.w, needle.rgba.h, needle.rgba.px.data(), false);
            hand.w = canvas_x(static_cast<float>(-needle.x)), hand.h = canvas_y(static_cast<float>(-needle.y));
          }
          hand_pic_angle_ = angle;
        }
        pics_[key] = hand;
      } else if (auto raw = kit.vfs().read("hd/menu/handle.png")) {
        render::DecodedImage src;
        if (render::decode_image(*raw, src)) {
          hi = render_hand(src.rgba.data(), src.width, src.height, angle, 2.5f, 2.2222f);
          if (auto jt = pics_.find(key); jt != pics_.end() && jt->second.set) {
            hand = jt->second;
            kit.update_rgba(hand.set, hi.rgba.data());
          } else {
            hand.set = kit.upload_rgba(hi.w, hi.h, hi.rgba.data(), true);
            // Pic.w / .h hold the half extents here.
            hand.w = hi.half_w, hand.h = hi.half_h;
          }
          hand_pic_angle_ = angle;
        }
        pics_[key] = hand;
      }
      if (hand.set) dl.image(hand.set, px - hand.w, py - hand.h, 2 * hand.w, 2 * hand.h, disc_art ? 0xFFFFFFFFu : render::pack_rgba(210, 205, 205));
    }
  }

  // ---- name bar contents: glyphs, slot underscores, (JP) the title kanji for Viper
  for (int i = 0; i < (disc_ ? 0 : max_); ++i) {
    const bool cur = i == pos_;
    const char32_t ch = buf_[static_cast<size_t>(i)];
    const float gx = jp ? 330.0f + 40.0f * static_cast<float>(i) : 322.5f + 25.0f * static_cast<float>(i) + (bn ? offset_x(0.25f) : 0.0f);
    const float dyn = bn ? offset_y(0.25f) : 0.0f;
    if (ch != U' ' && ch != U'　') {
      const float sc = jp ? 0.35f * gsc : 0.25f * gsc;
      dl.text(cell_face, std::u32string(1, ch), gx, (jp ? 708.9f : 711.1f) + dyn, cur ? orange : normal, sc, jp ? 0 : 1);
    }
    const bool blink = cur && std::fmod(time_, 0.9f) < 0.6f;
    if (jp) dl.rect(white_set, gx + 2.5f, 746.7f, 32.5f, 4.4f, cur ? (blink ? orange : render::pack_rgba(120, 75, 0)) : normal);
    else dl.text(hd_face, U"_", gx, 715.6f + dyn, cur ? orange : normal, 0.25f * gsc, 1);
  }
  if (char_id_ == 5 && jp && !disc_) {
    dl.text(hd_face, U"大", 490, 708.9f, normal, 0.35f * gsc);
    dl.text(hd_face, U"佐", 530, 708.9f, normal, 0.35f * gsc);
  }
  if (flash_ > 0 && !disc_) dl.rect(white_set, 300, 676, 320, 89, render::pack_rgba(220, 40, 40, static_cast<u8>(std::min(1.0f, flash_ / 0.45f) * 150)));
  if (!disc_) {
    // Prompt in the prompt bar at (200 (DE 175), 833.3).
    const std::u32string prompt = kPrompt[li];
    const render::FaceId prompt_face = hd_face;
    const float sc = lab_scale(0.35f);
    dl.text(prompt_face, prompt, canvas_x(lang_ == import::Lang::De ? 70.0f : 80.0f) + offset_x(0.35f), canvas_y(375.0f) + offset_y(0.35f), normal, sc);
  }
}

}  // namespace oc::ui

namespace oc::ui {

NameEntry::Pic NameEntry::pic(UiKit& kit, const std::string& path) const {
  if (auto it = pics_.find(path); it != pics_.end()) return it->second;
  Pic loaded;
  if (auto raw = kit.vfs().read(path)) {
    // A PS1 TIM is converted to RGBA (nearest); index 0 / 0x0000 stays transparent.
    if (path.ends_with(".tim")) {
      if (auto tim = import::parse_tim(*raw))
        if (auto img = import::decode_tim(*tim)) {
          const import::Image rgba = import::to_rgba(*img);
          loaded.w = static_cast<float>(rgba.width), loaded.h = static_cast<float>(rgba.height);
          loaded.set = kit.upload_rgba(rgba.width, rgba.height, rgba.pixels.data(), path.starts_with("hd/"));
        }
    } else {
      loaded.set = kit.upload_png(*raw, &loaded.w, &loaded.h);
    }
  }
  pics_[path] = loaded;
  return loaded;
}

namespace {

// The console font's 16 x 16 cell: glyph pixels in its grey over a darker copy one pixel down and right. Without a BIOS, a stand-in
// glyph's ink is centred on x and its capitals stand on the cell's row 13, where the console font's do.
constexpr int kCell = 16, kCellBase = 13;
constexpr u8 kCellFill[3] = {165, 165, 173};
constexpr u8 kCellShadow = 74;
// Pen advance of a character the menu sheet has no frame for.
constexpr int kMenuBlankAdvance = 4;

}  // namespace

NameEntry::Pic NameEntry::cell_pic(UiKit& kit, char32_t ch) const {
  const std::string key = "ps1:cell" + std::to_string(static_cast<u32>(ch));
  if (auto it = pics_.find(key); it != pics_.end()) return it->second;
  Pic loaded;
  if (!cell_font_) cell_font_ = import::load_ps1_console_font(kit.vfs());
  const import::Ps1Font* font = cell_font_.get();
  const int index = font ? font->index_for(ch) : -1;
  if (index >= 0) {
    const bool console = font->build() == import::Ps1Font::Build::Console;
    int first = font->cell_w(), last = -1, base = 0;
    for (int y = 0; y < font->cell_h(); ++y)
      for (int x = 0; x < font->cell_w(); ++x)
        if (font->level(index, x, y)) first = std::min(first, x), last = std::max(last, x);
    const int capital = font->index_for(U'A');
    for (int y = 0; y < font->cell_h(); ++y)
      for (int x = 0; x < font->cell_w(); ++x)
        if (font->level(capital, x, y)) base = y;
    const int ox = console || last < first ? 0 : (kCell - 1 - (last - first + 1)) / 2 - first;
    const int oy = console ? 0 : std::clamp(kCellBase - base, 0, std::max(0, kCell - 1 - font->cell_h()));
    std::vector<u8> rgba(static_cast<size_t>(kCell) * kCell * 4, 0);
    auto put = [&](int x, int y, const u8* rgb) {
      if (x < 0 || y < 0 || x >= kCell || y >= kCell) return;
      u8* out = &rgba[(static_cast<size_t>(y) * kCell + static_cast<size_t>(x)) * 4];
      out[0] = rgb[0], out[1] = rgb[1], out[2] = rgb[2], out[3] = 255;
    };
    const u8 shadow[3] = {kCellShadow, kCellShadow, kCellShadow};
    for (int pass = 0; pass < 2; ++pass)
      for (int y = 0; y < font->cell_h(); ++y)
        for (int x = 0; x < font->cell_w(); ++x)
          if (font->level(index, x, y)) put(x + ox + 1 - pass, y + oy + 1 - pass, pass ? kCellFill : shadow);
    loaded.set = kit.upload_rgba(kCell, kCell, rgba.data(), false);
    loaded.w = loaded.h = static_cast<float>(kCell);
  }
  pics_[key] = loaded;
  return loaded;
}

void NameEntry::draw_disc_text(DrawList& dl, UiKit& kit) const {
  auto canvas_x = [](float x) { return 2.5f * x; };
  auto canvas_y = [](float y) { return 2.2222f * y; };
  // Sprite colour 0x004E77 (the focused cell and name slot) as a tint; the slot line under the cursor is 0x009CEE, the others grey.
  const u32 focus_tint = render::pack_rgba(0xEE, 0x9C, 0x00), line_grey = render::pack_rgba(0x80, 0x80, 0x80);
  auto cell_at = [&](char32_t ch, int x, int y, bool focus) {
    if (!ch || ch == U' ' || ch == U'　') return;
    const Pic glyph = cell_pic(kit, ch);
    if (glyph.set)
      dl.image(glyph.set, canvas_x(static_cast<float>(x)), canvas_y(static_cast<float>(y)), canvas_x(kCell), canvas_y(kCell), focus ? focus_tint : 0xFFFFFFFFu);
  };
  // Grid: cell (column c, row r) at (150 + 32 c, 50 + 24 r); the kana pages leave 16 more pixels between their two blocks of five.
  auto cell_x = [&](int grid_col) { return 150 + 32 * grid_col + (ps1_pages() ? 16 * (grid_col / 5) : 0); };
  for (int grid_row = 0; grid_row < rows(); ++grid_row)
    for (int grid_col = 0; grid_col < cols(); ++grid_col)
      cell_at(cell(grid_row, grid_col), cell_x(grid_col), 50 + 24 * grid_row, !in_buttons_ && grid_row == row_ && grid_col == col_);
  // The cursor: frame 120 of the main sheet at the focused cell's point.
  ps1::SheetBounds box;
  if (!in_buttons_ && ps1::sheet_bounds(kit.vfs(), "main", 120, box)) {
    Pic& cursor = pics_["ps1:sheet120"];
    if (!cursor.set)
      if (const ps1::Rgba im = ps1::sheet_picture(kit.vfs(), "main", 120).rgba)
        cursor.set = kit.upload_rgba(im.w, im.h, im.px.data(), false), cursor.w = static_cast<float>(im.w), cursor.h = static_cast<float>(im.h);
    if (cursor.set)
      dl.image(cursor.set, canvas_x(static_cast<float>(cell_x(col_) + box.x)), canvas_y(static_cast<float>(50 + 24 * row_ + box.y)),
               canvas_x(static_cast<float>(box.w)), canvas_y(static_cast<float>(box.h)));
  }
  // The name: a cell per character from (132, 320), the cursor's slot in the focus colour, each slot underlined by a 2-pixel line from
  // x + 1 to x + 14 on rows 336 / 337; Viper's rank follows his name on the JP disc.
  for (int i = 0; i < max_; ++i) {
    const int x = 132 + 16 * i;
    cell_at(buf_[static_cast<size_t>(i)], x, 320, i == pos_);
    dl.rect(kit.white(), canvas_x(static_cast<float>(x + 1)), canvas_y(336), canvas_x(14), canvas_y(2), i == pos_ ? focus_tint : line_grey);
  }
  if (char_id_ == 5)
    for (size_t i = 0; i < disc_->rank.size(); ++i) cell_at(disc_->rank[i], 196 + 16 * static_cast<int>(i), 320, false);
  // The prompt from (68, 376): the USA disc's in the menu sheet, the JP disc's in console-font cells.
  if (!usa_grid()) {
    for (size_t i = 0; i < disc_->prompt.size(); ++i) cell_at(disc_->prompt[i], 68 + 16 * static_cast<int>(i), 376, false);
    return;
  }
  Pic& prompt = pics_["ps1:prompt"];
  if (!prompt.set) {
    if (!menu_font_) menu_font_ = import::load_ps1_menu_font(kit.vfs());
    if (!menu_font_) return;
    const import::Ps1Font& font = *menu_font_;
    int width = 0;
    for (char32_t ch : disc_->prompt) {
      const int index = font.index_for(ch);
      width += index >= 0 ? font.advance(index) : kMenuBlankAdvance;
    }
    const int height = font.line_height();
    std::vector<u8> rgba(static_cast<size_t>(width) * static_cast<size_t>(height) * 4, 0);
    int pen = 0;
    for (char32_t ch : disc_->prompt) {
      const int index = font.index_for(ch);
      if (index < 0) {
        pen += kMenuBlankAdvance;
        continue;
      }
      // The PS1 shows a full stop of this line as one row: the dot's top row, on the dot's bottom row.
      int ink_top = font.cell_h(), ink_bottom = -1;
      if (ch == U'.')
        for (int y = 0; y < font.cell_h(); ++y)
          for (int x = 0; x < font.cell_w(); ++x)
            if (font.level(index, x, y)) ink_top = std::min(ink_top, y), ink_bottom = std::max(ink_bottom, y);
      for (int y = 0; y < font.cell_h(); ++y)
        for (int x = 0; x < font.cell_w(); ++x) {
          if (ink_bottom >= 0 && y != ink_top) continue;
          const u8 grey = font.level(index, x, y);
          const int px = pen + font.left(index) + x, py = font.top(index) + (ink_bottom >= 0 ? ink_bottom : y);
          if (!grey || px < 0 || py < 0 || px >= width || py >= height) continue;
          u8* out = &rgba[(static_cast<size_t>(py) * static_cast<size_t>(width) + static_cast<size_t>(px)) * 4];
          out[0] = out[1] = out[2] = grey, out[3] = 255;
        }
      pen += font.advance(index);
    }
    if (width > 0) prompt.set = kit.upload_rgba(static_cast<u32>(width), static_cast<u32>(height), rgba.data(), false);
    prompt.w = static_cast<float>(width), prompt.h = static_cast<float>(height);
  }
  if (prompt.set) dl.image(prompt.set, canvas_x(68), canvas_y(376), canvas_x(prompt.w), canvas_y(prompt.h));
}

}  // namespace oc::ui
