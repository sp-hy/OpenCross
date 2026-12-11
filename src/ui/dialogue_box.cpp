#include "ui/dialogue_box.h"

#include <SDL3/SDL_scancode.h>

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <optional>

#include "core/log.h"
#include "data/tables.h"
#include "platform/keymap.h"
#include "platform/pad_remap.h"
#include "ui/ps1_font.h"
#include "ui/ps1_window.h"
#include "ui/window_frame.h"

namespace oc::ui {

using render::pack_rgba;

namespace {

// Text colour table: index -> RGB; 0 and 1 white, 5 gray.
u32 text_color(u8 idx, u32 alpha) {
  struct Rgb {
    u8 r, g, b;
  };
  static const Rgb table[7] = {{233, 233, 233}, {233, 233, 233}, {0, 255, 255}, {230, 102, 255},
                               {0, 255, 0},     {106, 106, 106}, {255, 166, 0}};
  const Rgb& entry = table[idx < 7 ? idx : 0];
  return pack_rgba(entry.r, entry.g, entry.b, static_cast<u8>(alpha));
}

// A window in the PS1 font (disc mode) is the PS1's own: it is laid out in field pixels, which land on the canvas as the field picture
// does: a column is 4 canvas units (the 320 columns over the 1280 units), and the buffer rows 0..224 span the layer rows 2..238 at 4
// units each, so a row is kPs1RowScale times as high as a column is wide. Default text is white (the sprite colour 0x80 on the
// glyph's full texel).
constexpr float kPs1Unit = kCanvasWidth / render::kLayerW;
constexpr float kPs1RowScale = render::kPresentRows / render::kFieldRows;
// PS1 window metrics, field pixels: lines 13 apart; the text 4 right of the window's left edge (64 more with the portrait on the left);
// the frame built around the text area 8 wider than it; the 64 x 64 portrait centred on the window's height; the page leaf 4 below the
// top of its line at the pen; a choice's hand 17 right of the text origin and 2 above its line; leaf and hand frames 16 x 16. The
// text area's width counts 12 for the page leaf and 64 for a portrait.
constexpr int kPs1LineHeight = 13, kPs1TextInset = 4, kPs1FrameExtra = 8, kPs1FaceSize = 64, kPs1FaceRoom = 64, kPs1LeafRoom = 12;
constexpr int kPs1LeafDrop = 4, kPs1HandX = 17, kPs1HandRise = 2, kPs1Cursor = 16;
// The PS1's colour of the selected choice line, and of the number entry's cursor digit.
u32 ps1_highlight(u32 alpha) { return pack_rgba(255, 156, 74, static_cast<u8>(alpha)); }
// The PS1's colour code table, sprite colours with 0x80 = 1.0: white, blue, cyan, magenta, green, yellow, red, white, grey (8: USA).
u32 ps1_text_color(u8 idx, u32 alpha) {
  static const u8 table[9][3] = {{0x80, 0x80, 0x80}, {0x00, 0x00, 0x80}, {0x00, 0x80, 0x80}, {0x80, 0x00, 0x80}, {0x00, 0x80, 0x00},
                                 {0x80, 0x80, 0x00}, {0x80, 0x00, 0x00}, {0x80, 0x80, 0x80}, {0x46, 0x46, 0x46}};
  const u8* entry = table[idx < 9 ? idx : 0];
  auto channel = [](u8 value) { return static_cast<u8>(std::min(255, value * 2)); };
  return pack_rgba(channel(entry[0]), channel(entry[1]), channel(entry[2]), static_cast<u8>(alpha));
}

// Per-skin tile UVs of the message frame (skin =texture index 0..15 = w01..w15, w17).
struct SkinUv {
  float b0v, bv, bdv, lu, ldu, ldv, r0u, r0du, r24v, ru, rv, rdu, rdv;
};
constexpr SkinUv kSkins[16] = {
    {.404f, .163f, .166f, .126f, .125f, .161f, .653f, .3125f, .404f, .128f, .17067f, .125f, .161f},
    {.406f, .165f, .166f, .126f, .125f, .161f, .634f, .3125f, .406f, .134f, .17067f, .124f, .161f},
    {.420f, .1645f, .166f, .126f, .125f, .161f, .63f, .314f, .420f, .13f, .17067f, .1275f, .161f},
    {.408f, .16799f, .1625f, .126f, .125f, .161f, .625f, .314f, .408f, .125f, .17067f, .1275f, .161f},
    {.408f, .16667f, .1605f, .12615f, .125f, .1645f, .65f, .3125f, .408f, .125f, .17f, .1275f, .155f},
    {.408f, .16666f, .1645f, .126f, .125f, .161f, .653f, .3125f, .408f, .143f, .17067f, .125f, .161f},
    {.408f, .1655f, .166f, .1265f, .125f, .161f, .65f, .3125f, .418f, .143f, .17067f, .125f, .161f},
    {.408f, .1654f, .166f, .12625f, .125f, .161f, .625f, .3125f, .408f, .126f, .17067f, .1275f, .161f},
    {.407f, .166f, .166f, .125f, .125f, .161f, .625f, .3125f, .407f, .1258f, .17067f, .125f, .161f},
    {.408f, .1685f, .162f, .1265f, .124f, .161f, .625f, .3125f, .408f, .1257f, .17067f, .125f, .161f},
    {.408f, .166f, .164f, .126f, .125f, .161f, .625f, .312f, .408f, .126f, .17067f, .124f, .161f},
    {.408f, .16667f, .16465f, .126f, .125f, .161f, .625f, .3125f, .408f, .126f, .169f, .12525f, .161f},
    {.4095f, .1662f, .16495f, .126f, .125f, .161f, .625f, .3125f, .40675f, .125f, .17067f, .125f, .161f},
    {.408f, .16667f, .164f, .126f, .125f, .161f, .625f, .3125f, .408f, .125f, .17067f, .1275f, .161f},
    {.408f, .1655f, .166f, .126f, .125f, .161f, .625f, .3125f, .408f, .125f, .17067f, .1275f, .161f},
    {.408f, .16666f, .166f, .126f, .125f, .161f, .625f, .3125f, .408f, .125f, .17067f, .1275f, .161f}};
constexpr float kTW = 61.75f, kTH = 66.5f, kCorner = 2.5f * kTH;
// JP message windows: lines 13 rows of the 216-line display apart at glyph scale 0.5; the text origin 4 rows above the non-JP one,
// truncated to a whole canvas unit; the frame's base row 20 above the JP text origin (non-JP: 35).
constexpr float kJpLinePitch = 13.0f * kCanvasHeight / 216.0f;
constexpr int kJpOriginRows = 4;
constexpr float kJpFrameDrop = 20.0f;

// Frameless (label) window: inset around the text (canvas units).
constexpr float kPadX = 64, kPadY = 44;
constexpr float kBottomMargin = 36;

// Script variable of the number entry ({input(n)}): read when the message opens, written while the entry takes input.
constexpr int kDigitEntryVar = 0x18;
// Wrap limit of engine-built text (DialogueDemo::show_text): wider than any window, so its lines break only where it says.
constexpr float kUnwrapped = 4000.0f;

// What a {key(n)} button glyph shows: the ui/gamepad.png cell of the pad button (13 x 4 atlas, the plain rows: column cell % 13, row
// (cell / 13) * 2 + 1) and the virtual key whose key cap stands for it. n 0..3 are the confirm, cancel, key-item and menu functions, 8 is
// Start, 0x10..0x13 the d-pad up, down, right and left. pad_cell -1 = no glyph.
struct ButtonArt {
  int pad_cell = -1;
  int vk = 0;
};

ButtonArt function_art(int function) {
  const int source = platform::map_source(platform::active_map(), function);
  return {platform::pad_glyph_cell(source), platform::action_vk(platform::button_action(source))};
}

ButtonArt button_art(int key) {
  using platform::Action;
  switch (key) {
    case 0:
    case 1:
    case 2:
    case 3: return function_art(key);
    case 8: return {13, platform::kStartVk};
    case 0x10: return {0, platform::action_vk(Action::Up)};
    case 0x11: return {3, platform::action_vk(Action::Down)};
    case 0x12: return {2, platform::action_vk(Action::Right)};
    case 0x13: return {1, platform::action_vk(Action::Left)};
    default: return {};
  }
}

// A button glyph is a kButtonSize square at its placeholder glyph's pen x, kButtonDrop below the top of the line (canvas units at text
// scale 0.5).
constexpr float kButtonSize = 45.0f, kButtonDrop = 5.0f;

// Stem of an RDE face name ("00_seljyu" -> "seljyu"): the PS1 face files cdrom/face/<stem>.tim carry the same names.
std::string face_stem(const char* name) {
  std::string stem(name);
  return stem.size() > 3 && stem[2] == '_' ? stem.substr(3) : stem;
}

}  // namespace

// ---------------------------------------------------------------------------------------------- DialogueBox
bool DialogueBox::init(render::GpuContext& ctx, const vfs::Vfs& vfs, render::SpriteBatch& sprites,
                       render::TextBatch& text, const char* skin) {
  ctx_ = &ctx;
  sprites_ = &sprites;
  vfs_ = &vfs;
  text_ = &text;
  if (!linear_.create(ctx, true) || !nearest_.create(ctx, false)) return false;
  const u8 white[4] = {255, 255, 255, 255};
  if (!white_.create(ctx, 1, 1, render::TextureFormat::Rgba8, white)) return false;
  white_set_ = render::TexRef(white_, nearest_);
  (void)skin;
  // The box starts in HD mode; without an hd archive set_mode() loads the disc skin, so only a missing HD skin is worth a warning.
  if (!load_skin(3) && vfs.has_archive("hd")) log::warn("dialogue: window skin not found (no frame drawn)");
  return static_cast<bool>(white_set_);
}

// Skin texture index 0..15 (= sheet N 1..15, 17). HD: hd/window/wNN.png (512 x 384, bilinear, 0x5B3500). Original art: the PS1 sheet
// cdrom/map/window/wN.tim (8 bpp 128 x 96, read from cdrom.dat: RDE's cdrom2 copies are blank), nearest. wNN.png is a 4x redraw of
// wN.tim (same layout: per texel alpha agreement 0.98-1.0 over w1 w4 w5 w8 w14 w17), so the frame model's normalised UVs address the
// same pieces in both. In original art an active mod's wNN.png stands in for the PS1 sheet (RDE's own stays HD art only).
bool DialogueBox::load_skin(int index) {
  if (!vfs_ || !ctx_ || !sprites_) return false;
  static constexpr int kNn[16] = {1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11, 12, 13, 14, 15, 17};
  index = std::clamp(index, 0, 15);
  char name[32];
  std::snprintf(name, sizeof name, "hd/window/w%02d.png", kNn[index]);
  const bool hd = mode_ == ArtMode::Hd || vfs_->mod_gives(name);
  u32 w = 0, h = 0;
  std::vector<u8> px;
  if (hd) {
    auto png = vfs_->read(name);
    render::DecodedImage img;
    if (!png || !render::decode_image(*png, img)) return false;
    w = img.width, h = img.height, px = std::move(img.rgba);
  } else {
    ps1::Rgba disc_skin = ps1win::skin(*vfs_, kNn[index]);
    if (!disc_skin) return false;
    w = disc_skin.w, h = disc_skin.h, px = std::move(disc_skin.px);
  }
  skin_set_ = {};
  skin_.destroy();
  if (!skin_.create(*ctx_, w, h, render::TextureFormat::Rgba8, px.data())) return false;
  skin_set_ = render::TexRef(skin_, hd ? linear_ : nearest_);
  skin_w_ = static_cast<float>(w);
  skin_h_ = static_cast<float>(h);
  skin_alpha_.resize(static_cast<size_t>(w) * h);
  for (size_t i = 0; i < skin_alpha_.size(); ++i) skin_alpha_[i] = px[i * 4 + 3];
  ++skin_loads_;
  skin_idx_ = index;
  skin_mode_ = mode_;
  skin_generation_ = vfs_->generation();
  return true;
}

// The loaded skin is sheet `index` in the current art mode, read through the current mod overlay.
bool DialogueBox::skin_current(int index) const {
  return skin_set_ && index == skin_idx_ && skin_mode_ == mode_ && vfs_ && skin_generation_ == vfs_->generation();
}

void DialogueBox::set_mode(ArtMode mode) {
  mode_ = mode;
  if (!skin_current(skin_idx_) && !load_skin(skin_idx_)) log::warn("dialogue: window skin not found (no frame drawn)");
  refresh_face();
}

void DialogueBox::set_skin_byte(int config_byte) {
  // Engine table 0x5B3E30: 0 -> 3, 1 -> 0, 2 -> 1, 3 -> 2, 4..14 -> same, else 15.
  const int idx = config_byte == 0 ? 3 : config_byte >= 1 && config_byte <= 3 ? config_byte - 1 : config_byte <= 14 ? config_byte : 15;
  if (!skin_current(idx)) load_skin(idx);
}

void DialogueBox::destroy() {
  white_set_ = {};
  skin_set_ = {};
  faces_.clear();
  face_now_ = nullptr;
  button_sheets_.clear();
  white_.destroy();
  skin_.destroy();
  linear_.destroy();
  nearest_.destroy();
  ctx_ = nullptr;
}

// Face art names by RDE face id (data\hd\face\{2021|1999}\<name>.png, sprite registry ids 0x300 + id).
constexpr const char* kFaceNames[92] = {
    "00_seljyu", "01_kid", "02_gill", "03_ishit", "04_srash", "05_jakotu", "06_ridel", "07_karsh", "08_zoa", "09_mal",
    "10_col", "11_luchi", "12_poshul", "13_raz", "14_zappa", "15_orcha", "16_radius", "17_cap", "18_oba", "19_glen",
    "20_rena", "21_miki", "22_harler", "23_janes", "24_ryu", "25_star", "26_spriggan", "27_lucky", "28_kabuo", "29_rablue",
    "30_jilbelt", "31_skarl", "32_kinoko", "33_ningyo", "34_mell", "35_rea", "36_banklif", "37_sunef", "38_miko", "39_doc",
    "40_gyadaran", "41_yusha", "42_olha", "43_C13base", "44_C13a", "45_C13b", "46_C13aa", "47_C13ab", "48_C13bb", "49_yama",
    "50_glen", "51_yama", "52_chi_kid", "53_renkin", "54_dowa2", "55_dario", "56_dark", "57_seljyu2", "58_green", "59_white",
    "60_black", "61_blue", "62_red", "63_yellow", "64_yama2", "65_chrono", "66_c_dario", "67_c_glen", "68_c_karsh", "69_waduki",
    "70_migel", "71_garai", "72_marji", "73_fio", "74_raz_ane", "75_l_bros", "76_l_friend", "77_maburle", "78_galdorb", "79_wife",
    "80_ban_rich", "81_ban_bin", "82_jigoku", "kao00", "kao00", "kao00", "kao00", "kao00", "kao00", "kao00",
    "l_zappa", "kid_2"};

const char* dialogue_face_art(int face_id) { return face_id >= 0 && face_id < kDialogueFaces ? kFaceNames[face_id] : ""; }

void DialogueBox::refresh_face() {
  face_now_ = nullptr;
  if (!vfs_ || !ctx_ || !sprites_) return;
  const bool hd = mode_ == ArtMode::Hd;
  if (!portrait_name_.empty()) {
    const std::string path = "hd/face/" + (hd ? portrait_set_ : std::string("1999")) + "/" + portrait_name_ + ".png";
    const std::string key = vfs_->cache_key(path);
    if (auto it = faces_.find(key); it != faces_.end() && it->second) {
      face_now_ = it->second.get();
      return;
    }
    render::DecodedImage img;
    if (auto png = vfs_->added(path) ? vfs_->read(path) : std::nullopt; png && render::decode_image(*png, img)) {
      auto face = std::make_unique<Face>();
      if (face->tex.create(*ctx_, img.width, img.height, render::TextureFormat::Rgba8, img.rgba.data())) {
        face->set = render::TexRef(face->tex, linear_);
        face_now_ = face.get();
        faces_[key] = std::move(face);
        return;
      }
    }
  }
  if (portrait_ < 0 || portrait_ >= 92) return;
  const std::string key = vfs_->cache_key((hd ? portrait_set_ : std::string("ps1")) + "/" + kFaceNames[portrait_]);
  if (auto it = faces_.find(key); it != faces_.end()) {
    face_now_ = it->second.get();
    return;
  }
  u32 w = 0, h = 0;
  std::vector<u8> px;
  bool nearest = false;
  // The PS1 face (64 x 64).
  if (!hd) {
    ps1::Rgba disc_face = ps1win::disc_tim(*vfs_, "cdrom/face/" + face_stem(kFaceNames[portrait_]) + ".tim");
    if (disc_face) w = disc_face.w, h = disc_face.h, px = std::move(disc_face.px), nearest = true;
  }
  // HD set, or the original-graphics folder hd/face/1999.
  if (px.empty()) {
    const std::string name = (hd ? portrait_set_ : std::string("1999")) + "/" + kFaceNames[portrait_];
    auto png = vfs_->read("hd/face/" + name + ".png");
    render::DecodedImage img;
    if (!png || !render::decode_image(*png, img)) {
      log::warn("dialogue: portrait hd/face/{}.png unavailable", name);
      faces_[key] = nullptr;
      return;
    }
    w = img.width, h = img.height, px = std::move(img.rgba);
  }
  auto face = std::make_unique<Face>();
  if (!face->tex.create(*ctx_, w, h, render::TextureFormat::Rgba8, px.data())) return;
  face->set = render::TexRef(face->tex, nearest ? nearest_ : linear_);
  face_now_ = face.get();
  faces_[key] = std::move(face);
}

const render::TexRef* DialogueBox::button_sheet(const std::string& member) {
  if (!vfs_ || !ctx_) return nullptr;
  const std::string key = vfs_->cache_key(member);
  if (auto it = button_sheets_.find(key); it != button_sheets_.end()) return it->second ? &it->second->set : nullptr;
  auto png = vfs_->read(member);
  render::DecodedImage img;
  auto sheet = std::make_unique<Face>();
  if (!png || !render::decode_image(*png, img) || !sheet->tex.create(*ctx_, img.width, img.height, render::TextureFormat::Rgba8, img.rgba.data())) {
    log::warn("dialogue: button glyph sheet {} unavailable", member);
    button_sheets_[key] = nullptr;
    return nullptr;
  }
  sheet->set = render::TexRef(sheet->tex, linear_);
  const render::TexRef* set = &sheet->set;
  button_sheets_[key] = std::move(sheet);
  return set;
}

// The button glyph of {key(n)} at canvas (x, y).
void DialogueBox::draw_button(int key, float x, float y, float zoom, float alpha) {
  const float size = kButtonSize * (scale_ / 0.5f);
  draw_button_quad(key, x * zoom, y * zoom + yo_, size * zoom, pack_rgba(255, 255, 255, static_cast<u8>(255.0f * alpha)));
}

// A button glyph as a `size` square at view (x, y): the key cap of the bound key in keyboard style, else the pad glyph.
void DialogueBox::draw_button_quad(int key, float x, float y, float size, u32 colour) {
  const ButtonArt art = button_art(key);
  if (key_caps_) {
    const int cell = platform::keyboard_cell(art.vk);
    const std::string member = std::string("ui/keyboard_") + "efigsj"[std::clamp(key_cap_lang_, 0, 5)] + ".png";
    if (const render::TexRef* sheet = button_sheet(member); sheet && cell > 0)
      sprites_->draw(*sheet, x, y, size, size, static_cast<float>(cell & 15) / 16.0f, static_cast<float>(cell >> 4) / 7.0f,
                     static_cast<float>((cell & 15) + 1) / 16.0f, static_cast<float>((cell >> 4) + 1) / 7.0f, colour);
    return;
  }
  if (art.pad_cell < 0) return;
  if (const render::TexRef* sheet = button_sheet("ui/gamepad.png")) {
    const int col = art.pad_cell % 13, row = (art.pad_cell / 13) * 2 + 1;
    sprites_->draw(*sheet, x, y, size, size, static_cast<float>(col) / 13.0f, static_cast<float>(row) / 4.0f, static_cast<float>(col + 1) / 13.0f,
                   static_cast<float>(row + 1) / 4.0f, colour);
  }
}

void DialogueBox::draw_key(int key, float x, float y, float size, float vw, float vh) {
  if (!sprites_) return;
  const render::OverlayFit of = render::overlay_fit(vw, vh);
  const float zoom = of.sx;
  const float flat = of.sy / of.sx;
  const float canvas_left = (vw / zoom - 1280.0f) * 0.5f;
  sprites_->set_view(vw, vh / flat);
  draw_button_quad(key, (canvas_left + x) * zoom, y * zoom + of.oy / flat, size * zoom, pack_rgba(255, 255, 255));
  sprites_->set_view(vw, vh);
}

void DialogueBox::set_portrait(int face_id, std::string name) {
  portrait_ = face_id;
  portrait_name_ = std::move(name);
  refresh_face();
}

void DialogueBox::set_portrait_set(std::string set) {
  portrait_set_ = set == "1999" ? "1999" : "2021";
  refresh_face();
}

void DialogueBox::set_line_choice(int first, int last) {
  line_first_ = std::max(0, first);
  line_count_ = std::max(0, last - first + 1);
  choice_ = 0;
  chosen_ = -1;
  // The message is laid out with the choice flag set, which widens the three-space
  // indent of the option lines so the hand fits in front of them. The message is already open here
  // (E0 runs first), so lay it out again; page, revealed count and waits are kept.
  if (!choice_mode_) {
    choice_mode_ = true;
    if (open_ && !tw_.closed() && text_ && face_ != render::kNoFace) tw_.replace_pages(layout(face_, italic_, scale_));
  }
}

void DialogueBox::move_choice(int delta) {
  if (line_count_ <= 0) return;
  choice_ = ((choice_ + delta) % line_count_ + line_count_) % line_count_;
}

void DialogueBox::open(const import::Message& flat, render::FaceId face, float text_scale, bool wrap, float wrap_width,
                       render::FaceId italic) {
  flat_ = flat;
  wrap_ = wrap;
  wrap_width_ = wrap_width;
  choice_mode_ = false;
  std::vector<TextPage> pages = layout(face, italic, text_scale);
  int digit_count = 0;
  for (const TextPage& page : pages)
    for (const LayoutGlyph& glyph : page.glyphs) digit_count = std::max(digit_count, glyph.digit + 1);
  digits_.assign(static_cast<size_t>(digit_count), 0);
  digit_cursor_ = std::max(0, digit_count - 1);
  tw_.start(std::move(pages));
  open_ = true;
  has_win_ = false;
  opening_.start(true);
  blink_ = 0;
  chosen_ = -1;
  chosen_text_.clear();
  line_count_ = 0;
  choice_ = 0;
  glyph_cursor_ = -1;
}

void DialogueBox::start_digits(int value) {
  const int count = static_cast<int>(digits_.size());
  int rest = std::abs(value);
  for (int i = count - 1; i >= 0; --i) {
    digits_[static_cast<size_t>(i)] = rest % 10;
    rest /= 10;
  }
  digit_cursor_ = std::max(0, count - 1);
}

bool DialogueBox::digit_entry() const {
  if (digits_.empty() || !open_ || tw_.closed()) return false;
  const TextPage* page = tw_.page();
  if (!page) return false;
  for (size_t i = 0; i < page->glyphs.size(); ++i)
    if (page->glyphs[i].digit >= 0) return tw_.visible() > i;
  return false;
}

void DialogueBox::move_digit(int step, int shift) {
  if (digits_.empty()) return;
  const int count = static_cast<int>(digits_.size());
  int& digit = digits_[static_cast<size_t>(digit_cursor_)];
  digit = ((digit + step) % 10 + 10) % 10;
  digit_cursor_ = ((digit_cursor_ + shift) % count + count) % count;
}

int DialogueBox::digit_value() const {
  int value = 0;
  for (int digit : digits_) value = value * 10 + digit;
  return value;
}

void DialogueBox::swap_faces(render::FaceId face, render::FaceId italic) {
  if (!open_ || tw_.closed()) {
    face_ = face;
    italic_ = italic;
    return;
  }
  // Same message, page, revealed count, waits and choice state.
  tw_.replace_pages(layout(face, italic, scale_));
}

namespace {

bool button_symbol(char32_t ch) { return ch == U'○' || ch == U'×' || ch == U'△' || ch == U'□'; }

}  // namespace

render::FaceId DialogueBox::glyph_face(char32_t ch, bool italic) const {
  if (symbol_face_ != render::kNoFace && button_symbol(ch)) return symbol_face_;
  return italic && italic_ != render::kNoFace ? italic_ : face_;
}

std::vector<TextPage> DialogueBox::layout(render::FaceId face, render::FaceId italic, float text_scale) {
  const import::Message& flat = flat_;
  const bool wrap = wrap_;
  face_ = face;
  italic_ = italic;
  // Every language but JP word-wraps.
  jp_ = !wrap;
  scale_ = text_scale;
  render::TextBatch* batch = text_;
  LayoutMetrics metrics;
  ps1_ = batch->is_ps1(face);
  batch->set_pixel_aspect(ps1_ ? kPs1RowScale : 1.0f);
  metrics.line_height = jp_ && !ps1_ ? kJpLinePitch * (text_scale / 0.5f) : batch->line_height(face, text_scale);
  batch->set_pixel_aspect(1.0f);
  metrics.max_width = wrap_width_ * (text_scale / 0.5f);
  if (ps1_) {
    // The disc's own text in the PS1 font: its line breaks as written, every glyph at the PS1 pen advance.
    metrics.advance = [batch, face, text_scale](char32_t ch) { return batch->advance(face, ch, text_scale); };
    metrics.glyph_width = [batch, face, text_scale](char32_t ch, bool) { return batch->advance(face, ch, text_scale); };
    metrics.max_width = 0;
  } else if (wrap)
    // Glyphs advance by the width they count for, on the 2-unit grid of the 640-wide layout.
    metrics.glyph_width = [this, batch, face, italic, text_scale](char32_t ch, bool slanted) {
      if (symbol_face_ != render::kNoFace && button_symbol(ch)) return jp_glyph_width(ch, 0.0f) * (text_scale / 0.5f);
      return wrap_glyph_width(batch->glyph_measure(slanted && italic != render::kNoFace ? italic : face, ch), slanted) * (text_scale / 0.5f);
    };
  else
    metrics.glyph_width = [batch, face, text_scale](char32_t ch, bool) { return jp_glyph_width(ch, batch->glyph_measure(face, ch)) * (text_scale / 0.5f); };
  metrics.pen_grid = ps1_ ? 0.0f : 2.0f;
  metrics.wrap = wrap && !ps1_;
  // Choice indent: non-JP only.
  if (choice_mode_ && wrap && !ps1_) {
    metrics.choice_space_first = 2.0f * 70.0f * 0.45f * (text_scale / 0.5f);
    metrics.choice_space = 2.0f * 20.0f * 0.45f * (text_scale / 0.5f);
  }
  if (wrap && !ps1_) {
    metrics.button_advance_spaced = 0.9f * 40.0f * (text_scale / 0.5f);
    metrics.button_advance = 0.9f * 55.0f * (text_scale / 0.5f);
  }
  line_h_ = metrics.line_height;
  // Make every glyph of the message available before the first frame that draws it.
  std::u32string all;
  for (const auto& tok : flat.tokens)
    if (tok.kind == import::TokKind::Text) all += tok.text;
  all += U"  0123456789";
  batch->prepare(face, all);
  if (italic != render::kNoFace) batch->prepare(italic, all);
  if (symbol_face_ != render::kNoFace) batch->prepare(symbol_face_, all);

  auto pages = layout_pages(flat, metrics);
  text_w_ = 0;
  // The frame's rows come from the text (starting at 1), no minimum height.
  int lines = 1;
  for (const TextPage& page : pages) {
    text_w_ = std::max(text_w_, page.width);
    lines = std::max(lines, page.lines);
  }
  lines_ = lines;
  text_h_ = static_cast<float>(lines) * line_h_;
  return pages;
}

void DialogueBox::update(float dt, TextPace pace) {
  if (!open_) return;
  blink_ += dt;
  const float text_dt = opening_.update(dt);
  if (text_dt > 0) tw_.update(text_dt, pace);
}

void DialogueBox::confirm() {
  if (!open_ || opening_.growing()) return;
  // In-window choice: the result is the cursor's *line number* in the message (the cursor starts at the first
  // option line), not the option index.
  // A message ending in {wend(n)} is in Closing while the list is up: the pick still counts.
  if ((tw_.state() == Typewriter::State::WaitClose || tw_.state() == Typewriter::State::Closing) && line_count_ > 0) {
    chosen_ = line_first_ + choice_;
    chosen_text_ = page_line_text(choice_line());
  }
  tw_.confirm();
  // The page cursor animation restarts on every page.
  blink_ = 0;
}

std::u32string DialogueBox::page_line_text(int line) const {
  std::u32string out;
  const TextPage* page = tw_.page();
  if (!page || line_h_ <= 0) return out;
  for (const LayoutGlyph& glyph : page->glyphs)
    if (static_cast<int>(std::lround(glyph.y / line_h_)) == line) {
      const bool digit = glyph.digit >= 0 && static_cast<size_t>(glyph.digit) < digits_.size();
      out += digit ? static_cast<char32_t>(U'0' + digits_[static_cast<size_t>(glyph.digit)]) : glyph.ch;
    }
  const auto blank = [](char32_t ch) { return ch == U' ' || ch == 0x3000 || ch == 0xA0; };
  while (!out.empty() && blank(out.back())) out.pop_back();
  size_t begin = 0;
  while (begin < out.size() && blank(out[begin])) ++begin;
  return out.substr(begin);
}

bool DialogueBox::auto_advance_due(float scale) const {
  if (!open_ || label_ || opening_.growing() || !tw_.waiting_for_input()) return false;
  if (line_count_ > 0 || !digits_.empty() || glyph_cursor_ >= 0) return false;
  return tw_.wait_seconds() >= auto_advance_seconds(tw_.read_glyphs(), jp_, scale);
}

void DialogueBox::rect(float x, float y, float w, float h, u32 color) {
  sprites_->draw(white_set_, x, y, w, h, 0, 0, 1, 1, color);
}

// Frame geometry for a text origin (x, y) (the first glyph's pen), widest line `text_width`, `lines` text lines. The frame's base line is
// 10 units right of the text origin (23.5 with the portrait on the left; JP: 6 left of it), less 270 with the portrait on the left (the
// face sits between the frame's left edge and the text). The left edge X0 is 40 left of the base line (JP: 25, 5 with the portrait on the
// left). The right corner starts past the end of the widest line by 36 (4 before it from three text lines on), by 253 with the portrait
// on the right (the face's room), by 233 with it on the left. The top row is 35 above the text origin (JP: 20).
DialogueBox::Geo DialogueBox::frame_geo(float x, float y, float text_width, int lines, bool has_portrait, bool portrait_left) const {
  return frame_geo_for(skin_idx_, jp_, x, y, text_width, lines, has_portrait, portrait_left);
}

DialogueBox::Geo DialogueBox::frame_geo_for(int skin_idx, bool jp, float x, float y, float text_width, int lines, bool has_portrait,
                                            bool portrait_left) {
  Geo geo;
  geo.skin = skin_idx;
  const bool face_left = has_portrait && portrait_left;
  const float base = x + (jp ? -6.0f : face_left ? 23.5f : 10.0f) - (face_left ? 270.0f : 0.0f);
  geo.X0 = base - (!jp ? 40.0f : face_left ? 5.0f : 25.0f);
  geo.Y0 = y - (jp ? kJpFrameDrop : 35.0f);
  geo.rows = lines + 1;
  if (has_portrait && geo.rows < 5) geo.rows = 5;
  geo.T0x = geo.X0 - 1.28f * kTW * (skin_idx == 0 ? 1.013f : 1.0f);
  geo.T0y = geo.Y0 - 1.35f * kTW - (skin_idx == 0 ? 1.0f : 0.0f);
  geo.last = geo.Y0 + static_cast<float>(geo.rows - 1) * kTW;
  // skin8_two_rows = skin 8 with two rows (a one-line message): the bottom corner sits lower
  const bool skin8_two_rows = skin_idx == 8 && geo.rows == 2;
  geo.B0y = (skin8_two_rows && !has_portrait) ? geo.last + 0.15f * kTH - 0.17f * kTW
                                              : geo.last + 0.5f * kTH - (skin8_two_rows ? 0.425f : 0.95f) * kTW;
  geo.R0x = base + text_width + (!has_portrait ? (lines >= 3 ? -4.0f : 36.0f) : face_left ? 233.0f : 253.0f);
  // Fill columns up to the right corner's far edge (the fill is cut at the corner's middle).
  geo.cols = 0;
  while (geo.X0 + static_cast<float>(geo.cols) * kTW <= geo.R0x + kCorner && geo.cols < 25) ++geo.cols;
  return geo;
}

DialogueBox::FrameSize DialogueBox::frame_size(int skin_idx, float text_width, int lines) {
  const Geo geo = frame_geo_for(skin_idx, false, 0, 0, text_width, std::max(1, lines), false, false);
  FrameSize size;
  size.w = geo.R0x + kCorner - geo.T0x;
  size.h = geo.B0y + kCorner - geo.T0y;
  size.rows = geo.rows;
  size.cols = geo.cols;
  return size;
}

// Where draw_tiles cuts the fill of a portrait-less window: past the right corner piece's left edge, and past the bottom corner piece's
// top edge (skin 5 keeps its last row whole).
static float fill_right_of(int skin_idx) { return kCorner * 0.5f - (skin_idx == 0 ? 10.0f : 0.0f); }
static constexpr float kFillBottom = kCorner * 0.5f;
static constexpr float kCornerDrop = 0.5f * kTH - 0.95f * kTW;

// The inverse of frame_geo_for for a portrait-less window: the fill origin is the box's corner, the row count comes from its height, the
// corner pieces sit where a message window of that fill has them.
DialogueBox::Geo DialogueBox::frame_geo_box(int skin_idx, float left, float top, float right, float bottom) {
  Geo geo;
  geo.skin = skin_idx;
  geo.X0 = left;
  geo.Y0 = top;
  geo.T0x = left - 1.28f * kTW * (skin_idx == 0 ? 1.013f : 1.0f);
  geo.T0y = top - 1.35f * kTW - (skin_idx == 0 ? 1.0f : 0.0f);
  const float rows = skin_idx == 5 ? (bottom - top) / kTW : (bottom - kFillBottom - kCornerDrop - top) / kTW + 1.0f;
  geo.rows = std::max(2, static_cast<int>(std::lround(rows)));
  geo.last = geo.Y0 + static_cast<float>(geo.rows - 1) * kTW;
  geo.B0y = skin_idx == 8 && geo.rows == 2 ? geo.last + 0.15f * kTH - 0.17f * kTW : geo.last + kCornerDrop;
  geo.R0x = std::max(right - fill_right_of(skin_idx), geo.T0x + kCorner);
  geo.cols = 0;
  while (geo.X0 + static_cast<float>(geo.cols) * kTW <= geo.R0x + kCorner && geo.cols < 25) ++geo.cols;
  return geo;
}

DialogueBox::FrameBox DialogueBox::frame_box(int skin_idx, float left, float top, float right, float bottom) {
  const Geo geo = frame_geo_box(skin_idx, left, top, right, bottom);
  FrameBox box;
  box.left = geo.X0;
  box.top = geo.Y0;
  box.right = geo.R0x + fill_right_of(skin_idx);
  box.bottom = skin_idx == 5 ? geo.Y0 + static_cast<float>(geo.rows) * kTW : geo.B0y + kFillBottom;
  box.rows = geo.rows;
  box.outer_w = geo.R0x + kCorner - geo.T0x;
  box.outer_h = geo.B0y + kCorner - geo.T0y;
  return box;
}

void DialogueBox::draw_frame(float left, float top, float right, float bottom, float alpha, float vw, float vh, const render::CanvasFit* fit) {
  if (!sprites_ || !skin_set_ || skin_mode_ != mode_ || alpha * 255.0f < 1.0f) return;
  const render::OverlayFit of = fit ? render::OverlayFit{fit->s, fit->s, fit->ox, fit->oy} : render::overlay_fit(vw, vh);
  const float zoom = of.sx;
  const float flat = of.sy / of.sx;
  yo_ = of.oy / flat;
  const float canvas_left = (vw / zoom - 1280.0f) * 0.5f;
  sprites_->set_view(vw, vh / flat);
  draw_tiles(frame_geo_box(skin_idx_, canvas_left + left, top, canvas_left + right, bottom), zoom, alpha, false, false);
  sprites_->set_view(vw, vh);
}

void DialogueBox::draw_portrait(int face_id, float x, float y, float size, float alpha, float vw, float vh) {
  if (!sprites_ || face_id < 0 || face_id >= 92 || !vfs_ || alpha * 255.0f < 1.0f) return;
  const std::string key = vfs_->cache_key((mode_ == ArtMode::Hd ? portrait_set_ : std::string("ps1")) + "/" + kFaceNames[face_id]);
  const auto it = faces_.find(key);
  if (it == faces_.end() || !it->second || !it->second->set) return;
  const render::OverlayFit of = render::overlay_fit(vw, vh);
  const float zoom = of.sx;
  const float flat = of.sy / of.sx;
  const float canvas_left = (vw / zoom - 1280.0f) * 0.5f;
  sprites_->set_view(vw, vh / flat);
  sprites_->draw(it->second->set, (canvas_left + x) * zoom, y * zoom + of.oy / flat, size * zoom, size * zoom, 0, 0, 1, 1,
                 pack_rgba(255, 255, 255, static_cast<u8>(255.0f * alpha)));
  sprites_->set_view(vw, vh);
}

void DialogueBox::draw_tiles(const Geo& geo, float zoom, float alpha, bool has_portrait, bool portrait_left) {
  const bool light = geo.skin <= 5;
  const u32 colF = pack_rgba(255, 255, 255, static_cast<u8>(255.0f * alpha));
  const u32 colG = pack_rgba(255, 255, 255, static_cast<u8>(255.0f * alpha * (light ? 0.85f : 1.0f)));
  auto quad = [&](float x, float y, float w, float h, float u0, float v0, float du, float dv, u32 col, bool mirror = false) {
    if (w <= 0 || h <= 0) return;
    const float ua = mirror ? u0 + du : u0, ub = mirror ? u0 : u0 + du;
    sprites_->draw(skin_set_, x * zoom, y * zoom + yo_, w * zoom, h * zoom, ua, v0, ub, v0 + dv, col);
  };
  const float rightLimit = geo.R0x;
  // Fill grid.
  for (int row = 0; row < geo.rows; ++row)
    for (int col = 0; col < geo.cols; ++col) {
      const float x = geo.X0 + static_cast<float>(col) * kTW, y = geo.Y0 + static_cast<float>(row) * kTW;
      if (x > rightLimit + kTH) continue;
      float w = kTW, h = kTW, du = 0.1232f;
      if (x + kTW > rightLimit + kCorner * 0.5f - (geo.skin == 0 ? 10 : 0)) {
        const float frac = std::clamp((rightLimit + kCorner * 0.5f - (geo.skin == 0 ? 10 : 0) - x) / kTW, 0.0f, 1.0f);
        w = kTW * frac;
        du *= frac;
      }
      if (!has_portrait && geo.skin != 5 && row == geo.rows - 1) {
        const float fv = (kTW - (y + kTW - (geo.B0y + kCorner * 0.5f))) / kTW;
        h = kTW * std::clamp(fv, 0.0f, 1.0f);
      }
      quad(x, y, w, h, (col & 1) ? 0.125f : 0.0f, (row & 1) ? 0.49925f : 0.335f, du, 0.165f, colG);
    }
  // Face.
  if (has_portrait && face_now_ && face_now_->set) {
    const float fy = geo.rows < 6 ? geo.Y0 + 12.5f
                                  : geo.Y0 + static_cast<float>(geo.rows / 2 - 2) * kTW - kTW * ((geo.rows % 2 == 0) ? 0.28f : -0.1f);
    float fx;
    if (portrait_left) fx = geo.X0 + 2;
    else fx = geo.R0x + kCorner * (geo.skin == 0 ? 0.32f : 0.4f) - 280.0f * (geo.skin == 0 ? 0.9f : 1.0f);
    sprites_->draw(face_now_->set, fx * zoom, fy * zoom + yo_, 280 * zoom, 280 * zoom, portrait_left ? 1.0f : 0.0f, 0, portrait_left ? 0.0f : 1.0f, 1,
                   colF);
  }
  frame_pieces(geo, [&](const Piece& piece) { quad(piece.x, piece.y, piece.w, piece.h, piece.u, piece.v, piece.du, piece.dv, colF); });
}

void DialogueBox::frame_pieces(const Geo& geo, const std::function<void(const Piece&)>& out) {
  const SkinUv& uv = kSkins[std::clamp(geo.skin, 0, 15)];
  // Top / bottom edges.
  const float bk = geo.skin == 2 ? -0.09f : geo.skin == 5 ? -0.18f : geo.skin == 6 ? -0.175f : geo.skin == 9 ? -0.184f : geo.skin == 10 ? -0.167f : -0.187f;
  for (int j = 1; j <= 19; ++j) {
    const float x = static_cast<float>(j) * kTH + 1.5f * 0.98f * kTH + geo.T0x - kTW / 1.03f + kTW;
    if (x > geo.R0x) break;
    out({x, geo.T0y + 1.475f * kTH - kTW * 1.05f, kTH, kTH, 0, 0, 0.123f, 0.16667f});
    out({x, geo.last + 0.5f * kTH - kTW * bk, kTH, kTH, 0, uv.bv, 0.123f, uv.bdv});
  }
  // Left edge.
  const float lk = geo.skin == 0 ? 1.02f : geo.skin == 6 ? 0.99f : geo.skin == 8 ? 1.01f : 1.0f;
  for (int i = 0; i < geo.rows; ++i) {
    const float y = geo.T0y + 2.68f * kTW + static_cast<float>(i) * kTH * 0.999f;
    if (!(geo.B0y + 30 > y + 0.2f * kTH)) break;
    out({geo.X0 - 0.735f * kTW * lk, y, kTH, kTH, uv.lu, 0, uv.ldu, uv.ldv});
  }
  // Corners T0, B0.
  // Skin 8, one text line: the corner sheets' v0 shift.
  const bool f8 = geo.skin == 8 && geo.rows == 2;
  out({geo.T0x, geo.T0y, kCorner, kCorner, 0.3125f, f8 ? 0.004f : 0.0f, 0.3125f, 0.416f});
  out({geo.T0x, geo.B0y, kCorner, kCorner, 0.3125f, f8 ? 0.43f : uv.b0v, 0.3125f, 0.416f});
  // Right edge, R0, R24.
  out({geo.R0x, geo.T0y, kCorner, kCorner, uv.r0u, f8 ? 0.004f : 0.0f, uv.r0du, 0.416f});
  static const float kR[16] = {.32f, .4f, .4f, .4f, .32f, .368f, .407f, .4f, .404f, .403f, .4035f, .404f, .4f, .4f, .4f, .4f};
  for (int i = 1; i < geo.rows; ++i) {
    const float y = geo.T0y + 1.615f * kTW + static_cast<float>(i) * kTH - (geo.skin == 0 ? 1.0f : 0.0f);
    if (y > geo.B0y) break;
    out({geo.R0x + kCorner * kR[std::clamp(geo.skin, 0, 15)], y, kTH, kTH, uv.ru, uv.rv, uv.rdu, uv.rdv});
  }
  out({geo.R0x, geo.B0y, kCorner, kCorner, uv.r0u, f8 ? 0.43f : uv.r24v, uv.r0du, 0.416f});
}

// The frame's pixels on a one-unit grid over its outer bounds (each cell takes the sheet texel under its centre), then per row the side
// edges nearest the box's centre, and the top / bottom edges over the middle half of the width.
const DialogueBox::FrameClear& DialogueBox::frame_clear(float left, float top, float right, float bottom) {
  const float box[4] = {left, top, right, bottom};
  if (clear_loads_ == skin_loads_ && skin_loads_ != 0 && std::equal(box, box + 4, clear_box_) && skin_current(skin_idx_)) return clear_;
  FrameClear& clear = clear_;
  clear = FrameClear{};
  clear.box_left_ = left, clear.box_top_ = top, clear.box_right_ = right, clear.box_bottom_ = bottom;
  clear.top_ = top, clear.bottom_ = bottom, clear.rows_from_ = top;
  std::copy(box, box + 4, clear_box_);
  clear_loads_ = skin_loads_;
  if (!skin_current(skin_idx_) || skin_alpha_.empty()) return clear;
  const FrameBox fill = frame_box(skin_idx_, left, top, right, bottom);
  clear.box_left_ = fill.left, clear.box_top_ = fill.top, clear.box_right_ = fill.right, clear.box_bottom_ = fill.bottom;
  const Geo geo = frame_geo_box(skin_idx_, left, top, right, bottom);
  const int x0 = static_cast<int>(std::floor(geo.T0x)), y0 = static_cast<int>(std::floor(geo.T0y));
  const int cols = static_cast<int>(std::ceil(geo.R0x + kCorner)) - x0 + 1, rows = static_cast<int>(std::ceil(geo.B0y + kCorner)) - y0 + 1;
  std::vector<u8> cover(static_cast<size_t>(cols) * static_cast<size_t>(rows), 0);
  const int sheet_w = static_cast<int>(skin_w_), sheet_h = static_cast<int>(skin_h_);
  frame_pieces(geo, [&](const Piece& piece) {
    if (piece.w <= 0 || piece.h <= 0) return;
    const int cx0 = std::max(0, static_cast<int>(std::ceil(piece.x - 0.5f)) - x0), cx1 = std::min(cols, static_cast<int>(std::ceil(piece.x + piece.w - 0.5f)) - x0);
    const int cy0 = std::max(0, static_cast<int>(std::ceil(piece.y - 0.5f)) - y0), cy1 = std::min(rows, static_cast<int>(std::ceil(piece.y + piece.h - 0.5f)) - y0);
    for (int cy = cy0; cy < cy1; ++cy) {
      const float v = piece.v + piece.dv * (static_cast<float>(cy + y0) + 0.5f - piece.y) / piece.h;
      const int ty = std::clamp(static_cast<int>(v * skin_h_), 0, sheet_h - 1);
      for (int cx = cx0; cx < cx1; ++cx) {
        const float u = piece.u + piece.du * (static_cast<float>(cx + x0) + 0.5f - piece.x) / piece.w;
        const int tx = std::clamp(static_cast<int>(u * skin_w_), 0, sheet_w - 1);
        if (skin_alpha_[static_cast<size_t>(ty) * sheet_w + tx] >= 128) cover[static_cast<size_t>(cy) * cols + cx] = 1;
      }
    }
  });
  const auto covered = [&](int x, int y) {
    const int cx = x - x0, cy = y - y0;
    return cx >= 0 && cy >= 0 && cx < cols && cy < rows && cover[static_cast<size_t>(cy) * cols + cx] != 0;
  };
  const int mid_x = static_cast<int>(std::lround((left + right) * 0.5f)), mid_y = static_cast<int>(std::lround((top + bottom) * 0.5f));
  const int quarter = static_cast<int>((right - left) * 0.25f);
  int inner_top = y0, inner_bottom = y0 + rows;
  for (int x = mid_x - quarter; x <= mid_x + quarter; ++x) {
    for (int y = mid_y; y >= y0; --y)
      if (covered(x, y)) {
        inner_top = std::max(inner_top, y + 1);
        break;
      }
    for (int y = mid_y; y < y0 + rows; ++y)
      if (covered(x, y)) {
        inner_bottom = std::min(inner_bottom, y);
        break;
      }
  }
  clear.top_ = std::max(clear.box_top_, static_cast<float>(inner_top));
  clear.bottom_ = std::min(clear.box_bottom_, static_cast<float>(inner_bottom));
  clear.rows_from_ = static_cast<float>(y0);
  clear.left_edge_.assign(static_cast<size_t>(rows), clear.box_left_);
  clear.right_edge_.assign(static_cast<size_t>(rows), clear.box_right_);
  for (int cy = 0; cy < rows; ++cy) {
    for (int x = mid_x; x >= x0; --x)
      if (covered(x, cy + y0)) {
        clear.left_edge_[static_cast<size_t>(cy)] = static_cast<float>(x + 1);
        break;
      }
    for (int x = mid_x; x < x0 + cols; ++x)
      if (covered(x, cy + y0)) {
        clear.right_edge_[static_cast<size_t>(cy)] = static_cast<float>(x);
        break;
      }
  }
  return clear;
}

float DialogueBox::FrameClear::left(float y0, float y1) const {
  float edge = box_left_;
  if (left_edge_.empty()) return edge;
  const int from = std::max(0, static_cast<int>(std::floor(y0 - rows_from_)));
  const int to = std::min(static_cast<int>(left_edge_.size()), static_cast<int>(std::ceil(y1 - rows_from_)));
  for (int row = from; row < to; ++row) edge = std::max(edge, left_edge_[static_cast<size_t>(row)]);
  return edge;
}

float DialogueBox::FrameClear::right(float y0, float y1) const {
  float edge = box_right_;
  if (right_edge_.empty()) return edge;
  const int from = std::max(0, static_cast<int>(std::floor(y0 - rows_from_)));
  const int to = std::min(static_cast<int>(right_edge_.size()), static_cast<int>(std::ceil(y1 - rows_from_)));
  for (int row = from; row < to; ++row) edge = std::min(edge, right_edge_[static_cast<size_t>(row)]);
  return edge;
}

int DialogueBox::first_choice_line(const TextPage& page, float line_h) {
  if (line_h <= 0) return -1;
  int best = -1;
  for (size_t i = 0; i + 2 < page.glyphs.size(); ++i) {
    const LayoutGlyph& glyph = page.glyphs[i];
    const int line = static_cast<int>(std::lround(glyph.y / line_h));
    if (best >= 0 && line >= best) break;
    const bool start = i == 0 || static_cast<int>(std::lround(page.glyphs[i - 1].y / line_h)) != line;
    auto sp = [](char32_t ch) { return ch == U' ' || ch == 0x3000; };
    if (start && sp(glyph.ch) && sp(page.glyphs[i + 1].ch) && sp(page.glyphs[i + 2].ch)) {
      best = line;
      break;
    }
  }
  return best;
}

std::vector<int> DialogueBox::guest_choice_lines(const import::Message& ps1) {
  std::vector<int> out(1, -1);
  int newlines = 0, n75 = 0;
  bool at_entry0 = true;
  for (const import::Token& token : ps1.tokens) {
    switch (token.kind) {
      case import::TokKind::Page:
        out.push_back(-1);
        newlines = n75 = 0;
        at_entry0 = true;
        break;
      case import::TokKind::Newline:
        if (!at_entry0) ++newlines;
        at_entry0 = false;
        break;
      case import::TokKind::Text:
        for (char32_t ch : token.text) {
          at_entry0 = false;
          if (ch == 0x3000 && ++n75 == 3) out.back() = newlines;
        }
        break;
      default: at_entry0 = false; break;
    }
  }
  return out;
}

int DialogueBox::map_choice_line(int translated_first, int guest_first, int row) {
  if (translated_first < 0 || guest_first < 0) return row;
  return std::max(0, translated_first - guest_first + row);
}

int DialogueBox::picking_line() const {
  const Typewriter::State st = tw_.state();
  return open_ && line_count_ > 0 && (st == Typewriter::State::WaitClose || st == Typewriter::State::Closing) ? choice_line() : -1;
}

int DialogueBox::choice_line() const {
  const int row = line_first_ + choice_;
  const TextPage* current_page = tw_.page();
  if (!current_page || guest_lines_.empty()) return row;
  // The translation may merge or split pages: the last translated page is the last guest page (the choice list ends the message).
  const size_t pg = tw_.page_index() + 1 >= tw_.page_count() ? guest_lines_.size() - 1 : std::min(tw_.page_index(), guest_lines_.size() - 1);
  return map_choice_line(first_choice_line(*current_page, line_h_), guest_lines_[pg], row);
}

DialogueBox::ChoiceCursor DialogueBox::choice_cursor(const TextPage& page, float line_h, int line, bool jp, int skin_idx) {
  ChoiceCursor cursor;
  if (line_h <= 0) return cursor;
  for (const LayoutGlyph& glyph : page.glyphs)
    if (static_cast<int>(std::lround(glyph.y / line_h)) == line) {
      const bool s13 = skin_idx >= 1 && skin_idx <= 3;
      const float off = jp ? (s13 ? -15.0f : -10.0f) : (s13 ? 0.0f : 5.0f);
      cursor.valid = true;
      cursor.x = glyph.x;
      cursor.y = glyph.y - off;
      break;
    }
  return cursor;
}

void DialogueBox::draw(float vw, float vh, const render::CanvasFit* fit) {
  if (!open_ || tw_.closed() || !sprites_) return;
  const float alpha = opening_.alpha();
  if (alpha * 255.0f < 1.0f) return;
  if (ps1_) return draw_ps1(vw, vh, fit, alpha);
  // The window draws RDE's canvas (render::overlay_fit), flatter than wide, in a view whose y unit is sy / sx pixels so that one zoom
  // serves both axes; the PS1-resolution pass (explicit fit) draws into the target's own pixels. The text snaps to the pixel grid.
  const render::OverlayFit of = fit ? render::OverlayFit{fit->s, fit->s, fit->ox, fit->oy} : render::overlay_fit(vw, vh);
  const float zoom = of.sx;
  const float flat = of.sy / of.sx;
  yo_ = of.oy / flat;
  struct View {
    render::SpriteBatch* sprites;
    render::TextBatch* batch;
    float vw, vh;
    ~View() {
      sprites->set_view(vw, vh);
      if (batch) batch->set_pixel_grid(0.0f, 0.0f), batch->set_pixel_aspect(1.0f);
    }
  } view{sprites_, text_, vw, vh};
  sprites_->set_view(vw, vh / flat);
  if (text_) text_->set_pixel_grid(1.0f, flat);
  // Both art modes draw the same frame model; only the skin texture (and the font face chosen by the caller) differs.
  const bool tiled = skin_set_ && skin_mode_ == mode_ && !label_;
  const float cw = vw / zoom;
  const bool has_portrait = portrait_ >= 0 && portrait_on_ && !label_;
  float bx, by, bw, bh, tx, ty;
  Geo geo;
  if (tiled) {
    const int lines = std::max(1, lines_);
    Geo g0 = frame_geo(0, 0, text_w_, lines, has_portrait, has_portrait && portrait_left_);
    const float minx = g0.T0x, maxx = g0.R0x + kCorner;
    float ox, oy;
    if (has_win_) {
      // Glyph 0 at ((2 x + (portrait left ? 124 : -4)) * 2, 2 y * 960 / 432), JP 4 rows higher and truncated; the frame is kept
      // inside the canvas (screen clamp).
      ox = (cw - 1280.0f) * 0.5f + 4.0f * static_cast<float>(win_x_) + (has_portrait && portrait_left_ ? 248.0f : -8.0f);
      oy = jp_ ? std::floor(2.0f * static_cast<float>(win_y_ - kJpOriginRows) * kCanvasHeight / 432.0f + 1e-3f)
               : 2.0f * static_cast<float>(win_y_) * kCanvasHeight / 432.0f;
      const Geo g1 = frame_geo(ox, oy, text_w_, lines, has_portrait, has_portrait && portrait_left_);
      const float frame_left = g1.T0x, frame_right = g1.R0x + kCorner, frame_bottom = g1.B0y + kCorner;
      if (frame_right - frame_left >= cw) ox += (cw - (frame_right + frame_left)) * 0.5f;
      else if (frame_right > cw) ox -= frame_right - cw;
      else if (frame_left < 0) ox -= frame_left;
      if (frame_bottom > kCanvasHeight) oy -= frame_bottom - kCanvasHeight;
    } else {
      ox = (cw - (maxx - minx)) * 0.5f - minx;
      oy = kCanvasHeight - 8.0f - (g0.B0y + kCorner);
    }
    geo = frame_geo(ox, oy, text_w_, lines, has_portrait, has_portrait && portrait_left_);
    tx = ox;
    ty = oy;
    bx = geo.T0x;
    by = geo.T0y;
    bw = geo.R0x + kCorner - geo.T0x;
    bh = geo.B0y + kCorner - geo.T0y;
    draw_tiles(geo, zoom, alpha, has_portrait, has_portrait && portrait_left_);
  } else {
    // Frameless: the world-map label window, or no skin texture could be loaded (nothing is drawn in place of the frame).
    const float padx = kPadX, pady = kPadY;
    bw = std::max(text_w_ + 2 * padx, 520.0f);
    bh = text_h_ + 2 * pady;
    bx = has_win_ && !label_ ? 4.0f * static_cast<float>(win_x_) - padx : (cw - bw) * 0.5f;
    by = label_ ? 4.0f * 0x41 - pady : has_win_ ? 4.0f * static_cast<float>(win_y_) - pady : kCanvasHeight - bh - kBottomMargin;
    tx = label_ ? (cw - text_w_) * 0.5f : bx + padx;
    ty = by + pady;
    // Labels are placed like any window (world-map names sit above their marker).
    if (label_ && has_win_) {
      tx = (cw - 1280.0f) * 0.5f + 4.0f * static_cast<float>(win_x_) - 8.0f;
      ty = 2.0f * static_cast<float>(win_y_) * kCanvasHeight / 432.0f;
    }
  }
  // Choice highlight: the selected option line is drawn in colour 6 (orange) once the choice is up.
  const Typewriter::State st = tw_.state();
  // Closing covers a {wend(n)} list.
  const bool choosing = line_count_ > 0 && (st == Typewriter::State::WaitClose || st == Typewriter::State::Closing);
  const int hl_line = choice_line();

  const TextPage* page = tw_.page();
  draw_text(tx, ty, zoom, alpha, choosing, hl_line);

  // Wait cursor (both art modes): the leaf quad of the skin texture (70 x 70, uv (u0, 0.83333) size (0.124, 0.16667),
  // u0 = {.5, .625, .75, .875}[phase], phase 0..4 advancing every 5 frames and wrapping, phase 4 shows the last frame again), at the end of the revealed text
  // of the page, its top 35 above the last line's lower edge.
  if (tiled && tw_.waiting_for_input() && page && !page->glyphs.empty() && line_count_ == 0 && glyph_cursor_ < 0) {
    const u32 shown = std::min<u32>(tw_.visible(), static_cast<u32>(page->glyphs.size()));
    if (shown > 0) {
      const LayoutGlyph& glyph = page->glyphs[shown - 1];
      const float cx = tx + glyph.x + text_->advance(face_, glyph.ch, scale_) + 8.0f;
      const float cy = ty + glyph.y + line_h_ - 35.0f;
      // phase 0..4 cycles (advanced every period frames, wrapping); phase 4 repeats the last leaf frame.
      const int phase = std::min(3, static_cast<int>(blink_ / (5.0f / 30.0f)) % 5);
      const float u0 = 0.5f + 0.125f * static_cast<float>(phase);
      sprites_->draw(skin_set_, cx * zoom, cy * zoom + yo_, 70.0f * zoom, 70.0f * zoom, u0, 0.83333f, u0 + 0.124f, 1.0f,
                     pack_rgba(255, 255, 255, static_cast<u8>(255.0f * alpha)));
    }
  }

  // In-window choice (field MULTI_CHOICE): the skin's hand (u0 {0, .125, .25,
  // .375}, v0 0.83333, 70 x 70) at the first glyph of the selected line (x = glyph x), y = glyph y - off with
  // off = non-JP: skins 1-3 0, else 5; JP: skins 1-3 -15, else -10.
  // Also drawn in a frameless label window: the hand only needs the skin sheet.
  ChoiceCursor cc;
  if (choosing && skin_set_ && skin_mode_ == mode_ && page) cc = choice_cursor(*page, line_h_, hl_line, jp_, skin_idx_);
  if (glyph_cursor_ >= 0 && skin_set_ && skin_mode_ == mode_ && page && static_cast<size_t>(glyph_cursor_) < page->glyphs.size()) {
    const LayoutGlyph& glyph = page->glyphs[static_cast<size_t>(glyph_cursor_)];
    cc = choice_cursor(*page, line_h_, static_cast<int>(std::lround(glyph.y / line_h_)), jp_, skin_idx_);
    cc.x = glyph.x;
  }
  if (cc.valid) {
    const int phase = std::min(3, static_cast<int>(blink_ / (5.0f / 30.0f)) % 5);
    const float u0 = 0.125f * static_cast<float>(phase);
    sprites_->draw(skin_set_, (tx + cc.x) * zoom, (ty + cc.y) * zoom + yo_, cc.w * zoom, cc.h * zoom, u0, 0.83333f, u0 + 0.124f, 1.0f,
                   pack_rgba(255, 255, 255, static_cast<u8>(255.0f * alpha)));
  }
}

void DialogueBox::draw_text(float tx, float ty, float zoom, float alpha, bool choosing, int hl_line) {
  const TextPage* page = tw_.page();
  if (!page) return;
  const u32 shown = std::min<u32>(tw_.visible(), static_cast<u32>(page->glyphs.size()));
  const u32 a = static_cast<u32>(255.0f * alpha);
  for (render::TextBatch::Pass pass : {render::TextBatch::Pass::Backdrop, render::TextBatch::Pass::Fill}) {
    for (u32 i = 0; i < shown; ++i) {
      const LayoutGlyph& glyph = page->glyphs[i];
      if (glyph.button >= 0) continue;
      bool hl = choosing && line_h_ > 0 && static_cast<int>(std::lround(glyph.y / line_h_)) == hl_line;
      char32_t ch = glyph.ch;
      // A number-entry digit shows the entry's value; the cursor digit is highlighted.
      if (glyph.digit >= 0 && static_cast<size_t>(glyph.digit) < digits_.size()) {
        ch = static_cast<char32_t>(U'0' + digits_[static_cast<size_t>(glyph.digit)]);
        hl = hl || glyph.digit == digit_cursor_;
      }
      const u32 colour = ps1_ ? (hl ? ps1_highlight(a) : ps1_text_color(glyph.color, a)) : text_color(hl ? u8{6} : glyph.color, a);
      text_->draw_glyph(glyph_face(ch, glyph.italic), ch, (tx + glyph.x) * zoom, (ty + glyph.y) * zoom + yo_, colour, scale_ * zoom, pass);
    }
  }
  for (u32 i = 0; i < shown; ++i) {
    const LayoutGlyph& glyph = page->glyphs[i];
    if (glyph.button >= 0) draw_button(glyph.button, tx + glyph.x, ty + glyph.y + kButtonDrop * (scale_ / 0.5f), zoom, alpha);
  }
}

// The PS1's field window around the text area the field engine placed (set_ps1_window: its top-left and size in field pixels; without
// one, the layout's size at the bottom centre): the skin's frame and fill around a box 8 wider than the text area and 13 per line high,
// the fill halves semi-transparent; the portrait, the text, the page leaf and the choice hand at the PS1's offsets (kPs1*). Everything
// is placed in field pixels and mapped to the canvas as the field picture is (kPs1Unit, kPs1RowScale).
void DialogueBox::draw_ps1(float vw, float vh, const render::CanvasFit* fit, float alpha) {
  const render::CanvasFit cf = fit ? *fit : render::canvas_fit(vw, vh);
  const float zoom = cf.s;
  yo_ = cf.oy;
  struct TextGrid {
    render::TextBatch* batch;
    ~TextGrid() { batch->set_pixel_grid(0.0f, 0.0f), batch->set_pixel_aspect(1.0f); }
  } text_grid{text_};
  text_->set_pixel_grid(1.0f, 1.0f);
  text_->set_pixel_aspect(kPs1RowScale);
  const float canvas_left = (vw / zoom - kCanvasWidth) * 0.5f;
  auto canvas_x = [&](float x) { return canvas_left + kPs1Unit * x; };
  auto canvas_y = [&](float y) { return kPs1Unit * (render::kFieldCrop + y * kPs1RowScale); };
  auto quad = [&](const render::TexRef& tex, float x, float y, float w, float h, float u0, float v0, float u1, float v1, u32 colour) {
    sprites_->draw(tex, canvas_x(x) * zoom, canvas_y(y) * zoom + yo_, kPs1Unit * w * zoom, kPs1Unit * kPs1RowScale * h * zoom, u0, v0, u1, v1,
                   colour);
  };
  const u8 a = static_cast<u8>(255.0f * alpha);
  const u32 opaque = pack_rgba(255, 255, 255, a);
  const bool has_portrait = portrait_ >= 0 && portrait_on_ && !label_;
  const bool face_left = has_portrait && portrait_left_;
  const bool skinned = skin_set_ && skin_mode_ == mode_;

  int width = win_w_, lines = win_lines_;
  if (!has_win_ || width <= 0) {
    width = static_cast<int>(std::lround(text_w_ / kPs1Unit)) + kPs1LeafRoom + (has_portrait ? kPs1FaceRoom : 0);
    lines = has_portrait ? std::max(4, lines_) : lines_;
  }
  lines = std::max(1, lines);
  const int box_w = width + kPs1FrameExtra, box_h = lines * kPs1LineHeight;
  const int left = (has_win_ ? win_x_ : 0xA0 - width / 2) - kPs1TextInset;
  const int top = has_win_ ? win_y_ : 0xB7 - box_h / 2;
  const int text_x = left + kPs1TextInset + (face_left ? kPs1FaceRoom : 0);

  // The fill under the portrait, the frame over it.
  std::vector<WinQuad> pieces;
  if (skinned && !label_)
    pieces = build_skin_rect(static_cast<float>(left + box_w / 2), static_cast<float>(top + box_h / 2), box_w, box_h, 1.0f, false);
  auto draw_pieces = [&](bool fill) {
    const u32 colour = fill ? pack_rgba(255, 255, 255, static_cast<u8>(a / 2)) : opaque;
    for (const WinQuad& piece : pieces)
      if (piece.fill == fill) quad(skin_set_, piece.x, piece.y, piece.w, piece.h, piece.u0, piece.v0, piece.u0 + piece.du, piece.v0 + piece.dv, colour);
  };
  draw_pieces(true);
  if (has_portrait && face_now_ && face_now_->set) {
    // On the right the face's left column is the box centre + half the width (rounded down) - 63; on the left it starts 2 left of the
    // box and is drawn mirrored across 63 texels, column j showing texel 63 - round(63 j / 64).
    const float face_x = static_cast<float>(face_left ? left - 2 : left + box_w / 2 * 2 - (kPs1FaceSize - 1));
    const float face_y = static_cast<float>(top + box_h / 2 - kPs1FaceSize / 2);
    const float size = static_cast<float>(kPs1FaceSize);
    const float u0 = face_left ? (size - 0.5f) / size : 0.0f, u1 = face_left ? 0.5f / size : 1.0f;
    quad(face_now_->set, face_x, face_y, size, size, u0, 0, u1, 1, opaque);
  }
  draw_pieces(false);

  const Typewriter::State st = tw_.state();
  const bool choosing = line_count_ > 0 && (st == Typewriter::State::WaitClose || st == Typewriter::State::Closing);
  const int hl_line = choice_line();
  draw_text(canvas_x(static_cast<float>(text_x)), canvas_y(static_cast<float>(top)), zoom, alpha, choosing, hl_line);

  // Leaf and hand frames of the skin sheet (128 x 96): 16 x 16 at v 80, the hand's at u 0..48, the leaf's at u 64..112.
  const TextPage* page = tw_.page();
  const int phase = std::min(3, static_cast<int>(blink_ / (5.0f / 30.0f)) % 5);
  // The PS1's leaf runs its four frames in order, four 30 Hz field frames each.
  const int leaf_phase = static_cast<int>(blink_ / (4.0f / 30.0f)) % 4;
  auto cursor = [&](int frame, float x, float y) {
    const float u0 = static_cast<float>(frame * kPs1Cursor) / 128.0f, v0 = 80.0f / 96.0f;
    quad(skin_set_, x, y, kPs1Cursor, kPs1Cursor, u0, v0, u0 + kPs1Cursor / 128.0f, v0 + kPs1Cursor / 96.0f, opaque);
  };
  auto line_of = [&](const LayoutGlyph& glyph) { return line_h_ > 0 ? static_cast<int>(std::lround(glyph.y / line_h_)) : 0; };
  if (skinned && !label_ && tw_.waiting_for_input() && page && !page->glyphs.empty() && line_count_ == 0 && glyph_cursor_ < 0) {
    const u32 shown = std::min<u32>(tw_.visible(), static_cast<u32>(page->glyphs.size()));
    if (shown > 0) {
      const LayoutGlyph& glyph = page->glyphs[shown - 1];
      const float pen = (glyph.x + text_->advance(face_, glyph.ch, scale_)) / kPs1Unit;
      cursor(4 + leaf_phase, static_cast<float>(text_x) + pen, static_cast<float>(top + line_of(glyph) * kPs1LineHeight + kPs1LeafDrop));
    }
  }
  if (!skinned || !page) return;
  int hand_line = -1;
  float hand_x = static_cast<float>(text_x + kPs1HandX);
  if (choosing) hand_line = hl_line;
  if (glyph_cursor_ >= 0 && static_cast<size_t>(glyph_cursor_) < page->glyphs.size()) {
    const LayoutGlyph& glyph = page->glyphs[static_cast<size_t>(glyph_cursor_)];
    hand_line = line_of(glyph);
    hand_x += glyph.x / kPs1Unit;
  }
  if (hand_line >= 0) cursor(phase, hand_x, static_cast<float>(top + hand_line * kPs1LineHeight - kPs1HandRise));
}

// ---------------------------------------------------------------------------------------------- DialogueDemo
struct DialogueDemo::Impl {
  render::GpuContext* ctx = nullptr;
  const vfs::Vfs* vfs = nullptr;
  render::SpriteBatch* sprites = nullptr;
  render::TextBatch text;
  DialogueBox box;
  int last_speaker = 0;
  // Message fonts: non-JP gn_70 / gn_italic_70, JP kt_70, drawn at scale 0.5;
  // HD = large_ files, original art = small_ files (ui/ps1_font.h).
  font::FontSet fonts;
  import::Lang lang = import::Lang::En;
  ArtMode mode = ArtMode::Hd;
  bool ready = false;
  std::string status;
  // The room's PS1 message block (the guest line numbering of the E1 choice rows, DialogueBox::guest_choice_lines).
  int guest_room = -1;
  Bytes guest_bytes;
  std::optional<import::DialogueBlock> guest_block;
  import::JpGlyphs guest_glyphs;
  // Plain text of the open message (Text tokens, newlines as spaces).
  std::string plain;
  // Cleaned per-page text and speaker id (-1 none) of the open room message for debug logging.
  std::vector<import::DialoguePage> pages;
  bool status_on = true;
  bool classic() const { return mode == ArtMode::Original; }
  // Message faces (0x43A060 glyph loop): JP kt_70, else gn_70 with gn_italic_70 for italic glyphs.
  render::FaceId msg_face() {
    const bool jp = lang == import::Lang::Jp;
    render::FaceId face = fonts.face(jp ? font::kKtMsg : font::kGn, classic());
    if (face == render::kNoFace) face = fonts.face(font::kGn, classic());
    if (face == render::kNoFace) face = fonts.face(font::kGn, false);
    return face;
  }
  render::FaceId italic_face() { return lang == import::Lang::Jp ? render::kNoFace : fonts.face(font::kGnItalic, classic()); }
};

DialogueDemo::DialogueDemo() : impl_(std::make_unique<Impl>()) {}
DialogueDemo::~DialogueDemo() { shutdown(); }

bool DialogueDemo::init(render::GpuContext& ctx, const vfs::Vfs& vfs, render::SpriteBatch& sprites, import::Lang lang) {
  Impl& impl = *impl_;
  impl.ctx = &ctx;
  impl.vfs = &vfs;
  impl.sprites = &sprites;
  impl.lang = lang;
  tables_.init(&vfs);
  if (!impl.text.init(ctx, sprites)) return false;
  if (!impl.box.init(ctx, vfs, sprites, impl.text)) return false;

  impl.fonts.init(vfs, impl.text);
  impl.ready = impl.fonts.face(font::kGn, false) != render::kNoFace;
  if (!impl.ready) log::error("dialogue: no usable font (font/large_font_gn_70.spritefont)");
  return impl.ready;
}

void DialogueDemo::shutdown() {
  Impl& impl = *impl_;
  impl.box.destroy();
  impl.text.destroy();
  impl.ctx = nullptr;
}

void DialogueDemo::set_mode(ArtMode mode) {
  impl_->mode = mode;
  impl_->box.set_mode(mode);
  show(room_, msg_);
}

void DialogueDemo::set_art_mode(ArtMode mode) {
  Impl& impl = *impl_;
  impl.mode = mode;
  impl.fonts.set_classic(impl.classic());
  // Skin + portrait.
  impl.box.set_mode(mode);
  impl.box.swap_faces(impl.msg_face(), impl.italic_face());
}

void DialogueDemo::set_language(import::Lang lang) {
  impl_->lang = lang;
  show(room_, msg_);
}

void DialogueDemo::show(std::string_view room_name, int msg_index) {
  int id = import::room_id_from_name(room_name);
  if (id < 0) {
    log::warn("dialogue: unknown room '{}'", std::string(room_name));
    return;
  }
  show(id, msg_index);
}

void DialogueDemo::show_text(const import::Message& flat) {
  Impl& impl = *impl_;
  if (!impl.ready) return;
  room_ = -1;
  msg_ = 0;
  voice_page_ = -1;
  dialogue_page_ = -1;
  log_pending_ = false;
  impl.plain.clear();
  impl.pages.clear();
  for (const import::Token& token : flat.tokens)
    if (token.kind == import::TokKind::Text) impl.plain += import::u32_to_utf8(token.text);
    else if (token.kind == import::TokKind::Newline) impl.plain += ' ';
  const bool jp = impl.lang == import::Lang::Jp;
  impl.box.set_mode(impl.mode);
  impl.box.set_symbol_face(jp ? render::kNoFace : impl.fonts.face(font::kKtMsg, impl.classic()));
  impl.box.open(flat, impl.msg_face(), 0.5f, !jp, jp ? 0.0f : kUnwrapped, impl.italic_face());
}

void DialogueDemo::set_glyph_cursor(int glyph) { impl_->box.set_glyph_cursor(glyph); }

void DialogueDemo::show(int room_id, int msg_index, int speaker, int line_speaker) {
  Impl& impl = *impl_;
  if (!impl.ready) return;
  room_ = room_id;
  msg_ = std::max(0, msg_index);
  show_speaker_ = speaker;
  voice_page_ = -1;
  dialogue_page_ = -1;
  impl.pages.clear();
  const import::Lang lang = impl.lang;

  // Text = lang.dat in every language and art mode (RDE never draws the PS1 glyph stream; it only parses it for timing).
  const char* room_name = import::room_name_for_id(room_);
  const int text_speaker = line_speaker >= 0 ? line_speaker : speaker;
  import::SpeakerSource speakers;
  speakers.party_char = party_char;
  if (script_var) speakers.script_char = [this] { return script_var(0x1A); };
  import::Message msg = tables_.field_message(room_, msg_, lang, text_speaker, &speakers);
  {
    import::LookupInfo li;
    if (!tables_.lookup_field(room_, msg_, lang, text_speaker, &li, &speakers)) li.speaker = text_speaker;
    impl.last_speaker = li.speaker;
  }
  import::TextContext tctx = tables_.make_context(lang);
  // The USA discs' text rules (case, name suffixes, Zoah's capitals) apply to their own text only.
  tctx.usa_rules = tables_.from_disc() && lang != import::Lang::Jp;
  tctx.speaker = impl.last_speaker;
  tctx.face = impl.box.portrait();
  if (party_name) {
    auto base = tctx.party_name;
    tctx.party_name = [this, base](int slot) {
      std::u32string name = party_name(slot);
      return name.empty() && base ? base(slot) : name;
    };
  }
  if (speaker_name) {
    auto base = tctx.speaker_name;
    tctx.speaker_name = [this, base](int sp) {
      std::u32string name = speaker_name(sp);
      return name.empty() && base ? base(sp) : name;
    };
  }
  if (script_var) {
    auto var = [this](int index) { return script_var(0x1A + 2 * index); };
    tctx.script_number = var;
    tctx.script_name = [this, var](int index) {
      const int id = var(index);
      return char_name ? char_name(id) : tables_.default_name(id, language());
    };
    tctx.script_item = [this, var](int index) {
      const int value = var(index);
      if (value >= data::kScriptItemBase || value > data::kScriptKeyItemBase + static_cast<int>(data::kGameKeyItems)) {
        const int base = value >= data::kScriptElementBase ? data::kScriptElementBase
                         : value >= data::kScriptItemBase  ? data::kScriptItemBase
                                                           : data::kScriptKeyItemBase;
        const std::optional<int> record = script_record ? script_record(value) : std::optional<int>(value - base);
        if (!record) return std::u32string();
        const int category = base == data::kScriptElementBase ? 0x170000 : base == data::kScriptItemBase ? 0 : 0x180000;
        return tables_.item_name(category | *record, language());
      }
      const int key = value > 0x400 ? (0x180000 | (value - 0x400)) : value > 0x200 ? (0x170000 | (value - 0x200)) : value;
      return tables_.item_name(key, language());
    };
  }
  import::Message flat = import::flatten(msg, tctx);
  // Played from the PS1 discs a button code is text: the name of the button the function is assigned to ("○ button", the
  // executable's table of the eight button names). The codes past the four functions keep their glyph.
  if (tables_.from_disc())
    for (import::Token& token : flat.tokens) {
      if (token.kind != import::TokKind::Button || token.arg < 0 || token.arg > 3) continue;
      const int source = platform::map_source(platform::active_map(), token.arg);
      if (const std::string* name = tables_.sysmes(0x1Bu << 16 | static_cast<u32>(source), lang); name && !name->empty()) {
        token.kind = import::TokKind::Text;
        token.text = import::utf8_to_u32(*name);
      }
    }
  impl.plain.clear();
  for (const import::Token& token : flat.tokens)
    if (token.kind == import::TokKind::Text) impl.plain += import::u32_to_utf8(token.text);
    else if (token.kind == import::TokKind::Newline || token.kind == import::TokKind::Page) impl.plain += ' ';
  const auto button_name = [this, lang](int arg) {
    const int source = platform::map_source(platform::active_map(), arg);
    const std::string* name = tables_.sysmes(0x1Bu << 16 | static_cast<u32>(source), lang);
    return name ? *name : std::string();
  };
  impl.pages = import::extract_dialogue_pages(msg, flat, tables_, lang, show_speaker_, impl.last_speaker, &speakers, button_name);
  log_pending_ = static_cast<bool>(on_logged);
  if (log_pending_) {
    log_entry_ = {};
    // The speaker the text names: a name placeholder in its leading tag run.
    for (const import::Token& token : msg.tokens) {
      using import::TokKind;
      if (token.kind == TokKind::Color || token.kind == TokKind::Italic || token.kind == TokKind::Speed || token.kind == TokKind::Case ||
          token.kind == TokKind::Delay || token.kind == TokKind::Accent)
        continue;
      if (token.kind == TokKind::Name || token.kind == TokKind::PartyName || token.kind == TokKind::PlayWork) {
        import::Message name;
        name.tokens.push_back(token);
        for (const import::Token& part : import::flatten(name, tctx).tokens)
          if (part.kind == TokKind::Text) log_entry_.speaker += import::u32_to_utf8(part.text);
      }
      break;
    }
    // The text as shown: its lines and pages one per line; a button glyph as the name of its button (sysmes 0x1B).
    for (const import::Token& token : flat.tokens) {
      if (token.kind == import::TokKind::Text) {
        log_entry_.text += import::u32_to_utf8(token.text);
      } else if (token.kind == import::TokKind::Newline || token.kind == import::TokKind::Page) {
        log_entry_.text += '\n';
      } else if (token.kind == import::TokKind::Button && token.arg >= 0 && token.arg <= 3) {
        const int source = platform::map_source(platform::active_map(), token.arg);
        if (const std::string* name = tables_.sysmes(0x1Bu << 16 | static_cast<u32>(source), lang)) log_entry_.text += *name;
      }
    }
    while (!log_entry_.text.empty() && (log_entry_.text.back() == '\n' || log_entry_.text.back() == ' ')) log_entry_.text.pop_back();
  }

  // Face (0x43A060 glyph loop): JP kt_70, else gn_70 with gn_italic_70 for italic glyphs; scale 0.5, no font-table offset.
  const bool jp = lang == import::Lang::Jp;
  const bool classic = impl.classic();
  const render::FaceId face = impl.msg_face();
  const render::FaceId italic = impl.italic_face();

  impl.box.set_mode(impl.mode);
  impl.box.set_symbol_face(render::kNoFace);
  if (script_var && script_set)
    impl.box.set_field_events([this] { return script_var(0x22); }, [this](int value) { script_set(0x22, value); });
  if (impl.guest_room != room_) {
    impl.guest_room = room_;
    impl.guest_block.reset();
    if (room_name)
      if (auto block_bytes = import::read_room_dialogue_block(*impl.vfs, room_name)) {
        impl.guest_bytes = std::move(*block_bytes);
        impl.guest_block = import::parse_dialogue_block(impl.guest_bytes);
      }
  }
  const bool has_guest = impl.guest_block && static_cast<size_t>(msg_) < impl.guest_block->records.size();
  const import::Message guest =
      has_guest ? import::parse_ps1(impl.guest_block->records[static_cast<size_t>(msg_)].bytes, impl.guest_glyphs) : import::Message{};
  impl.box.open(flat, face, 0.5f, !jp, wrap_limit(room_, msg_, lang, disc_line_chars(guest)), italic);
  if (script_var) impl.box.start_digits(script_var(kDigitEntryVar));
  if (has_guest) impl.box.set_guest_choice_lines(DialogueBox::guest_choice_lines(guest));

  impl.status = std::string(room_name ? room_name : "?") + " #" + std::to_string(msg_) + "  " + import::lang_code(lang) +
                (impl.mode == ArtMode::Hd ? "  HD" : "  ORIG") + "   [Enter] next  [PgUp/PgDn] msg  [F5] art  [F6] lang";
  impl.fonts.set_classic(classic);
  impl.fonts.prepare(font::kGn, import::utf8_to_u32(impl.status));
}

void DialogueDemo::update(float dt, TextPace pace) {
  impl_->box.update(dt, pace);
  if (script_set && impl_->box.digit_entry()) script_set(kDigitEntryVar, impl_->box.digit_value());
  dialogue_sync();
  voice_sync();
  log_sync();
}

void DialogueDemo::note_voice(std::string rel) {
  if (log_pending_ && !rel.empty()) log_entry_.voices.push_back(std::move(rel));
}

// A label window (world-map names, inscriptions) is not a message of the log.
void DialogueDemo::log_sync() {
  if (!log_pending_ || impl_->box.is_open()) return;
  log_pending_ = false;
  const DialogueBox& box = impl_->box;
  if (!on_logged || box.label() || log_entry_.text.empty()) return;
  log_entry_.face = box.shown_portrait();
  if (log_entry_.speaker.empty() && log_entry_.face >= 0 && log_entry_.face < 44)
    log_entry_.speaker = import::u32_to_utf8(char_name ? char_name(log_entry_.face) : tables_.default_name(log_entry_.face, impl_->lang));
  if (box.chosen() >= 0) log_entry_.choice = import::u32_to_utf8(box.chosen_text());
  on_logged(std::move(log_entry_));
  log_entry_ = {};
}

void DialogueDemo::dialogue_sync() {
  if (room_ < 0 || impl_->box.label()) return;
  if (impl_->box.is_open()) {
    const int pg = impl_->box.page_index();
    if (pg != dialogue_page_) {
      dialogue_page_ = pg;
      if (pg >= 0 && static_cast<size_t>(pg) < impl_->pages.size() && !impl_->pages[static_cast<size_t>(pg)].text.empty()) {
        const auto& page = impl_->pages[static_cast<size_t>(pg)];
        const int face = impl_->box.shown_portrait();
        const int sp = page.speaker >= 0 ? page.speaker : face == 0 ? 0 : face == 49 ? 49 : -1;
        log::debug("dialogue: {} (speaker {}, face {})", page.text, sp, face);
      }
    }
  } else {
    dialogue_page_ = -1;
  }
}

void DialogueDemo::voice_sync() {
  if (!on_page && !on_close) return;
  if (impl_->box.is_open()) {
    const int pg = impl_->box.page_index();
    if (pg != voice_page_) {
      voice_page_ = pg;
      if (on_page) on_page(room_, msg_, show_speaker_, impl_->last_speaker, pg);
    }
  } else if (voice_page_ >= 0) {
    voice_page_ = -1;
    if (on_close) on_close();
  }
}

void DialogueDemo::draw_frame(float left, float top, float right, float bottom, float alpha, float vw, float vh, const render::CanvasFit* fit) {
  if (impl_->ready) impl_->box.draw_frame(left, top, right, bottom, alpha, vw, vh, fit);
}

void DialogueDemo::draw(float vw, float vh, const render::CanvasFit* fit) {
  Impl& impl = *impl_;
  if (!impl.ready) return;
  impl.box.draw(vw, vh, fit);
  const render::CanvasFit cf = fit ? *fit : render::canvas_fit(vw, vh);
  const float zoom = cf.s;
  // Status line (top left), debug view only.
  if (impl.status_on)
    impl.fonts.draw(font::kGn, import::utf8_to_u32(impl.status), 16, 12 + cf.oy / zoom, font::message(1, 1, 1), 0.4f, font::kLeft, zoom);
}

}  // namespace oc::ui

