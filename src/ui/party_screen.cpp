#include "ui/party_screen.h"
#include "render/camera.h"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <vector>

#include "core/element_icon.h"
#include "core/log.h"
#include "data/char_name.h"
#include "data/table_rows.h"
#include "game/party_editor.h"
#include "import/party_menu.h"
#include "import/tim.h"
#include "render/element_icon_draw.h"
#include "ui/localized_path.h"
#include "ui/lowres.h"
#include "ui/menu/game_state.h"
#include "ui/ps1_font.h"
#include "ui/title/nav.h"
#include "ui/window_frame.h"

namespace oc::ui {

namespace {

constexpr float kCanvasW = 1280.0f, kCanvasH = 960.0f;
// The 640-wide screen on the canvas: x * 2, y * 960 / 216.
constexpr float kSx = 2.0f, kSy = kCanvasH / 216.0f;

// Face names by portrait byte: hd/face/<set>/<name>.png.
const char* const kFaceNames[92] = {
    "00_seljyu", "01_kid",      "02_gill",     "03_ishit",   "04_srash",   "05_jakotu",  "06_ridel",    "07_karsh",    "08_zoa",
    "09_mal",    "10_col",      "11_luchi",    "12_poshul",  "13_raz",     "14_zappa",   "15_orcha",    "16_radius",   "17_cap",
    "18_oba",    "19_glen",     "20_rena",     "21_miki",    "22_harler",  "23_janes",   "24_ryu",      "25_star",     "26_spriggan",
    "27_lucky",  "28_kabuo",    "29_rablue",   "30_jilbelt", "31_skarl",   "32_kinoko",  "33_ningyo",   "34_mell",     "35_rea",
    "36_banklif", "37_sunef",   "38_miko",     "39_doc",     "40_gyadaran", "41_yusha",  "42_olha",     "43_C13base",  "44_C13a",
    "45_C13b",   "46_C13aa",    "47_C13ab",    "48_C13bb",   "49_yama",    "50_glen",    "51_yama",     "52_chi_kid",  "53_renkin",
    "54_dowa2",  "55_dario",    "56_dark",     "57_seljyu2", "58_green",   "59_white",   "60_black",    "61_blue",     "62_red",
    "63_yellow", "64_yama2",    "65_chrono",   "66_c_dario", "67_c_glen",  "68_c_karsh", "69_waduki",   "70_migel",    "71_garai",
    "72_marji",  "73_fio",      "74_raz_ane",  "75_l_bros",  "76_l_friend", "77_maburle", "78_galdorb", "79_wife",     "80_ban_rich",
    "81_ban_bin", "82_jigoku",  "kao00",       "kao00",      "kao00",      "kao00",      "kao00",       "kao00",       "kao00",
    "l_zappa",   "kid_2"};

// The PS1 colour word of an entry (0x00BBGGRR, 0x80 = 1.0) as a canvas colour.
u32 c80(u32 colour, u8 a = 255) {
  auto channel = [&](int shift) { return static_cast<u8>(std::min(255u, ((colour >> shift) & 0xFF) * 255u / 0x80)); };
  return render::pack_rgba(channel(0), channel(8), channel(16), a);
}
// Saturating per-channel subtract (the commit fade).
u32 sub(u32 colour, int amount) {
  auto channel = [&](int shift) { return static_cast<u32>(std::max(0, static_cast<int>((colour >> shift) & 0xFF) - amount)) << shift; };
  return channel(0) | channel(8) | channel(16);
}

// Party swap's reserve (OpenCross): the Current Party window becomes a panel of two rows in the space of the help text. Its top
// (backdrop rows kPartyTop..kPartyTopEnd, outer line at 153, label gap up to x kPartyGapEnd) is raised by kPanelShift, its side lines run
// to kPanelBottom, and its top drawn upside down there is the bottom edge, whose label gap holds "Reserve" (kReserveLabelDrop below
// Current Party's label position, as far as the flipped outer line). The party row moves up with the top; the reserve row is at kReserveY.
constexpr float kStatusBottom = 110, kPartyTop = 150, kPartyTopEnd = 163, kPartyBottom = 200, kPartyGapEnd = 203;
constexpr float kPanelShift = -37, kReserveY = 164, kPanelBottom = 197, kReserveLabelDrop = 51;
const char32_t* const kReserveLabel[6] = {U"Reserve", U"Réserve", U"Riserva", U"Reserve", U"Reserva", U"控え"};

struct Rec {
  int hp = 0, max_hp = 0;
  // The six stats in the screen's order.
  std::array<int, 6> st{};
  int innate = 0, portrait = 0, body = 0;
  // A character mods add in its own body: its name, for its own face (hd/face/<set>/<name>.png); else empty.
  std::string own_face;
};

// A PS1 quad maps `texels` over `pixels` and gives a pixel the texel nearest the texture coordinate at its left (top) edge; the target is
// sampled at pixel centres, so the texture coordinates move by this many texels (and a hair, so a tie rounds up as on the PS1).
float ps1_texel_bias(float texels, float pixels) { return 0.5f - 0.5f * texels / pixels + 1.0f / 1024.0f; }

// The numbers' points: HP, max HP, then the six stats.
constexpr int kPos[8][2] = {{0x72, 0x2E}, {0xBA, 0x2E}, {0x82, 0x39}, {0xE6, 0x39}, {0x82, 0x45}, {0xE6, 0x45}, {0x82, 0x51}, {0xE6, 0x51}};

}  // namespace

struct PartyScreen::Impl {
  render::GpuContext* ctx = nullptr;
  const vfs::Vfs* vfs = nullptr;
  render::SpriteBatch* sprites = nullptr;
  render::TextBatch* text = nullptr;
  render::Sampler linear, nearest;
  render::Texture white_tex;
  render::TexRef white = {};
  import::Lang lang = import::Lang::En;
  import::LangTables lt;
  bool hd = true;
  std::string portrait_set = "2021";
  const std::map<int, std::u32string>* custom = nullptr;
  // Font slots: 0 kb_70, 4 bn_70, 9 ik_70 (large_ / small_ by art mode).
  font::FontSet fonts;
  // Classic art + [Video] Ps1ResUi.
  LowRes lowres;

  struct Tex {
    render::Texture tex;
    render::TexRef set = {};
    float w = 0, h = 0;
  };
  // By path (HD pngs and decoded PS1 TIMs).
  std::map<std::string, std::unique_ptr<Tex>> texs;

  // Disc tables read from the menu overlay: label sprite positions (the first three entries) and element colours.
  struct Sprt {
    int x = 0, y = 0;
  };
  std::array<Sprt, 3> spr{};
  std::array<u8, 24> elem_rgb{};
  // Played from the PS1 discs (no hd archive): the screen draws the PS1's own art (draw_disc_*).
  bool disc = false;
  std::optional<import::PartyMenuLayout> layout;

  // State
  Kind kind = Kind::Party;
  game::PartyEditor ed;
  game::ReliefEditor rel;
  NavPoller nav;
  std::vector<Rec> recs;
  enum class Phase { Idle, Run, Close, Finished } phase = Phase::Idle;
  // frame: frames since open (fade-in: k = 0xE0 - 0x20 (frame - 1) for frames 1..7);
  // close_frame: frames of the closing loop.
  int frame = 0;
  int close_frame = 0;
  float acc = 0;
  bool finished_flag = false;
  std::array<int, 3> out{-1, -1, -1};
  int relief_out = -1;
  // Party swap's reserve slots (0 = none) and the slots to write back.
  int reserve_size = 0;
  std::vector<int> reserve_out;

