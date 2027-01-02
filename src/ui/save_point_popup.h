#pragma once
// Enhanced Save Points: the small window a save point opens instead of the full-screen pause menu: a field message window centred
// on the screen, in the player's window skin and the message font of the art mode, a heading and Save / Load / Use Tele-Porter (only
// with the Tele-Porter owned) / Cancel under the field's choice hand. Up / down move the hand (menu sound 1), confirm takes the option
// (8), cancel is Cancel (6).
#include <array>
#include <memory>
#include <string>

#include "import/text.h"
#include "render/sprite_batch.h"
#include "ui/dialogue_box.h"
#include "vfs/vfs.h"

namespace oc::ui {

class SavePointPopup {
 public:
  enum class Choice { None, Save, Load, TelePorter, Cancel };

  void init(render::GpuContext& ctx, const vfs::Vfs& vfs, render::SpriteBatch& sprites);
  void open(bool hd, int skin_byte, import::Lang lang, bool tele_porter);
  bool active() const { return open_; }
  // One frame of input edges; returns the menu sound to play (0 none, 1 cursor, 8 confirm, 6 cancel).
  int input(int dy, bool confirm, bool cancel);
  void update(float dt);
  void draw(float vw, float vh);
  Choice take_choice();

 private:
  render::GpuContext* ctx_ = nullptr;
  const vfs::Vfs* vfs_ = nullptr;
  render::SpriteBatch* sprites_ = nullptr;
  std::unique_ptr<DialogueDemo> box_;
  import::Lang box_lang_ = import::Lang::En;
  bool open_ = false;
  bool tele_ = false;
  Choice choice_ = Choice::None;
};

}  // namespace oc::ui