namespace oc::ui {

bool DialogueDemo::is_open() const { return impl_->box.is_open(); }
void DialogueDemo::confirm() { impl_->box.confirm(); }
void DialogueDemo::move_choice(int delta) { impl_->box.move_choice(delta); }
void DialogueDemo::set_line_choice(int first, int last) { impl_->box.set_line_choice(first, last); }
int DialogueDemo::chosen() const { return impl_->box.chosen(); }
int DialogueDemo::picking_line() const { return impl_->box.picking_line(); }
int DialogueDemo::progress() const { return impl_->box.page_index() * 0x10000 + static_cast<int>(impl_->box.typewriter().visible()); }
bool DialogueDemo::page_typed() const { return impl_->box.typewriter().waiting_for_input(); }
bool DialogueDemo::digit_entry() const { return impl_->box.digit_entry(); }
bool DialogueDemo::auto_advance_due(float scale) const { return impl_->box.auto_advance_due(scale); }
void DialogueDemo::move_digit(int step, int shift) {
  impl_->box.move_digit(step, shift);
  if (script_set && impl_->box.digit_entry()) script_set(kDigitEntryVar, impl_->box.digit_value());
}
void DialogueDemo::set_portrait(int id, std::string name) { impl_->box.set_portrait(id, std::move(name)); }
void DialogueDemo::set_portrait_flags(bool on, bool left) { impl_->box.set_portrait_flags(on, left); }
void DialogueDemo::set_skin_byte(int config_byte) { impl_->box.set_skin_byte(config_byte); }
void DialogueDemo::set_key_caps(bool keyboard) { impl_->box.set_button_style(keyboard, static_cast<int>(impl_->lang)); }
int DialogueDemo::speaker() const { return impl_->last_speaker; }
const std::string& DialogueDemo::text() const { return impl_->plain; }
void DialogueDemo::set_portrait_set(const std::string& set) { impl_->box.set_portrait_set(set); }
void DialogueDemo::close() {
  impl_->box.close();
  dialogue_page_ = -1;
  voice_sync();
  log_sync();
}
void DialogueDemo::set_label(bool on) { impl_->box.set_label(on); }
void DialogueDemo::set_ps1_window(int x, int y, int width, int lines) { impl_->box.set_ps1_window(x, y, width, lines); }
void DialogueDemo::skip_grow() { impl_->box.skip_grow(); }
void DialogueDemo::show_at_once() { impl_->box.show_at_once(); }
float DialogueDemo::text_width() const { return impl_->box.text_width(); }
float DialogueDemo::text_height() const { return impl_->box.text_height(); }
void DialogueDemo::show_status(bool on) { impl_->status_on = on; }
import::Lang DialogueDemo::language() const { return impl_->lang; }

}  // namespace oc::ui