  const game::PartyGrid& grid() const { return kind == Kind::Relief ? static_cast<const game::PartyGrid&>(rel) : ed; }
  bool reserve_shown() const { return kind == Kind::Party && !ed.reserve().empty(); }
  // " reserve a b c" (-1 = empty) when the screen has a reserve.
  std::string reserve_text() const {
    std::string listed;
    if (!ed.reserve().empty()) {
      listed = " reserve";
      for (int id : ed.reserve()) listed += " " + std::to_string(id);
    }
    return listed;
  }

  // ---------------------------------------------------------------- resources
  Tex* store(const std::string& key, u32 w, u32 h, const void* rgba, bool lin) {
    auto created = std::make_unique<Tex>();
    if (!rgba || !created->tex.create(*ctx, w, h, render::TextureFormat::Rgba8, rgba)) {
      log::warn("party screen: {} unavailable", key);
      texs[key] = nullptr;
      return nullptr;
    }
    created->set = render::TexRef(created->tex, lin ? linear : nearest);
    created->w = static_cast<float>(w), created->h = static_cast<float>(h);
    Tex* result = created.get();
    texs[key] = std::move(created);
    return result;
  }
  Tex* png(const std::string& member) {
    // The cache key makes a mod switch load the file again.
    const std::string key = vfs->cache_key(member);
    if (auto it = texs.find(key); it != texs.end()) return it->second.get();
    render::DecodedImage img;
    if (auto raw = vfs->read(member); raw && render::decode_image(*raw, img)) return store(key, img.width, img.height, img.rgba.data(), true);
    return store(key, 0, 0, nullptr, true);
  }
  // A PS1 TIM from the disc (never the cdrom2 overrides), nearest sampled.
  Tex* tim(const std::string& member) {
    if (auto it = texs.find(member); it != texs.end()) return it->second.get();
    if (auto raw = vfs->read_disc(member))
      if (auto parsed = import::parse_tim(ByteSpan(raw->data(), raw->size())))
        if (auto dec = import::decode_tim(*parsed)) {
          const import::Image rgba = import::to_rgba(*dec);
          return store(member, rgba.width, rgba.height, rgba.pixels.data(), false);
        }
    return store(member, 0, 0, nullptr, false);
  }
  // Face folder: "1999" in original art; in HD the [Game] Portraits choice.
  std::string face_set() const { return hd ? portrait_set : std::string("1999"); }
  // Portrait of a character by its portrait byte (0x0E -> 0x5A).
  Tex* face(int character) {
    if (character < 0 || static_cast<size_t>(character) >= recs.size()) return nullptr;
    if (const std::string& own = recs[static_cast<size_t>(character)].own_face; !own.empty()) {
      const std::string path = "hd/face/" + face_set() + "/" + own + ".png";
      if (Tex* own_tex = vfs->added(path) ? png(path) : nullptr; own_tex && own_tex->set) return own_tex;
    }
    int pb = recs[static_cast<size_t>(character)].portrait;
    if (pb < 0 || pb >= 92) return nullptr;
    if (pb == 0x0E) pb = 0x5A;
    // Classic art + [Video] Ps1ResUi: the PS1 face TIM of the same picture (cdrom/face/<stem>.tim,
    // 64 x 64, from cdrom.dat; hd/face/1999/NN_<stem>.png is its 4x redraw). The disc has one such TIM for every
    // portrait byte 0..91 (0x0E -> 0x5A l_zappa).
    if ((!hd && ps1_menus()) || disc) {
      const std::string nm = kFaceNames[pb];
      const std::string stem = nm.size() > 3 && nm[2] == '_' ? nm.substr(3) : nm;
      if (Tex* disc_face = tim("cdrom/face/" + stem + ".tim"); disc_face && disc_face->set) return disc_face;
    }
    return png("hd/face/" + face_set() + "/" + kFaceNames[pb] + ".png");
  }

  void load_tables() {
    if (auto prg = vfs->read_disc("cdrom/prog/memmenu.prg")) layout = import::find_party_menu_layout(ByteSpan(prg->data(), prg->size()));
    if (!layout) {
      log::warn("party screen: memmenu.prg tables not found");
      return;
    }
    for (size_t i = 0; i < spr.size(); ++i) spr[i] = {layout->labels[i].x, layout->labels[i].y};
    for (size_t i = 0; i < layout->element_rgb.size(); ++i)
      for (size_t k = 0; k < 3; ++k) elem_rgb[i * 3 + k] = layout->element_rgb[i][k];
  }

  // ---------------------------------------------------------------- text
  bool jp() const { return lang == import::Lang::Jp; }
  // The "def" font slot of the lists.
  int def_slot() const { return jp() ? font::kKb : font::kBn; }
  std::u32string to_u32(const std::string& utf8) const { return import::utf8_to_u32(utf8); }
  std::u32string mm(int key) {
    if (const import::TextTable* table = lt.table("memmenu"))
      if (const std::string* found = table->get(static_cast<u64>(key), lang); found) return to_u32(*found);
    return {};
  }
  // cmnmes translation: the JP key's translation; `found` = false keeps the JP text (drawn in the JP font).
  std::u32string cm(const std::string& key, bool* found) {
    if (const import::TextTable* table = lt.table("cmnmes"))
      if (const std::string* translated = table->get(key, lang); translated && !translated->empty()) {
        *found = true;
        return to_u32(*translated);
      }
    *found = false;
    return to_u32(key);
  }
  std::u32string name(int character) {
    if (character < 0 || static_cast<size_t>(character) >= recs.size()) return {};
    return data::character_name(character, recs[static_cast<size_t>(character)].body, data::NameContext::Menu, false, {custom, &lt, lang});
  }

  // One text entry: canvas X = x * 2 + offX * scale, Y = y * 960/216 + offY * scale, scale = slot scale * mul.
  // Normal = c16 (x) colour, outline = colour * kB / 31; H4 (`shadow`) draws the drop shadow in the outline colour, H3 none.
  float zoom = 1, ox = 0, oy = 0;
  // Widescreen: the backdrop and fades cover PS1 x edge_x0 .. edge_x0 + edge_w (the window's widened frame). While `grouped`, everything
  // left of the gap between the windows (status, current party) moves `spread` PS1 px left and the rest (member grid) as far right;
  // [Video] WideHud.
  static constexpr float kGroupSplit = 300.0f;
  float canvas_cols = 0, layout_cols = 0, edge_x0 = 0, edge_w = 640, spread = 0;
  bool grouped = false;
  float group_dx(float x) const { return !grouped ? 0.0f : x < kGroupSplit ? -spread : spread; }
  // draw() runs the screen twice: a preparing pass (loads every texture, prepares every glyph: neither may happen between the sprite
  // batch's begin / end) and the drawing pass.
  bool prep = false;
  void draw_text(int slot, float mul, float x, float y, const std::u32string& str, u32 col, u16 c16, int kB, bool shadow, float dy_canvas = 0) {
    if (str.empty()) return;
    if (prep) return fonts.prepare(slot, str);
    const render::FaceId face_id = fonts.face(slot);
    if (face_id == render::kNoFace) return;
    const font::SlotInfo& si = font::slot(slot);
    const float scale = si.scale * mul;
    const float canvas_x = (x + group_dx(x)) * kSx + si.off_x * scale, canvas_y = y * kSy + si.off_y * scale + dy_canvas;
    const font::Ink ink = shadow ? font::h4(col, c16, kB) : font::h3(col, c16, kB);
    render::TextStyle st;
    st.backdrop = true;
    st.backdrop_color = ink.outline;
    st.shadow = ink.shadow;
    text->draw(face_id, str, ox + canvas_x * zoom, oy + canvas_y * zoom, ink.normal, scale * zoom, st);
  }

