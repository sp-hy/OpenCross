#include "ui/save_point_popup.h"

#include <algorithm>
#include <cmath>
#include <utility>
#include <vector>

#include "core/log.h"

namespace oc::ui {

namespace {
// By language (en fr it de es jp): the heading, Save, Load, Use Tele-Porter, Cancel.
const std::array<std::array<const char*, 5>, 6> kLines = {{
    {"Save Point", "Save", "Load", "Use Tele-Porter", "Cancel"},
    {"Point de sauvegarde", "Sauvegarder", "Charger", "Utiliser le Téléporteur", "Annuler"},
    {"Punto di salvataggio", "Salva", "Carica", "Usa il Teletrasporto", "Annulla"},
    {"Speicherpunkt", "Speichern", "Laden", "Teleporter benutzen", "Abbrechen"},
    {"Punto de guardado", "Guardar", "Cargar", "Usar Teletransportador", "Cancelar"},
    {"セーブポイント", "セーブ", "ロード", "テレポーターを使う", "キャンセル"},
}};
constexpr int kCentreX = 0xA0, kCentreY = 0x6C, kLineRows = 13;
constexpr float kCanvasPerPs1 = 4.0f;
}  // namespace

void SavePointPopup::init(render::GpuContext& ctx, const vfs::Vfs& vfs, render::SpriteBatch& sprites) {
  ctx_ = &ctx, vfs_ = &vfs, sprites_ = &sprites;
}

void SavePointPopup::open(bool hd, int skin_byte, import::Lang lang, bool tele_porter) {
  if (!ctx_) return;
  if (!box_ || box_lang_ != lang) {
    auto box = std::make_unique<DialogueDemo>();
    if (!box->init(*ctx_, *vfs_, *sprites_, lang)) {
      log::warn("save point popup: no message window; the pause menu opens instead");
      return;
    }
    box->show_status(false);
    box->set_mode(hd ? ArtMode::Hd : ArtMode::Original);
    box_ = std::move(box);
    box_lang_ = lang;
  } else {
    box_->set_art_mode(hd ? ArtMode::Hd : ArtMode::Original);
  }
  tele_ = tele_porter;
  box_->set_skin_byte(skin_byte);
  box_->set_portrait(-1);
  const auto& row = kLines[std::clamp(static_cast<size_t>(lang), size_t{0}, kLines.size() - 1)];
  const std::u32string indent = lang == import::Lang::Jp ? U"　　" : U"   ";
  std::vector<std::u32string> text;
  text.push_back(import::utf8_to_u32(row[0]));
  text.push_back(indent + import::utf8_to_u32(row[1]));
  text.push_back(indent + import::utf8_to_u32(row[2]));
  if (tele_) text.push_back(indent + import::utf8_to_u32(row[3]));
  text.push_back(indent + import::utf8_to_u32(row[4]));
  const int line_count = static_cast<int>(text.size());
  const auto show = [&](int blank_lines) {
    import::Message message;
    for (int i = 0; i < line_count; ++i) {
      if (i > 0) message.tokens.push_back({import::TokKind::Newline});
      message.tokens.push_back({import::TokKind::Text, 0, 0, text[static_cast<size_t>(i)]});
    }
    for (int i = 0; i < blank_lines; ++i) {
      message.tokens.push_back({import::TokKind::Newline});
      message.tokens.push_back({import::TokKind::Text, 0, 0, U"　"});
    }
    message.tokens.push_back({import::TokKind::End});
    box_->show_text(message);
    box_->set_line_choice(1, line_count - 1);
  };
  show(0);
  const float row_h = DialogueBox::frame_size(0, 0.0f, 2).h - DialogueBox::frame_size(0, 0.0f, 1).h;
  if (const int rows = static_cast<int>(std::ceil(box_->text_height() / row_h)); row_h > 0.0f && rows > line_count) show(rows - line_count);
  const int width = static_cast<int>(box_->text_width() / kCanvasPerPs1);
  box_->set_ps1_window(kCentreX - width / 2, kCentreY - line_count * kLineRows / 2);
  box_->show_at_once();
  open_ = true;
  choice_ = Choice::None;
}

int SavePointPopup::input(int dy, bool confirm, bool cancel) {
  if (!open_ || !box_) return 0;
  if (cancel) {
    choice_ = Choice::Cancel;
    open_ = false;
    box_->close();
    return 6;
  }
  if (dy != 0) {
    box_->move_choice(dy);
    return 1;
  }
  if (!confirm) return 0;
  box_->confirm();
  const int picked = box_->chosen();
  switch (picked) {
    case 1: choice_ = Choice::Save; break;
    case 2: choice_ = Choice::Load; break;
    case 3: choice_ = tele_ ? Choice::TelePorter : Choice::Cancel; break;
    case 4: choice_ = Choice::Cancel; break;
    default: return 0;
  }
  open_ = false;
  box_->close();
  return 8;
}

void SavePointPopup::update(float dt) {
  if (open_ && box_) box_->update(dt);
}

void SavePointPopup::draw(float vw, float vh) {
  if (open_ && box_) box_->draw(vw, vh);
}

SavePointPopup::Choice SavePointPopup::take_choice() { return std::exchange(choice_, Choice::None); }

}  // namespace oc::ui