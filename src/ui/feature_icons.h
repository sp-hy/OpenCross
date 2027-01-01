#pragma once
// RDE's play-time feature icons: one icon per active toggle from ui.dat ui/exticon_<lang>.png (256 x 256, cells of 64 px: row 0
// encounters off / auto battle / battle boost, row 2 fast / slow), drawn 53 x 53 on the 1280 x 960 canvas. The column starts
// at x 20, bottom edge y 877 and grows upwards 63 units per icon in the order auto battle, battle boost, encounters off, slow, fast.
// When the window leaves more than 75 canvas units of black beside the 4:3 picture the column moves 93 units out into the left bar.
// After an auto-save the "AUTO SAVE" strip (atlas row 1, drawn 212 x 53 at x 83 beside the column's first slot, 80 % opaque) shows for
// a 120-frame count that runs down once per 60 Hz frame, twice while no toggle is on (so 2 s with icons, 1 s without).
// Quick Save shows its own "QUICK SAVE" strip in the same place. set_toast_top_left moves both toasts to the top left (y 30).
// Played from the PS1 discs (no ui archive) each icon is a short word in the PS1 font, one font pixel per pixel of the 320-wide
// picture, the words stacked upwards from the same bottom edge one 13-pixel line apart, AUTO SAVE on the bottom line right of them.
//   icons.init(ctx, vfs, sprites, text);   icons.show_autosave();   per frame: icons.draw(frame, vw, vh, active, lang);
#include <chrono>

#include "import/text.h"
#include "render/sprite_batch.h"
#include "render/text_batch.h"
#include "render/texture.h"
#include "vfs/vfs.h"

namespace oc::ui {

class FeatureIcons {
 public:
  struct Active {
    bool auto_battle = false, boost = false, encounters = false, slow = false, fast = false;
  };

  FeatureIcons() = default;
  ~FeatureIcons() { shutdown(); }
  FeatureIcons(const FeatureIcons&) = delete;
  FeatureIcons& operator=(const FeatureIcons&) = delete;

  bool init(render::GpuContext& ctx, const vfs::Vfs& vfs, render::SpriteBatch& sprites, render::TextBatch& text);
  void shutdown();
  void show_autosave() {
    autosave_ = 120.0;
    quick_save_ = false;
  }
  // The Quick Save strip, in the same place and for the same time as the AUTO SAVE strip.
  void show_quick_save() {
    autosave_ = 120.0;
    quick_save_ = true;
  }
  // Save Toast Top Left: both strips at the top left.
  void set_toast_top_left(bool on) { toast_top_left_ = on; }
  // Draws over the finished frame (inside no begin / end). The atlas of `lang` is loaded on first use.
  void draw(const render::Frame& frame, float vw, float vh, const Active& active, import::Lang lang);
  // Toggle icons the last draw put on screen (the AUTO SAVE strip is not counted).
  int shown() const { return shown_; }

 private:
  struct Icon {
    bool on;
    int col, row;
    const char32_t* word;
  };
  void load(import::Lang lang);
  void make_quick_save_toast();
  void draw_words(const render::Frame& frame, float vw, float vh, const Icon* icons, int count, float shift, bool autosave);

  render::GpuContext* ctx_ = nullptr;
  const vfs::Vfs* vfs_ = nullptr;
  render::SpriteBatch* sprites_ = nullptr;
  render::TextBatch* text_ = nullptr;
  // The PS1 font when the disc is the data source (the icons are then words).
  render::FaceId face_ = render::kNoFace;
  render::Sampler linear_;
  render::Texture atlas_;
  render::TexRef atlas_set_ = {};
  // The autosave strip of the atlas, and the Quick Save strip generated from it.
  render::DecodedImage autosave_strip_;
  render::Texture quick_;
  render::TexRef quick_set_ = {};
  bool quick_tried_ = false;
  int loaded_lang_ = -1;
  int shown_ = 0;
  // The AUTO SAVE strip's remaining 60 Hz frames, run down by the real time between draws.
  double autosave_ = 0.0;
  bool quick_save_ = false;
  bool toast_top_left_ = false;
  std::chrono::steady_clock::time_point last_{};
};

}  // namespace oc::ui