  // ---------------------------------------------------------------- sprites
  // A quad in PS1 px of the 640-wide screen; `clip` (PS1 px, x0 y0 x1 y1) cuts it and its texture coordinates (the PS1
  // draw area). u0..v1 normalised.
  struct Clip {
    float x0 = -1e9f, y0 = -1e9f, x1 = 1e9f, y1 = 1e9f;
  };
  void draw_quad(render::TexRef set, float x, float y, float w, float h, float u0, float v0, float u1, float v1, u32 colour, const Clip& cl = {},
                 float ys = kSy, float yoff = 0) {
    if (prep || !set || w <= 0 || h <= 0) return;
    float left = std::max(x, cl.x0), top = std::max(y, cl.y0), right = std::min(x + w, cl.x1), bottom = std::min(y + h, cl.y1);
    if (left >= right || top >= bottom) return;
    if (grouped && left < kGroupSplit && right > kGroupSplit) {
      Clip half = cl;
      half.x1 = kGroupSplit;
      draw_quad(set, x, y, w, h, u0, v0, u1, v1, colour, half, ys, yoff);
      half = cl;
      half.x0 = kGroupSplit;
      draw_quad(set, x, y, w, h, u0, v0, u1, v1, colour, half, ys, yoff);
      return;
    }
    const float dx = group_dx(left);
    const float a0 = u0 + (u1 - u0) * (left - x) / w, a1 = u0 + (u1 - u0) * (right - x) / w;
    const float b0 = v0 + (v1 - v0) * (top - y) / h, b1 = v0 + (v1 - v0) * (bottom - y) / h;
    sprites->draw(set, ox + (left + dx) * kSx * zoom, oy + (y * kSy + yoff + (top - y) * kSy) * zoom, (right - left) * kSx * zoom,
                  (bottom - top) * ys * zoom, a0, b0, a1, b1, colour);
  }
  // Portrait 64 x 32 PS1 px, drawn 4.0 canvas px per PS1 row and 7 px lower for portrait bytes 0..0x31. From the discs: the 64 x 64 face
  // TIM squeezed into 64 x 32, texels 0..63 of each axis.
  void portrait(int character, float x, float y, u32 col, const Clip& cl = {}) {
    Tex* face_tex = face(character);
    if (!face_tex) return;
    if (disc) {
      const float su = ps1_texel_bias(63, 64), sv = ps1_texel_bias(63, 32);
      return draw_quad(face_tex->set, x, y, 64, 32, su / 64.0f, sv / 64.0f, (63.0f + su) / 64.0f, (63.0f + sv) / 64.0f, col, cl);
    }
    const int pb = recs[static_cast<size_t>(character)].portrait == 0x0E ? 0x5A : recs[static_cast<size_t>(character)].portrait;
    if (pb < 0x32) draw_quad(face_tex->set, x, y, 64, 32, 0, 0, 1, 1, col, cl, 4.0f, 7.0f);
    else draw_quad(face_tex->set, x, y, 64, 32, 0, 0, 1, 1, col, cl);
  }

  // ---------------------------------------------------------------- the PS1 art (played from the discs)
  // A window of the menus' skin map/window/w17.tim about (cx, cy), w x h sheet texels, two pixels per texel across.
  void disc_window(float cx, float cy, int w, int h, u32 colour) {
    Tex* skin = tim("cdrom/map/window/w17.tim");
    if (!skin) return;
    for (const WinQuad& quad : build_skin_rect(cx, cy, w, h, 2.0f))
      draw_quad(skin->set, quad.x, quad.y, quad.w, quad.h, quad.u0, quad.v0, quad.u0 + quad.du, quad.v0 + quad.dv, colour);
  }
  // One rectangle of map/etc/fmenu.tim, one texel per pixel.
  void disc_cell(float x, float y, float w, float h, float u, float v, u32 colour) {
    Tex* sheet = tim("cdrom/map/etc/fmenu.tim");
    if (!sheet || sheet->w <= 0 || sheet->h <= 0) return;
    draw_quad(sheet->set, x, y, w, h, u / sheet->w, v / sheet->h, (u + w) / sheet->w, (v + h) / sheet->h, colour);
  }
  void disc_label(const import::PartyMenuSprite& label, float dy, u32 colour) {
    disc_cell(static_cast<float>(label.x), static_cast<float>(label.y) + dy, static_cast<float>(label.w), static_cast<float>(label.h),
              static_cast<float>(label.u), static_cast<float>(label.v), colour);
  }
  // A number as the PS1 lays it: six decimal places with the leading zeros blank (the units always shown); HP fields draw the last three
  // in the large digits (16 x 12 cells at v 0x94, 16 px apart), the stats the last two in the small ones (14 x 12 at v 0xA2).
  void disc_number(int value, bool large, int x, int y, u32 colour) {
    std::array<int, 6> places{};
    for (int i = 5, rest = std::max(0, value); i >= 0; --i, rest /= 10) places[static_cast<size_t>(i)] = rest % 10;
    for (size_t i = 0; i < 5 && places[i] == 0; ++i) places[i] = -1;
    const int cell = large ? 16 : 14, first = large ? 3 : 4;
    for (int i = first; i < 6; ++i)
      if (const int digit = places[static_cast<size_t>(i)]; digit >= 0)
        disc_cell(static_cast<float>(x + (i - first) * cell), static_cast<float>(y), static_cast<float>(cell), 12, static_cast<float>(digit * cell),
                  static_cast<float>(large ? 0x94 : 0xA2), colour);
  }
  // A flat line rectangle in an untextured PS1 colour (0xFF = full).
  void disc_line(float x, float y, float w, float h, u32 colour) {
    draw_quad(white, x, y, w, h, 0, 0, 1, 1, render::pack_rgba(static_cast<u8>(colour), static_cast<u8>(colour >> 8), static_cast<u8>(colour >> 16)));
  }
  // The cursor around a 64 x 32 cell at (x, y): white lines on the top and left, grey 0x40 lines on the right and bottom over the corners.
  void disc_cursor(float x, float y, int fade, const Clip& cl) {
    const float left = x - 3, top = y - 2, right = x + 0x41, bottom = y + 0x20;
    auto line = [&](float x0, float y0, float x1, float y1, u32 colour) {
      const float l = std::max(x0, cl.x0), t = std::max(y0, cl.y0), r = std::min(x1 + 1, cl.x1), b = std::min(y1 + 1, cl.y1);
      if (l < r && t < b) disc_line(l, t, r - l, b - t, sub(colour, fade));
    };
    line(left, top, right, top, 0xFFFFFF);
    line(left, top, left, bottom, 0xFFFFFF);
    line(right, top, right, bottom, 0x404040);
    line(left, bottom, right, bottom, 0x404040);
  }
  // The name as the overlay writes it into video memory: the field font's glyphs in 12-texel cells, white ink, 11 rows, one blank
  // texel after the last cell (at least six cells).
  Tex* name_strip(const std::u32string& str, const import::Ps1Font& font) {
    std::string key = "ps1 name";
    for (char32_t ch : str) key += ' ' + std::to_string(static_cast<u32>(ch));
    if (auto it = texs.find(key); it != texs.end()) return it->second.get();
    constexpr int kCell = 12, kRows = 11;
    const int width = static_cast<int>(std::max<size_t>(str.size(), 6)) * kCell + 1;
    std::vector<u8> rgba(static_cast<size_t>(width * kRows * 4), 0);
    for (size_t i = 0; i < str.size(); ++i)
      if (const u16* rows = font.rows(font.index_for(str[i])))
        for (int y = 0; y < kRows; ++y)
          for (int x = 0; x < kCell; ++x)
            if (rows[y] & (0x8000u >> x)) std::fill_n(&rgba[static_cast<size_t>((y * width + static_cast<int>(i) * kCell + x) * 4)], 4, u8{255});
    return store(key, static_cast<u32>(width), kRows, rgba.data(), false);
  }
  // `pixels` columns from (x, y) showing the strip from `u` on, each texel two pixels wide: the first texel shows one pixel
  // (ps1_texel_bias).
  void stretched(const Tex& strip, float x, float y, float u, float pixels, u32 colour) {
    const float bias = ps1_texel_bias(1, 2);
    draw_quad(strip.set, x, y, pixels, strip.h, (u + bias) / strip.w, 0, (u + bias + pixels / 2) / strip.w, 1, colour);
  }
  // The shown member's name in the field font, each glyph texel two pixels wide: the overlay's three name quads, the last one first
  // (a darker copy further right, then two copies one pixel apart). The JP overlay draws six 12-texel cells as one quad of 144 pixels; the
  // USA one draws every glyph's cell as its own quad of 23 pixels (no column of the next cell shows), one texel further than the font's
  // advance from the previous.
  void disc_name(int character, int fade) {
    if (!layout) return;
    const std::u32string header = name(character);
    if (header.empty()) return;
    const int slot = def_slot();
    const render::FaceId face_id = fonts.face(slot);
    const import::Ps1Font* font = face_id == render::kNoFace ? nullptr : text->ps1_font(face_id);
    Tex* strip = font ? name_strip(header, *font) : nullptr;
    if (!strip) return;
    for (size_t copy = layout->name.size(); copy-- > 0;) {
      const import::PartyMenuSprite& quad = layout->name[copy];
      const u32 colour = c80(sub(quad.colour, fade));
      if (jp()) {
        stretched(*strip, static_cast<float>(quad.x), static_cast<float>(quad.y), 0, static_cast<float>(quad.w), colour);
        continue;
      }
      float pen = static_cast<float>(quad.x);
      for (size_t i = 0; i < header.size(); ++i) {
        stretched(*strip, pen, static_cast<float>(quad.y), static_cast<float>(i * 12), static_cast<float>(quad.w - 1), colour);
        const int glyph = font->index_for(header[i]);
        pen += 2.0f * static_cast<float>((glyph < 0 ? 0 : font->advance(glyph)) + 1);
      }
    }
  }
  void draw_disc_text(bool relief, bool grid_mode, bool reserve_on, int fade);

