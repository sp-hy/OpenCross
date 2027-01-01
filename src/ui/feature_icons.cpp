#include "ui/feature_icons.h"

#include <algorithm>
#include <cmath>
#include <cstring>
#include <iterator>
#include <string>
#include <vector>

#include "core/log.h"
#include "import/ps1_font.h"
#include "render/camera.h"
#include "ui/ps1_font.h"

namespace oc::ui {

namespace {
constexpr float kCanvasW = 1280.0f, kCanvasH = 960.0f;
constexpr float kSize = 53.0f, kStep = 63.0f, kLeft = 20.0f, kBottom = kCanvasH - 83.0f;
// Save toast with Save Toast Top Left. Toggle icons stay bottom-left.
constexpr float kAutoSaveTop = 30.0f;
constexpr float kBarShift = -93.0f, kBarNeed = 150.0f;
constexpr float kStripX = 83.0f, kStripW = 212.0f;
// Atlas cell size and the inset that keeps the bilinear taps inside a cell.
constexpr float kCell = 0.25f, kInset = 0.001f;
// PS1-font words: one font pixel = one pixel of the 320-wide picture (4 canvas units); AUTO SAVE sits 4 pixels right of the widest word.
constexpr float kWordScale = 0.5f, kWordGap = 16.0f;
constexpr char32_t kAutoSave[] = U"AUTO SAVE";
constexpr char32_t kQuickSave[] = U"QUICK SAVE";
}  // namespace

bool FeatureIcons::init(render::GpuContext& ctx, const vfs::Vfs& vfs, render::SpriteBatch& sprites, render::TextBatch& text) {
  ctx_ = &ctx, vfs_ = &vfs, sprites_ = &sprites, text_ = &text;
  if (!vfs.has_archive("ui"))
    if (auto font = import::load_ps1_font(vfs)) face_ = text.add_ps1_font(std::move(font));
  return linear_.create(ctx, true);
}

void FeatureIcons::shutdown() {
  if (!ctx_) return;
  atlas_set_ = {};
  atlas_.destroy();
  quick_set_ = {};
  quick_.destroy();
  autosave_strip_ = {};
  quick_tried_ = false;
  linear_.destroy();
  ctx_ = nullptr;
}

void FeatureIcons::load(import::Lang lang) {
  loaded_lang_ = static_cast<int>(lang);
  atlas_set_ = {};
  atlas_.destroy();
  quick_set_ = {};
  quick_.destroy();
  autosave_strip_ = {};
  quick_tried_ = false;
  const std::string name = lang == import::Lang::Jp ? "ui/exticon.png" : std::string("ui/exticon_") + import::lang_code(lang) + ".png";
  render::DecodedImage img;
  for (const std::string& path : {name, std::string("ui/exticon.png")}) {
    if (auto raw = vfs_->read(path); raw && render::decode_image(*raw, img) &&
                                     atlas_.create(*ctx_, img.width, img.height, render::TextureFormat::Rgba8, img.rgba.data())) {
      atlas_set_ = render::TexRef(atlas_, linear_);
      const u32 h = img.height / 4;
      if (img.width >= 4 && h >= 4) {
        autosave_strip_.width = img.width;
        autosave_strip_.height = h;
        const size_t row = static_cast<size_t>(img.width) * 4u;
        autosave_strip_.rgba.assign(img.rgba.begin() + static_cast<std::ptrdiff_t>(row * h),
                                    img.rgba.begin() + static_cast<std::ptrdiff_t>(row * h * 2u));
      }
      return;
    }
  }
  log::warn("feature icons: {} unavailable", name);
}

// The red dot is part of the baked autosave strip: copy it, and draw "QUICK SAVE" beside it in the same outlined lettering.
void FeatureIcons::make_quick_save_toast() {
  quick_tried_ = true;
  const int w = static_cast<int>(autosave_strip_.width), h = static_cast<int>(autosave_strip_.height);
  if (w < 4 || h < 4 || !vfs_) return;
  const std::vector<u8>& src = autosave_strip_.rgba;
  const auto alpha = [&](int x, int y) { return src[(static_cast<size_t>(y) * static_cast<size_t>(w) + static_cast<size_t>(x)) * 4u + 3u]; };
  std::vector<bool> used(static_cast<size_t>(w), false);
  for (int x = 0; x < w; ++x)
    for (int y = 0; y < h; ++y)
      if (alpha(x, y) > 8) {
        used[static_cast<size_t>(x)] = true;
        break;
      }
  int x = 0;
  while (x < w && !used[static_cast<size_t>(x)]) ++x;
  while (x < w && used[static_cast<size_t>(x)]) ++x;
  const int dot_end = x;
  while (x < w && !used[static_cast<size_t>(x)]) ++x;
  if (dot_end <= 0 || x >= w) return;
  const int text_start = x;
  const int split = (dot_end + text_start) / 2;

  // The black inside of the original lettering gives the size and position of the new lettering.
  int ink_top = h, ink_bottom = -1, ink_left = w;
  for (int y = 0; y < h; ++y)
    for (int px = text_start; px < w; ++px) {
      const u8* px4 = &src[(static_cast<size_t>(y) * static_cast<size_t>(w) + static_cast<size_t>(px)) * 4u];
      if (px4[3] > 128 && px4[0] < 80 && px4[1] < 80 && px4[2] < 80) {
        ink_top = std::min(ink_top, y);
        ink_bottom = std::max(ink_bottom, y);
        ink_left = std::min(ink_left, px);
      }
    }
  const float unit = static_cast<float>(h) / 64.0f;
  if (ink_bottom < ink_top) {
    ink_top = static_cast<int>(19 * unit);
    ink_bottom = static_cast<int>(45 * unit);
    ink_left = text_start + static_cast<int>(3 * unit);
  }

  auto face = font::load(*vfs_, font::member(font::kGn, false));
  if (!face) face = font::load(*vfs_, "ui/ui_font_gnb.spritefont");
  if (!face) return;
  const std::u32string label = U"QUICK SAVE";
  struct Placed {
    const import::SfGlyph* glyph;
    float x;
  };
  std::vector<Placed> placed;
  float pen = 0;
  for (const char32_t ch : label) {
    const import::SfGlyph* g = face->find(static_cast<u32>(ch));
    if (!g) return;
    placed.push_back({g, pen + g->x_offset});
    pen += static_cast<float>(g->width()) + g->x_advance + g->x_offset;
  }
  const import::SfGlyph* capital = face->find('A');
  if (!capital) return;

  const auto sample = [&](const import::SfGlyph& g, float fx, float fy) -> float {
    // Bilinear sample of the fill mask; fx, fy in the glyph's own texels.
    const int x0 = static_cast<int>(std::floor(fx)), y0 = static_cast<int>(std::floor(fy));
    const float tx = fx - static_cast<float>(x0), ty = fy - static_cast<float>(y0);
    const auto at = [&](int gx, int gy) -> float {
      if (gx < 0 || gy < 0 || gx >= g.width() || gy >= g.height()) return 0.0f;
      u8 texel[4];
      if (!face->texel(static_cast<u32>(g.left + gx), static_cast<u32>(g.top + gy), texel)) return 0.0f;
      return static_cast<float>(texel[0]) / 255.0f;
    };
    const float a = at(x0, y0) * (1 - tx) + at(x0 + 1, y0) * tx;
    const float b = at(x0, y0 + 1) * (1 - tx) + at(x0 + 1, y0 + 1) * tx;
    return a * (1 - ty) + b * ty;
  };

  // Tight bounds of the fill, ignoring the empty margins around each glyph.
  float min_x = 1e9f, max_x = -1e9f, cap_top = 1e9f, cap_bottom = -1e9f;
  for (const Placed& each : placed) {
    const import::SfGlyph& g = *each.glyph;
    for (int gy = 0; gy < g.height(); ++gy)
      for (int gx = 0; gx < g.width(); ++gx) {
        u8 texel[4];
        if (face->texel(static_cast<u32>(g.left + gx), static_cast<u32>(g.top + gy), texel) && texel[0] > 64) {
          min_x = std::min(min_x, each.x + static_cast<float>(gx));
          max_x = std::max(max_x, each.x + static_cast<float>(gx + 1));
        }
      }
  }
  for (int gy = 0; gy < capital->height(); ++gy)
    for (int gx = 0; gx < capital->width(); ++gx) {
      u8 texel[4];
      if (face->texel(static_cast<u32>(capital->left + gx), static_cast<u32>(capital->top + gy), texel) && texel[0] > 64) {
        cap_top = std::min(cap_top, capital->y_offset + static_cast<float>(gy));
        cap_bottom = std::max(cap_bottom, capital->y_offset + static_cast<float>(gy + 1));
      }
    }
  if (max_x <= min_x || cap_bottom <= cap_top) return;

  const float outline = 2.6f * unit;
  const float left = static_cast<float>(ink_left);
  const float top = static_cast<float>(ink_top);
  float scale = static_cast<float>(ink_bottom - ink_top + 1) / (cap_bottom - cap_top);
  const float available = static_cast<float>(w) - left - outline - 2.0f * unit;
  if (available <= 0) return;
  scale = std::min(scale, available / (max_x - min_x));

  std::vector<float> fill(static_cast<size_t>(w) * static_cast<size_t>(h), 0.0f);
  constexpr int kSub = 3;
  for (int y = 0; y < h; ++y)
    for (int px = split; px < w; ++px) {
      float sum = 0;
      for (int sy = 0; sy < kSub; ++sy)
        for (int sx = 0; sx < kSub; ++sx) {
          const float fx = (static_cast<float>(px) + (static_cast<float>(sx) + 0.5f) / kSub - left) / scale + min_x;
          const float fy = (static_cast<float>(y) + (static_cast<float>(sy) + 0.5f) / kSub - top) / scale + cap_top;
          float v = 0;
          for (const Placed& each : placed) {
            const import::SfGlyph& g = *each.glyph;
            const float gx = fx - each.x, gy = fy - g.y_offset;
            if (gx < -1 || gy < -1 || gx > static_cast<float>(g.width()) + 1 || gy > static_cast<float>(g.height()) + 1) continue;
            v = std::max(v, sample(g, gx - 0.5f, gy - 0.5f));
          }
          sum += v;
        }
      fill[static_cast<size_t>(y) * static_cast<size_t>(w) + static_cast<size_t>(px)] = sum / static_cast<float>(kSub * kSub);
    }

  std::vector<u8> dst(src.size(), 0);
  for (int y = 0; y < h; ++y) {
    std::memcpy(&dst[static_cast<size_t>(y) * static_cast<size_t>(w) * 4u], &src[static_cast<size_t>(y) * static_cast<size_t>(w) * 4u],
                static_cast<size_t>(split) * 4u);
    for (int px = split; px < w; ++px) {
      const size_t i = static_cast<size_t>(y) * static_cast<size_t>(w) + static_cast<size_t>(px);
      const int r = static_cast<int>(std::ceil(outline + 1.0f));
      float edge = fill[i];
      for (int dy = -r; dy <= r; ++dy)
        for (int dx = -r; dx <= r; ++dx) {
          const int nx = px + dx, ny = y + dy;
          if (nx < split || ny < 0 || nx >= w || ny >= h) continue;
          const float near_fill = fill[static_cast<size_t>(ny) * static_cast<size_t>(w) + static_cast<size_t>(nx)];
          if (near_fill <= 0.0f) continue;
          const float dist = std::sqrt(static_cast<float>(dx * dx + dy * dy));
          const float cover = std::clamp(outline + 0.5f - dist, 0.0f, 1.0f);
          edge = std::max(edge, near_fill * cover);
        }
      // Black fill over a white outline.
      const float inside = fill[i];
      const float white = edge > 0.0f ? std::clamp(1.0f - inside / edge, 0.0f, 1.0f) : 1.0f;
      const u8 shade = static_cast<u8>(std::lround(white * 255.0f));
      dst[i * 4u] = shade;
      dst[i * 4u + 1u] = shade;
      dst[i * 4u + 2u] = shade;
      dst[i * 4u + 3u] = static_cast<u8>(std::lround(edge * 255.0f));
    }
  }
  if (quick_.create(*ctx_, static_cast<u32>(w), static_cast<u32>(h), render::TextureFormat::Rgba8, dst.data()))
    quick_set_ = render::TexRef(quick_, linear_);
}
void FeatureIcons::draw(const render::Frame& frame, float vw, float vh, const Active& active, import::Lang lang) {
  const auto now = std::chrono::steady_clock::now();
  const double frames = last_ == std::chrono::steady_clock::time_point{} ? 1.0 : std::chrono::duration<double>(now - last_).count() * 60.0;
  last_ = now;
  shown_ = 0;
  if (!ctx_) return;
  const bool any = active.auto_battle || active.boost || active.encounters || active.slow || active.fast;
  if (!any && (autosave_ <= 0.0 || (autosave_ -= frames) <= 0.0)) return;
  const float shift = vw * kCanvasH > (kCanvasW + kBarNeed) * vh ? kBarShift : 0.0f, left = kLeft + shift;
  // Atlas cell (column, row) and word per icon, bottom of the column first.
  const Icon icons[] = {{active.auto_battle, 1, 0, U"AUTO"},
                        {active.boost, 2, 0, U"BOOST"},
                        {active.encounters, 0, 0, U"NO ENC"},
                        {active.slow, 1, 2, U"SLOW"},
                        {active.fast, 0, 2, U"FAST"}};
  if (face_ != render::kNoFace) {
    const bool autosave = autosave_ > 0.0 && (autosave_ -= frames) > 0.0;
    draw_words(frame, vw, vh, icons, static_cast<int>(std::size(icons)), shift, autosave);
    return;
  }
  if (loaded_lang_ != static_cast<int>(lang)) load(lang);
  if (!atlas_set_) return;
  if (quick_save_ && autosave_ > 0.0 && !quick_tried_) make_quick_save_toast();
  const render::CanvasFit fit = render::canvas_fit(vw, vh, kCanvasW, kCanvasH);
  sprites_->begin(frame, vw, vh, true);
  float top = kBottom - kSize;
  for (const auto& icon : icons) {
    if (!icon.on) continue;
    const float u = static_cast<float>(icon.col) * kCell, v = static_cast<float>(icon.row) * kCell;
    sprites_->draw(atlas_set_, fit.ox + left * fit.s, fit.oy + top * fit.s, kSize * fit.s, kSize * fit.s, u + kInset, v + kInset,
                   u + kCell - kInset, v + kCell - kInset);
    top -= kStep;
    ++shown_;
  }
  const float toast_y = fit.oy + (toast_top_left_ ? kAutoSaveTop : kBottom - kSize) * fit.s;
  if (autosave_ > 0.0 && (autosave_ -= frames) > 0.0 && quick_save_ && quick_set_)
    sprites_->draw(quick_set_, fit.ox + (kStripX + shift) * fit.s, toast_y, kStripW * fit.s, kSize * fit.s, 0.002f, 0.008f, 0.998f, 0.992f,
                   render::pack_rgba(255, 255, 255, 204));
  else if (autosave_ > 0.0)
    sprites_->draw(atlas_set_, fit.ox + (kStripX + shift) * fit.s, toast_y, kStripW * fit.s, kSize * fit.s, 0.002f,
                   kCell + 0.002f, 0.998f, 2.0f * kCell - 0.002f, render::pack_rgba(255, 255, 255, 204));
  sprites_->end();
}

void FeatureIcons::draw_words(const render::Frame& frame, float vw, float vh, const Icon* icons, int count, float shift, bool autosave) {
  const render::CanvasFit fit = render::canvas_fit(vw, vh, kCanvasW, kCanvasH);
  const float scale = kWordScale * fit.s;
  for (int i = 0; i < count; ++i)
    if (icons[i].on) text_->prepare(face_, icons[i].word);
  const char32_t* label = quick_save_ ? kQuickSave : kAutoSave;
  if (autosave) text_->prepare(face_, label);
  render::TextStyle style;
  style.backdrop_color = render::pack_rgba(0, 0, 0, 255);
  const float step = text_->line_height(face_, scale), x = fit.ox + (kLeft + shift) * fit.s;
  float y = fit.oy + kBottom * fit.s - step, widest = 0.0f;
  sprites_->begin(frame, vw, vh, true);
  for (int i = 0; i < count; ++i) {
    if (!icons[i].on) continue;
    text_->draw(face_, icons[i].word, x, y, render::pack_rgba(255, 255, 255), scale, style);
    widest = std::max(widest, text_->measure(face_, icons[i].word, scale));
    y -= step;
    ++shown_;
  }
  if (autosave && toast_top_left_)
    text_->draw(face_, label, x, fit.oy + kAutoSaveTop * fit.s, render::pack_rgba(255, 255, 255, 204), scale, style);
  else if (autosave)
    text_->draw(face_, label, x + (widest > 0.0f ? widest + kWordGap * fit.s : 0.0f), fit.oy + kBottom * fit.s - step,
                render::pack_rgba(255, 255, 255, 204), scale, style);
  sprites_->end();
}

}  // namespace oc::ui