  void draw_screen();
};

PartyScreen::PartyScreen() : impl_(std::make_unique<Impl>()) {}
PartyScreen::~PartyScreen() { shutdown(); }

bool PartyScreen::init(render::GpuContext& ctx, const vfs::Vfs& vfs, render::SpriteBatch& sprites, render::TextBatch& text, import::Lang lang) {
  Impl& impl = *impl_;
  impl.ctx = &ctx, impl.vfs = &vfs, impl.sprites = &sprites, impl.text = &text, impl.lang = lang;
  impl.lt.init(&vfs);
  if (!impl.linear.create(ctx, true) || !impl.nearest.create(ctx, false)) return false;
  const u8 px[4] = {255, 255, 255, 255};
  if (!impl.white_tex.create(ctx, 1, 1, render::TextureFormat::Rgba8, px)) return false;
  impl.white = render::TexRef(impl.white_tex, impl.nearest);
  impl.fonts.init(vfs, text);
  impl.fonts.set_classic(!impl.hd);
  impl.disc = !vfs.has_archive("hd");
  impl.load_tables();
  return impl.fonts.face(font::kBn, false) != render::kNoFace;
}

void PartyScreen::shutdown() {
  Impl& impl = *impl_;
  if (!impl.ctx) return;
  impl.texs.clear();
  impl.lowres.shutdown();
  impl.white = {};
  impl.white_tex.destroy();
  impl.linear.destroy();
  impl.nearest.destroy();
  impl.ctx = nullptr;
}

void PartyScreen::set_hd(bool hd) {
  impl_->hd = hd;
  impl_->fonts.set_classic(!hd);
}
void PartyScreen::set_portrait_set(const std::string& set) { impl_->portrait_set = set == "1999" ? "1999" : "2021"; }
void PartyScreen::set_custom_names(const std::map<int, std::u32string>* names) { impl_->custom = names; }

namespace {
// The grid = recruited and not excluded characters, ascending ids.
std::vector<int> grid_of(const save::SaveSlot& sl) {
  std::vector<int> grid;
  for (const int character : sl.character_ids())
    if (sl.recruited(character) && !sl.char_flag(character, save::kCharExcluded)) grid.push_back(character);
  return grid;
}
}  // namespace

void PartyScreen::open(const GameState& gs, std::span<const int> held) {
  Impl& impl = *impl_;
  const save::SaveSlot& sl = gs.slot;
  const std::vector<int> grid = grid_of(sl);
  const std::array<int, 3> party = sl.party();
  std::vector<int> locked;
  for (const int character : sl.character_ids())
    if (sl.char_flag(character, save::kCharLocked) || std::find(held.begin(), held.end(), character) != held.end()) locked.push_back(character);
  impl.kind = Kind::Party;
  impl.ed.begin(grid, party, locked, impl.reserve_size > 0 ? gs.reserve(impl.reserve_size) : std::vector<int>{});
  impl.reserve_out = impl.ed.reserve();
  impl.recs.assign(sl.chars.size(), {});
  for (const int character : sl.character_ids()) {
    const save::SaveChar& ch = sl.chars[static_cast<size_t>(character)];
    Rec& rec = impl.recs[static_cast<size_t>(character)];
    rec.hp = ch.cur_hp, rec.max_hp = ch.max_hp;
    rec.st = {ch.atk, ch.hit, ch.def, ch.evd, ch.mag, ch.mdef};
    rec.innate = gs.innate(character);
    rec.portrait = ch.model_id;
    rec.body = data::character_body(ch.model_id, [&](int var) { return sl.var(var); });
    if (gs.own_body(character))
      rec.own_face = data::table_rows().name_of("char", static_cast<size_t>(character));
  }
  impl.phase = Impl::Phase::Run;
  impl.frame = 0, impl.close_frame = 0, impl.acc = 0;
  impl.finished_flag = false;
  impl.nav = NavPoller{};
  std::string ids;
  for (int character : grid) ids += std::to_string(character) + " ";
  log::info("party screen: opened, party {} {} {}, grid {}, lock {:08X} {:08X}, excluded {:08X} {:08X}", party[0], party[1], party[2], ids,
            sl.unk_e1b8[0], sl.unk_e1b8[1], sl.unk_e1b8[2], sl.unk_e1b8[3]);
}

void PartyScreen::open_relief(const GameState& gs) {
  // Records, fades, the grid.
  open(gs);
  Impl& impl = *impl_;
  const save::SaveSlot& sl = gs.slot;
  int relief_member = sl.relief();
  // A relief member that is no longer recruited -> none.
  if (!sl.recruited(relief_member)) relief_member = -1;
  impl.kind = Kind::Relief;
  impl.rel.begin(grid_of(sl), relief_member);
  impl.relief_out = relief_member;
  log::info("party screen: relief screen opened, relief member {}", relief_member);
}

void PartyScreen::set_wide_columns(float canvas_columns, float layout_columns) {
  impl_->canvas_cols = std::max(0.0f, canvas_columns);
  impl_->layout_cols = std::clamp(layout_columns, 0.0f, impl_->canvas_cols);
}
bool PartyScreen::active() const { return impl_->phase != Impl::Phase::Idle; }
PartyScreen::Kind PartyScreen::kind() const { return impl_->kind; }

int PartyScreen::update(const platform::Input& in, float dt) {
  Impl& impl = *impl_;
  if (impl.phase == Impl::Phase::Idle || impl.phase == Impl::Phase::Finished) return 0;
  const Nav nav = impl.nav.poll(in, dt);
  impl.acc += dt * 60.0f;
  int frames = static_cast<int>(impl.acc);
  impl.acc -= static_cast<float>(frames);
  int sfx = 0;
  if (impl.phase == Impl::Phase::Run) {
    const bool relief = impl.kind == Kind::Relief;
    for (int i = 0; i < frames; ++i) {
      ++impl.frame;
      if (relief) impl.rel.tick();
      else impl.ed.tick();
    }
    using Key = game::PartyKey;
    auto press = [&](Key key) { return relief ? impl.rel.press(key) : impl.ed.press(key); };
    // Keys are handled in the order right, left, up, down, confirm, cancel.
    if (nav.right) sfx = press(Key::Right);
    if (nav.left) sfx = press(Key::Left);
    if (nav.up) sfx = press(Key::Up);
    if (nav.down) sfx = press(Key::Down);
    if (nav.confirm) sfx = press(Key::Confirm);
    else if (nav.cancel) sfx = press(Key::Cancel);
    if (sfx) log::info("party screen: sfx {:#x}, {}", sfx, describe());
    if (relief ? impl.rel.done() : impl.ed.done()) {
      impl.phase = Impl::Phase::Close;
      impl.close_frame = 0;
      if (relief) {
        impl.relief_out = impl.rel.relief();
        log::info("party screen: relief screen closed, relief member {}", impl.rel.relief());
      } else {
        const std::vector<int> result = impl.ed.result();
        impl.out = {-1, -1, -1};
        for (size_t i = 0; i < result.size() && i < 3; ++i) impl.out[i] = result[i];
        impl.reserve_out = impl.ed.reserve();
        log::info("party screen: closed, party {} {} {}{}", impl.out[0], impl.out[1], impl.out[2], impl.reserve_text());
      }
    }
  } else if (impl.phase == Impl::Phase::Close) {
    impl.close_frame += frames;
    // The closing loop runs while the counter < 0x41.
    if (impl.close_frame >= 0x40) {
      impl.phase = Impl::Phase::Finished;
      impl.finished_flag = true;
    }
  }
  return sfx;
}

bool PartyScreen::take_finished() {
  Impl& impl = *impl_;
  if (!impl.finished_flag) return false;
  impl.finished_flag = false;
  impl.phase = Impl::Phase::Idle;
  return true;
}
std::array<int, 3> PartyScreen::result() const { return impl_->out; }
int PartyScreen::relief_result() const { return impl_->relief_out; }
std::vector<int> PartyScreen::reserve_result() const { return impl_->reserve_out; }
void PartyScreen::set_reserve_size(int size) { impl_->reserve_size = std::clamp(size, 0, 41); }
void PartyScreen::set_return_to_slot(bool on) { impl_->ed.set_return_to_slot(on); }

std::string PartyScreen::describe() const {
  const Impl& impl = *impl_;
  char buffer[96];
  if (impl.kind == Kind::Relief) {
    std::snprintf(buffer, sizeof buffer, "relief col %d row %d scroll %d member %d", impl.rel.column(), impl.rel.row(), impl.rel.scroll(),
                  impl.rel.relief());
    return buffer;
  }
  const auto& party_slots = impl.ed.slots();
  std::snprintf(buffer, sizeof buffer, "%s slot %d col %d row %d scroll %d party %d %d %d",
                impl.ed.mode() == game::PartyEditor::Mode::Slots ? "slots" : "grid", impl.ed.slot(), impl.ed.column(), impl.ed.row(), impl.ed.scroll(),
                party_slots[0], party_slots[1], party_slots[2]);
  return buffer + impl.reserve_text();
}

// ---------------------------------------------------------------------------------------------------------------- the screen
void PartyScreen::Impl::draw_screen() {
  const bool relief = kind == Kind::Relief;
  const game::PartyGrid& party_grid = grid();
  const bool grid_mode = relief || ed.mode() == game::PartyEditor::Mode::Pick;
  // Commit fade: fade = 0xE0, 0xC0 .. 0x20 on the first 7 frames, subtracted from every sprite / text colour (style 0x0B
  // twice); closing: -8 per frame on the last published lists.
  const int fade = phase == Phase::Close ? 8 * close_frame : (frame <= 7 ? 0xE0 - 0x20 * std::max(0, frame - 1) : 0);
  auto col = [&](u32 colour) { return c80(sub(colour, fade)); };
  const bool reserve_on = reserve_shown();
  const Clip grid_clip{0, 26, 640, 26 + 172};
  const int ys = party_grid.yscroll();
  // The party row's y (raised into the shared panel while there is a reserve) and the reserve row's.
  const float party_y = reserve_on ? 0xA5 + kPanelShift : 0xA5;
  const int lang_index = static_cast<int>(lang);
  const std::u32string reserve_label = kReserveLabel[std::clamp(lang_index, 0, 5)];
  const int reserve_font = jp() ? font::kKb : font::kBn;

  // The PS1 picture under the lists: the background sprite 640 x 220 at (0, 0), bg.tim through the texture window (0, 0, 64, 32).
  // The windows (w17.tim) are cdrom2's blank sheet in both art modes: nothing. PS1 fades:
  // a subtracted TILE of colour 0xE0 .. 0x20 on the first 7 frames; the closing loop subtracts 8 per frame from the double-buffered picture.
  // Widescreen: the tiles continue over the widened frame.
  grouped = false;
  if (Tex* bg = tim("cdrom/map/etc/bg.tim")) {
    const Clip edges{edge_x0, -1e9f, edge_x0 + edge_w, 1e9f};
    const int first = static_cast<int>(std::floor(edge_x0 / 64.0f)) * 64;
    for (int y = 0; y < 220; y += 32)
      for (int x = first; x < edge_x0 + edge_w; x += 64) {
        const float h = static_cast<float>(std::min(32, 220 - y));
        draw_quad(bg->set, static_cast<float>(x), static_cast<float>(y), 64, h, 0, 0, 1, h / 32.0f, 0xFFFFFFFFu, edges);
      }
  }
  if (!prep) {
    int kp = 0;
    if (phase == Phase::Close) kp = std::min(255, 8 * ((close_frame + 1) / 2));
    else if (frame <= 7) kp = 0xE0 - 0x20 * std::max(0, frame - 1);
    if (kp > 0) {
      sprites->set_blend(render::BlendMode::Subtract);
      draw_quad(white, edge_x0, 0, edge_w, 224, 0, 0, 1, 1, render::pack_rgba(static_cast<u8>(kp), static_cast<u8>(kp), static_cast<u8>(kp)));
      sprites->set_blend(render::BlendMode::Alpha);
    }
  }

  // Main layer: backdrop, grid cells (visible rows), then the party slots (Party) or the fixed slot 0 + silhouette and icon (Relief).
  grouped = true;
  if (disc) {
    // The three windows: Member, Status, Current Party (with the reserve, the last one reaches down over both rows).
    disc_window(0x1D0, 0x70, 0x88, 0xAA, col(0x808080));
    disc_window(0xA0, 0x40, 0x66, 0x4A, col(0x808080));
    if (reserve_on) disc_window(0xA0, (party_y + kReserveY + 32) / 2, 0x66, static_cast<int>(kReserveY + 32 - party_y), col(0x808080));
    else disc_window(0xA0, 0xB5, 0x66, 0x20, col(0x808080));
  } else if (Tex* bg = png(localized_path(*vfs, relief ? "hd/menu/shapes/memmenu2.png" : "hd/menu/shapes/memmenu.png", lang))) {
    if (!reserve_on) {
      draw_quad(bg->set, 0, 0, 640, 216, 0, 0, 1, 1, col(0x808080));
    } else {
      // Backdrop rows src_y0..src_y1 of the x range x0..x1 drawn over dst_y0..dst_y1 (src_y0 > src_y1 flips them).
      auto rows = [&](float x0, float x1, float src_y0, float src_y1, float dst_y0, float dst_y1) {
        draw_quad(bg->set, x0, dst_y0, x1 - x0, dst_y1 - dst_y0, x0 / 640, src_y0 / 216, x1 / 640, src_y1 / 216, col(0x808080));
      };
      rows(kGroupSplit, 640, 0, 216, 0, 216);
      rows(0, kGroupSplit, 0, kStatusBottom, 0, kStatusBottom);
      // The shared panel: the Current Party window's top raised, its side lines over both rows, its top flipped as the bottom edge.
      rows(0, kGroupSplit, kPartyTop, kPartyTopEnd, kPartyTop + kPanelShift, kPartyTopEnd + kPanelShift);
      rows(0, kGroupSplit, kPartyTopEnd + 2, kPartyBottom, kPartyTopEnd + kPanelShift, kPanelBottom);
      rows(0, kGroupSplit, kPartyTopEnd, kPartyTop, kPanelBottom, kPanelBottom + (kPartyTopEnd - kPartyTop));
      // The flipped edge's label gap is Current Party's: the part "Reserve" does not cover takes line from right of the gap.
      if (prep) fonts.prepare(reserve_font, reserve_label);
      const float label_end = static_cast<float>(spr[1].x) + fonts.measure(reserve_font, reserve_label, font::slot(reserve_font).scale) / kSx + 4;
      if (label_end < kPartyGapEnd)
        draw_quad(bg->set, label_end, kPanelBottom, kPartyGapEnd - label_end, kPartyTopEnd - kPartyTop, kPartyGapEnd / 640, kPartyTopEnd / 216,
                  (2 * kPartyGapEnd - label_end) / 640, kPartyTop / 216, col(0x808080));
    }
  }
  const int roster_size = static_cast<int>(party_grid.roster().size());
  for (int i = 0; i < roster_size; ++i) {
    const int grid_row = i >> 2;
    if (grid_row < party_grid.scroll() - 1 || grid_row > party_grid.scroll() + 5) continue;
    const bool cur = grid_mode && i == party_grid.cursor();
    portrait(party_grid.cell(i), static_cast<float>((i & 3) * 0x44 + 0x14C), static_cast<float>(ys + grid_row * 0x22 + 0x1C),
             col(cur ? 0x000040 : 0x404040), grid_clip);
  }
  constexpr int kReliefSlot = 2;
  // The reserve slots shown: kReserveShown from the row's scroll, under the party slots' columns.
  const int reserve_first = ed.reserve_scroll();
  const int reserve_last = std::min(static_cast<int>(ed.reserve().size()), reserve_first + game::PartyEditor::kReserveShown);
  if (relief) {
    // Record 0 at (0x40, 0xA5), then the relief member as a black silhouette.
    portrait(0, 0x40, 0xA5, col(0x808080));
    if (rel.relief() >= 0) portrait(rel.relief(), kReliefSlot * 0x44 + 0x40, 0xA5, col(0x000000));
    // The arrow (memmenu2_cur.png, 8 cells of 16 x 16; from the discs the skin sheet's row of cells at v 80) at (0x84 + (t & 0x1F), 0xAD),
    // n = (~(t >> 3)) & 3.
    if (Tex* skin = disc ? tim("cdrom/map/window/w17.tim") : nullptr) {
      const int tick = frame, cell = (~(tick >> 3)) & 3;
      draw_quad(skin->set, static_cast<float>(0x84 + (tick & 0x1F)), 0xAD, 16, 16, static_cast<float>(cell * 16) / skin->w, 80.0f / skin->h,
                static_cast<float>(cell * 16 + 16) / skin->w, 96.0f / skin->h, col(0x808080));
    } else if (Tex* ic = disc ? nullptr : png("hd/menu/memmenu2_cur.png")) {
      const int tick = frame, cell = (~(tick >> 3)) & 3;
      draw_quad(ic->set, static_cast<float>(0x84 + (tick & 0x1F)), 0xAD, 16, 16, static_cast<float>(cell) / 8.0f, 0, static_cast<float>(cell + 1) / 8.0f, 1,
                col(0x808080));
    }
  } else {
    for (int member_slot = 0; member_slot < 3; ++member_slot) {
      const int character = ed.slots()[static_cast<size_t>(member_slot)];
      if (character < 0) continue;
      portrait(character, static_cast<float>(member_slot * 0x44 + 0x40), party_y, col(ed.slot() == member_slot ? 0x000000 : 0x404040));
    }
    if (reserve_on)
      for (int index = reserve_first; index < reserve_last; ++index)
        if (const int character = ed.reserve()[static_cast<size_t>(index)]; character >= 0)
          portrait(character, static_cast<float>((index - reserve_first) * 0x44 + 0x40), kReserveY, col(ed.slot() == 3 + index ? 0x000000 : 0x404040));
  }
  // Top layer: lifted grid portrait + grid cursor (grid mode), lifted slot portrait + slot cursor.
  Tex* cur = disc ? nullptr : png("hd/menu/memmenu_cur.png");
  auto cursor = [&](float x, float y, const Clip& cl) {
    if (disc) disc_cursor(x, y, fade, cl);
    else if (cur) draw_quad(cur->set, x - 3, y - 2, 69, 35, 0, 0, 1, 1, col(0x808080), cl);
  };
  if (grid_mode) {
    const int i = party_grid.cursor(), character = party_grid.cell(i);
    const bool lift = relief ? character >= 0
                             : character >= 0 && ((!ed.in_party(character) && !ed.in_reserve(character)) || ed.at(ed.slot()) == character);
    if (lift)
      portrait(character, static_cast<float>((i & 3) * 0x44 + 0x14A), static_cast<float>(ys + (i >> 2) * 0x22 + 0x1B), col(0x808080), grid_clip);
    cursor(static_cast<float>((i & 3) * 0x44 + 0x14C), static_cast<float>(ys + (i >> 2) * 0x22 + 0x1C), grid_clip);
  }
  if (relief) {
    if (rel.relief() >= 0) portrait(rel.relief(), kReliefSlot * 0x44 + 0x3E, 0xA4, col(0x808080));
    cursor(kReliefSlot * 0x44 + 0x40, 0xA5, grid_clip);
  } else {
    const bool in_reserve = ed.slot() >= 3;
    const float x = static_cast<float>((in_reserve ? ed.slot() - 3 - reserve_first : ed.slot()) * 0x44 + 0x40);
    const float y = in_reserve ? kReserveY : party_y;
    if (const int character = ed.at(ed.slot()); character >= 0) portrait(character, x - 2, y - 1, col(0x808080));
    cursor(x, y, {});
    // Arrows (the Relief screen's, cell 0; mirrored on the left) when the reserve row scrolls past slots on either side.
    if (Tex* arrow = !reserve_on ? nullptr : disc ? tim("cdrom/map/window/w17.tim") : png("hd/menu/memmenu2_cur.png")) {
      constexpr float kArrow = 10;
      // The cell's texel rectangle: from the discs the skin sheet's first arrow (16 x 16 at v 80), else the first eighth of the strip.
      const float u1 = disc ? 16.0f / arrow->w : 1.0f / 8.0f, v0 = disc ? 80.0f / arrow->h : 0.0f, v1 = disc ? 96.0f / arrow->h : 1.0f;
      if (reserve_first > 0) draw_quad(arrow->set, 0x34, kReserveY + 11, kArrow, kArrow, u1, v0, 0, v1, col(0x808080));
      if (reserve_last < static_cast<int>(ed.reserve().size())) draw_quad(arrow->set, 0x108, kReserveY + 11, kArrow, kArrow, 0, v0, u1, v1, col(0x808080));
    }
  }

  if (disc) return draw_disc_text(relief, grid_mode, reserve_on, fade);
  // Text in queue order: help, labels, stat labels, "●", numbers, name header.
  // Help text: key 6, or 5 in grid mode (Relief is always in grid mode). One line per row, def slot, mul 1.2,
  // H4(col, 0x6319, 4), pitch 12 * sy; first line at y 111 (FR / IT) or 120. The shared reserve panel takes its place.
  const std::u32string help = reserve_on ? std::u32string() : mm(6 - (grid_mode ? 1 : 0));
  if (!help.empty()) {
    float y = (lang_index == 1 || lang_index == 3) ? 111.0f : 120.0f;
    size_t line_start = 0;
    for (;;) {
      const size_t line_end = help.find(U'\n', line_start);
      draw_text(def_slot(), 1.2f, 0x3E, y,
                help.substr(line_start, line_end == std::u32string::npos ? std::u32string::npos : line_end - line_start), sub(0x808080, fade), 0x6319,
                4, true);
      if (line_end == std::u32string::npos) break;
      line_start = line_end + 1, y += 12;
    }
  }
  // Labels 0..2 (style 6, forced non-JP: bn_70, mul 1.0, H3(col, 0x6319, 6)): Party at the positions read from the disc tables,
  // Relief "Status" (0x3E, 0x0B) and "Member" (0x14A, 0x0B) (no "Current Party").
  if (relief) {
    draw_text(font::kBn, 1.0f, 0x3E, 0x0B, mm(0), sub(0x808080, fade), 0x6319, 6, false);
    draw_text(font::kBn, 1.0f, 0x14A, 0x0B, mm(2), sub(0x808080, fade), 0x6319, 6, false);
  } else {
    for (int id = 0; id < 3; ++id)
      draw_text(font::kBn, 1.0f, static_cast<float>(spr[static_cast<size_t>(id)].x),
                static_cast<float>(spr[static_cast<size_t>(id)].y) + (id == 1 && reserve_on ? kPanelShift : 0.0f), mm(id), sub(0x808080, fade), 0x6319, 6,
                false);
    // "Reserve" in the flipped bottom edge's gap: Current Party's label moved as far as the edge's outer line.
    if (reserve_on) {
      draw_text(reserve_font, 1.0f, static_cast<float>(spr[1].x), static_cast<float>(spr[1].y) + kReserveLabelDrop, reserve_label, sub(0x808080, fade),
                0x6319, 6, false);
    }
  }
  // Label 3: the stat labels, translated through cmnmes; all H3.
  auto stat = [&](float x, float y, int style, const std::string& key) {
    bool found = false;
    const std::u32string label = cm(key, &found);
    const bool jp_font = jp() || !found;
    if (jp() && style != 0x81) y += 2;
    const int slot = style == 0x81 ? (jp_font ? font::kKb : font::kBn) : (jp_font ? font::kIk : font::kBn);
    draw_text(slot, style == 0x81 ? 1.0f : style == 0x82 ? 0.9f : 0.8f, x, y, label, sub(0x808080, fade), 0x6319, 6, false);
  };
  const float xl = jp() ? 62.0f : 60.0f;
  stat(0x3C, 0x2E, 0x81, "ＨＰ");
  stat(0xA0, 0x2E, 0x81, "／");
  stat(xl, 0x39, 0x82, "腕力");
  stat(0xAA, 0x39, 0x82, "正確さ");
  stat(xl, 0x45, 0x82, "耐久力");
  stat(0xAA, 0x45, 0x82, "身軽さ");
  stat(xl, 0x51, 0x82, "魔力");
  stat(0xAA, 0x51, 0x82, "抗魔");
  stat(0x3C, 0x5F, 0x83, "先天属性");
  const int shown = relief ? rel.shown() : ed.shown();
  // "●" in the innate element's PS1 colour, style 0x0B (slot 0, mul 0.65), darkened twice by the fade.
  if (shown >= 0) {
    int bit = 0;
    for (int bits = recs[static_cast<size_t>(shown)].innate >> 2; bit < 6 && !(bits & 1); ++bit) bits >>= 1;
    const float mark_x = static_cast<float>(0x8E + (lang_index == 3 ? 0xD : 0xA)), mark_y = static_cast<float>(0x5F + (jp() ? 1 : 0));
    if (element_symbols() && bit < kElementIconCount) {
      if (!prep)
        render::draw_element_icon(*sprites, white, bit, ox + (mark_x + 10.0f + group_dx(mark_x)) * kSx * zoom, oy + (mark_y + 2.5f) * kSy * zoom,
                                  22.0f * kSx * zoom, 22.0f * kSx * zoom, std::max(0, 255 - 4 * fade));
    } else {
      const u32 element_colour = elem_rgb[static_cast<size_t>(bit * 3)] | (elem_rgb[static_cast<size_t>(bit * 3 + 1)] << 8) |
                                 (elem_rgb[static_cast<size_t>(bit * 3 + 2)] << 16);
      draw_text(font::kKb, 0.65f, mark_x, mark_y, U"●", sub(sub(element_colour, fade), fade), 0x6319, 6, false);
    }
  }
  // Numbers: 3 digits (style 0x84) for HP / max HP, 2 (0x85) for the stats; one-digit values 7 units right; right column + 10
  // (+ 6 in FR / IT). Slot 0 (kb_70) in every language, H3.
  const Rec* shown_rec = shown >= 0 ? &recs[static_cast<size_t>(shown)] : nullptr;
  auto num = [&](int value, int field, int x, int y) {
    const int width = field < 2 ? 3 : 2;
    std::string digits = std::to_string(value);
    int dx = value < 10 ? 7 : 0;
    if (x == 0xE6 && (y == 0x39 || y == 0x45 || y == 0x51)) dx += 0xA + ((lang_index == 1 || lang_index == 2) ? 6 : 0);
    else if (!(x == 0x82 && (y == 0x39 || y == 0x45 || y == 0x51))) dx = 0;
    if (static_cast<int>(digits.size()) < width) digits = std::string(static_cast<size_t>(width) - digits.size(), ' ') + digits;
    else if (static_cast<int>(digits.size()) > width) digits = digits.substr(digits.size() - static_cast<size_t>(width));
    draw_text(font::kKb, field < 2 ? 1.0f : 0.9f, static_cast<float>(x + dx), static_cast<float>(y), to_u32(digits), sub(0x808080, fade), 0x6319, 6,
              false);
  };
  for (int field = 0; field < 8; ++field) {
    const int value = !shown_rec ? 0 : field == 0 ? shown_rec->hp : field == 1 ? shown_rec->max_hp : shown_rec->st[static_cast<size_t>(field - 2)];
    num(value, field, kPos[field][0], kPos[field][1]);
  }
  // Name header for the slot's member (Party slot mode) or the cursor cell (grid mode, not while scrolling).
  // Style 0x80: def slot, mul 1.2, baseline shrink M 210 (k 56, JP 64), H4(0x696969, 0x6318, 7).
  const int named = grid_mode ? (party_grid.scrolling() ? -1 : party_grid.cell(party_grid.cursor())) : ed.at(ed.slot());
  if (named >= 0) {
    const int slot = def_slot();
    const std::u32string header = name(named);
    if (prep) fonts.prepare(slot, header);
    float mul = 1.2f, dy = 0;
    const float wp = fonts.measure(slot, header, font::slot(slot).scale * mul) / kSx;
    if (wp > 210.0f) {
      const float kk = jp() ? 64.0f : 56.0f;
      mul *= 210.0f / wp;
      dy = kk - kk * 210.0f / wp;
    }
    draw_text(slot, mul, 0x44, 0x1C, header, sub(0x696969, fade), 0x6318, 7, true, dy);
  }
}

// From the discs every word is a sprite of map/etc/fmenu.tim placed by the overlay's table: the help line (the member grid's or the
// party slots'), the captions (the Relief screen has no "Current Party"), the stat labels and the innate dot in the element's colour;
// then the numbers and the name.
void PartyScreen::Impl::draw_disc_text(bool relief, bool grid_mode, bool reserve_on, int fade) {
  if (!layout) return;
  const auto& labels = layout->labels;
  auto tint = [&](u32 colour) { return c80(sub(colour, fade)); };
  if (!reserve_on) disc_label(labels[grid_mode ? 5 : 6], 0, tint(labels[5].colour));
  disc_label(labels[0], 0, tint(labels[0].colour));
  if (!relief) disc_label(labels[1], reserve_on ? kPanelShift : 0.0f, tint(labels[1].colour));
  disc_label(labels[2], 0, tint(labels[2].colour));
  disc_label(labels[3], 0, tint(labels[3].colour));
  if (reserve_on) {
    const int reserve_font = jp() ? font::kKb : font::kBn;
    draw_text(reserve_font, 1.0f, static_cast<float>(spr[1].x), static_cast<float>(spr[1].y) + kReserveLabelDrop,
              kReserveLabel[std::clamp(static_cast<int>(lang), 0, 5)], sub(0x808080, fade), 0x6319, 6, false);
  }
  const int shown = relief ? rel.shown() : ed.shown();
  const Rec* shown_rec = shown >= 0 ? &recs[static_cast<size_t>(shown)] : nullptr;
  if (shown_rec) {
    size_t bit = 0;
    for (int bits = shown_rec->innate >> 2; bit < 5 && !(bits & 1); ++bit) bits >>= 1;
    const auto& rgb = layout->element_rgb[bit];
    disc_label(labels[4], 0, tint(rgb[0] | rgb[1] << 8 | rgb[2] << 16));
  }
  for (int field = 0; field < 8; ++field) {
    const int value = !shown_rec ? 0 : field == 0 ? shown_rec->hp : field == 1 ? shown_rec->max_hp : shown_rec->st[static_cast<size_t>(field - 2)];
    disc_number(value, field < 2, kPos[field][0], kPos[field][1], tint(0x808080));
  }
  const game::PartyGrid& party_grid = grid();
  const int named = grid_mode ? (party_grid.scrolling() ? -1 : party_grid.cell(party_grid.cursor())) : ed.at(ed.slot());
  if (named >= 0) disc_name(named, fade);
}

void PartyScreen::draw(const render::Frame& frame, float vw, float vh, bool resume) {
  Impl& impl = *impl_;
  if (impl.phase == Impl::Phase::Idle || !impl.ctx) return;
  // Classic art with [Video] Ps1ResUi (any art mode; the PS1 face TIMs stay classic-only, Impl::face): the screen into a
  // 640 x 224 target (216 rows shown = y * 960 / 216), scaled up nearest.
  // Widescreen: the target grows with the canvas (640 + 4 e texels) and is shown in the window rectangle of the widened 240-row frame.
  render::Frame lf;
  if (ps1_menus()) {
    if (!impl.lowres.ready()) impl.lowres.init(*impl.ctx, *impl.sprites);
    const float canvas_w = kCanvasW + 8.0f * impl.canvas_cols;
    Ps1Display display = kMemmenu;
    display.w = static_cast<u32>(std::lround(static_cast<float>(display.w) * canvas_w / kCanvasW));
    // The window is cleared first: the target covers the picture only, and the field's own edge columns can lie just outside it.
    impl.sprites->begin(frame, vw, vh, resume);
    impl.sprites->draw(impl.white, 0, 0, vw, vh, 0, 0, 1, 1, render::pack_rgba(0, 0, 0));
    impl.sprites->end();
    resume = true;
    if (impl.lowres.begin(frame, display, impl.text, lf, canvas_w, kCanvasH)) {
      draw_view(lf, canvas_w, kCanvasH, resume);
      if (impl.canvas_cols > 0.0f) {
        const render::Letterbox letterbox = render::Letterbox::wide(vw, vh, impl.canvas_cols);
        const render::Letterbox::Rect target_rect{letterbox.left(), letterbox.oy, letterbox.width(), render::kLayerH * letterbox.scale};
        impl.lowres.end(frame, vw, vh, &target_rect);
      } else {
        impl.lowres.end(frame, vw, vh);
      }
      return;
    }
  }
  draw_view(frame, vw, vh, resume);
}

void PartyScreen::draw_view(const render::Frame& frame, float vw, float vh, bool resume) {
  Impl& impl = *impl_;
  // 4:3: RDE's canvas over the field (render::overlay_fit), drawn in a view whose y unit is sy / sx pixels so one zoom serves both
  // axes. Widescreen, and the PS1 screen played from the discs: the widened frame, one layer column = 2 PS1 px of this screen.
  float flat = 1.0f;
  if (impl.canvas_cols > 0.0f || impl.disc) {
    const render::Letterbox letterbox = render::Letterbox::wide(vw, vh, impl.canvas_cols);
    impl.zoom = letterbox.scale / (2.0f * kSx), impl.ox = letterbox.ox, impl.oy = letterbox.oy;
    impl.edge_x0 = 2.0f * letterbox.x0, impl.edge_w = 2.0f * letterbox.w;
  } else {
    const render::OverlayFit fit = render::overlay_fit(vw, vh);
    flat = fit.sy / fit.sx;
    impl.zoom = fit.sx, impl.ox = fit.ox, impl.oy = fit.oy / flat;
    impl.edge_x0 = 0.0f, impl.edge_w = 640.0f;
  }
  impl.spread = 2.0f * impl.layout_cols;
  // Resources and glyphs before begin() (they may upload / wait for the GPU).
  for (int character : impl.grid().roster()) impl.face(character);
  impl.face(0);
  impl.prep = true;
  impl.draw_screen();
  impl.prep = false;
  impl.sprites->begin(frame, vw, vh, resume);
  // The screen is cleared before the menu.
  impl.sprites->draw(impl.white, 0, 0, vw, vh, 0, 0, 1, 1, render::pack_rgba(0, 0, 0));
  if (flat != 1.0f) {
    impl.sprites->set_view(vw, vh / flat);
    impl.text->set_pixel_grid(1.0f, flat);
  }
  impl.draw_screen();
  impl.sprites->end();
  if (flat != 1.0f) {
    impl.sprites->set_view(vw, vh);
    impl.text->set_pixel_grid(0.0f, 0.0f);
  }
}

}  // namespace oc::ui
