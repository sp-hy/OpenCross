#include "ui/menu/main_menu_impl.h"

#include <algorithm>
#include <cstdio>
#include <map>

#include "core/log.h"
#include "ui/menu/hand.h"
#include "ui/menu/menu_common.h"
#include "ui/menu/ps1_art.h"
#include "ui/menu/save_layout.h"
#include "ui/ps1_font.h"

namespace oc::ui {

namespace {

// The USA menu overlay's own YES / NO of the overwrite question, by their menutest keys.
constexpr const char* kUsaYesKey = "prg:801F2D50";
constexpr const char* kUsaNoKey = "prg:801F2D54";

SavePrev preview_of(const save::SaveSlot& data, int slot, int block) {
  SavePrev preview;
  preview.used = true;
  preview.slot = slot;
  preview.block = block;
  preview.party = data.preview_party();
  preview.frames = data.playtime_frames();
  preview.gold = data.gold();
  preview.stars = data.stars_total();
  preview.scenario = data.progression();
  preview.flags = data.summary_flags();
  preview.corrupted = data.corrupted;
  return preview;
}

}  // namespace

std::u32string MainMenu::Impl::saved_leader(const save::SaveSlot& data, const std::map<int, std::u32string>& ext_names) {
  const int leader = data.party()[0];
  if (leader < 0) return {};
  return saved_name ? saved_name(data, ext_names, leader) : default_char_name(leader);
}

// Fills the save-grid boxes from the chosen card in the card's directory (block) order, or the page rows by file number.
void MainMenu::Impl::load_previews() {
  prev.fill({});
  page_prev.fill({});
  if (save_card == 0) {
    auto fill_file = [&](int display, int number) {
      if (!page) return;
      if (const save::OcSaves::File* file = page->file(number)) {
        SavePrev& row = page_prev[static_cast<size_t>(display)];
        row = preview_of(file->data, number, 0);
        row.leader = saved_leader(file->data, page->peek_ext(number, static_cast<u32>(lang)).names);
      }
    };
    if (quick_save_slot) {
      const save::OcSaves::File* auto_file = page ? page->file(0) : nullptr;
      const save::OcSaves::File* quick_file = page ? page->file(save::kOcQuickSave) : nullptr;
      quick_save_first = save_layout::quick_save_lists_first(
          auto_file ? auto_file->data.playtime_frames() : 0, auto_file != nullptr,
          quick_file ? quick_file->data.playtime_frames() : 0, quick_file != nullptr);
      fill_file(quick_save_first ? 1 : 0, 0);
      fill_file(quick_save_first ? 0 : 1, save::kOcQuickSave);
      for (int number = 1; number <= save::kOcFiles; ++number) fill_file(number + 1, number);
    } else {
      quick_save_first = false;
      for (int number = 0; number <= save::kOcFiles; ++number) fill_file(number, number);
    }
    return;
  }
  if (!save_dat) return;
  const save::MemCard* card = save_dat->card(save_card);
  if (!card) return;
  std::vector<save::SlotRef> refs = save::list_slots(*card);
  std::sort(refs.begin(), refs.end(), [](const save::SlotRef& lhs, const save::SlotRef& rhs) { return lhs.block < rhs.block; });
  size_t box = 0;
  for (const save::SlotRef& ref : refs) {
    if (box >= prev.size()) break;
    try {
      const save::SaveSlot data = save::read_slot(*card, ref.block);
      SavePrev& file = prev[box++];
      file = preview_of(data, ref.slot, ref.block);
      file.leader = preview_name ? preview_name(data) : std::u32string();
    } catch (const std::exception& error) {
      log::warn("menu: save slot {} unreadable: {}", ref.slot, error.what());
    }
  }
}

// The Save / Load dial sits at the top right of the 640-wide screen; its needle aims at the end of the entry's leader line. The hand
// texture is resampled in the 2.5 x 2.143 canvas ratio, so the aim is computed in canvas px with that ratio.
int MainMenu::Impl::save_list_angle(int sel) {
  namespace sl = save_layout;
  const int entry = std::clamp(sel, 0, 1);
  const float end_x = sl::kLeadBend[entry] + sl::kLeadDx, end_y = sl::kListY[entry] + sl::kLeadDy + sl::kLeadDrop;
  return hand_angle_toward((end_x - sl::kPivotX) * 2.0f, (end_y - sl::kPivotY) * (960.0f / 448.0f), 2.5f, 960.0f / 448.0f);
}

// Save / Load: phase 0 = the Save a File / Load a File choice (Save is greyed and unselectable when saving is blocked); phase 2 = the
// save choice (OpenCross / Slot 1 / Slot 2; starts on OpenCross when the page holds a file); phase 3 = "No save data in ..." (Load on
// an empty choice) or "Save data in Slot n is corrupted." (a picked load of a file that fails the checksum); confirm or 120 frames
// back to phase 0; phase 1 = the card's 2 x 8 box grid (card 1's box 0 is the auto-save, never
// a manual save target; up / down swap rows, boxes 7 and 8 stay) or the page's list (file 0 is its auto-save, never a manual save
// target; up / down one row, left / right one screen), with the overwrite confirmation on a used file; a picked used file loads at
// once. Cancel on the choice or the list returns to phase 0. The save-list-only mode (save_only) has no phase 0: Cancel on the choice closes the menu, on the list it
// returns to the choice.
void MainMenu::Impl::update_save(const Nav& nav) {
  if (save_phase == 0) {
    if ((nav.up || nav.down) && can_save) top_cur = 1 - top_cur, sfx(1);
    if (nav.cancel) {
      back_to_main(5);
      sfx(6);
    } else if (nav.ok) {
      if (top_cur == 0 && !can_save) {
        sfx(0x18);
        return;
      }
      load_mode = top_cur == 1;
      save_phase = 2;
      save_card = page && !page->empty() ? 0 : 1;
      save_confirm = false;
      msg.clear();
      sfx(8);
    }
    return;
  }
  if (save_phase == 2) {
    if (nav.up) save_card = (save_card + 2) % 3, sfx(1);
    if (nav.down) save_card = (save_card + 1) % 3, sfx(1);
    if (nav.cancel) {
      if (save_only) closed = true;
      else save_phase = 0;
      sfx(6);
    } else if (nav.ok) {
      sfx(8);
      load_previews();
      const bool any = save_card == 0 ? std::any_of(page_prev.begin(), page_prev.end(), [](const SavePrev& row) { return row.used; })
                                      : std::any_of(prev.begin(), prev.end(), [](const SavePrev& box) { return box.used; });
      if (load_mode && !any) {
        save_phase = 3;
        card_msg_corrupt = false;
        card_msg_start = frames;
        return;
      }
      save_phase = 1;
      if (save_card == 0) {
        // The page comes back where it was left this session (Save and Load apart). The first visit starts as the card grid: Load on
        // the first used row (the auto-save when it exists), Save on the first savable row (file 1).
        const PageMemory& memory = page_memory[load_mode ? 1 : 0];
        if (memory.cur >= 0) {
          page_cur = memory.cur;
          page_top = memory.top;
          return;
        }
        page_cur = quick_save_slot ? 2 : 1;
        if (load_mode) {
          page_cur = 0;
          const int last = save_layout::page_row_count(quick_save_slot) - 1;
          for (int row = 0; row <= last; ++row)
            if (page_prev[static_cast<size_t>(row)].used) {
              page_cur = row;
              break;
            }
        }
        page_top = std::clamp(page_cur - save_layout::kPageRows / 2, 0,
                              save_layout::page_row_count(quick_save_slot) - save_layout::kPageRows);
        return;
      }
      save_cur = save_card == 1 ? 0 : -1;
      if (load_mode) {
        load_cur = 0;
        for (int box = 0; box < 15; ++box)
          if (prev[static_cast<size_t>(box)].used) {
            load_cur = box;
            break;
          }
      }
    }
    return;
  }
  if (save_phase == 3) {
    if (nav.ok || frames - card_msg_start > 120) save_phase = 0;
    return;
  }
  if (save_phase == 4) return;
  if (save_confirm) {
    if (nav.up || nav.down || nav.left || nav.right) confirm_cur = 1 - confirm_cur, sfx(1);
    if (nav.cancel) save_confirm = false, sfx(6);
    else if (nav.ok) {
      save_confirm = false;
      if (confirm_cur == 0) {
        do_save();
      } else {
        sfx(6);
      }
    }
    return;
  }
  if (nav.cancel) {
    save_phase = save_only ? 2 : 0;
    msg.clear();
    sfx(6);
    return;
  }
  bool used = false;
  if (save_card == 0) {
    const int kCount = save_layout::page_row_count(quick_save_slot);
    const int before = page_cur;
    if (nav.up) page_cur = (page_cur + kCount - 1) % kCount;
    if (nav.down) page_cur = (page_cur + 1) % kCount;
    if (nav.left) page_cur = std::max(0, page_cur - save_layout::kPageRows);
    if (nav.right) page_cur = std::min(kCount - 1, page_cur + save_layout::kPageRows);
    if (page_cur != before) sfx(1);
    page_top = std::clamp(page_top, std::max(0, page_cur - save_layout::kPageRows + 1), page_cur);
    page_memory[load_mode ? 1 : 0] = {page_cur, page_top};
    if (!nav.ok) return;
    // The auto-save and Quick Save rows can only be loaded.
    const int file_no = save_layout::page_file_of_row(page_cur, quick_save_slot, quick_save_first);
    if (!load_mode && file_no <= 0) {
      sfx(0x18);
      return;
    }
    used = page_prev[static_cast<size_t>(page_cur)].used;
  } else {
    const int first_box = load_mode || save_card == 2 ? 0 : 1;
    int box = load_mode ? load_cur : save_cur + 1;
    if (nav.left) box = box - 1 >= first_box ? box - 1 : 14, sfx(1);
    if (nav.right) box = box + 1 <= 14 ? box + 1 : first_box, sfx(1);
    if (nav.up || nav.down) {
      if (box < 7) box += 8;
      else if (box >= 9) box -= 8;
      if (box < first_box) box = first_box;
      sfx(1);
    }
    if (load_mode) load_cur = box;
    else save_cur = box - 1;
    if (!nav.ok) return;
    used = prev[static_cast<size_t>(box)].used;
  }
  if (load_mode && !used) {
    sfx(0x18);
  } else if (load_mode) {
    do_load();
  } else if (used) {
    save_confirm = true;
    confirm_cur = 1;
    sfx(8);
  } else {
    do_save();
  }
}

// Load: the host picks the request up (take_load_request) after the menu closed and starts the slot like Continue does. A card file
// that fails the checksum loads nothing and shows the corrupted message.
void MainMenu::Impl::do_load() {
  const int page_last = save_layout::page_row_count(quick_save_slot) - 1;
  const SavePrev& file = save_card == 0 ? page_prev[static_cast<size_t>(std::clamp(page_cur, 0, page_last))]
                                        : prev[static_cast<size_t>(std::clamp(load_cur, 0, 14))];
  if (!file.used || (save_card == 0 ? !page : !save_dat)) {
    sfx(0x18);
    return;
  }
  if (file.corrupted) {
    save_phase = 3;
    card_msg_corrupt = true;
    card_msg_start = frames;
    sfx(8);
    return;
  }
  load_card = save_card;
  load_slot = file.slot;
  load_block = file.block;
  load_pending = true;
  closed = true;
  sfx(8);
}

// A written file shows the saving screen (the grid, the progress frame and `line`) for kSaveChimeDelay frames after the confirm; then
// effect 0x19 (mask 0x20) and effect 0x76 (mask 0x40) play together, as every load does (the music plays on), and the screen goes
// back to the Save / Load choice with its cursor kept (save_only: the save choice). No result message follows.
void MainMenu::Impl::begin_saving(const std::string& line) {
  save_phase = 4;
  msg = line;
  msg_frames = 0;
  chime_frames = kSaveChimeDelay;
}

void MainMenu::Impl::end_saving() {
  if (sfx_layer_fn) {
    sfx_layer_fn(0x19, 0x20);
    sfx_layer_fn(0x76, 0x40);
  }
  saving_file = -1;
  if (save_phase != 4) return;
  save_phase = save_only ? 2 : 0;
  msg.clear();
  if (save_card != 0) load_previews();
}

// Page: the cursor row's file (never the auto-save). Card: a used box overwrites its own file; an empty box makes a new file with the
// lowest unused number, 0 being card 1's auto-save. The language, battle counter and custom names go with it (ext_save.dat for the
// cards, the file itself for the page); a no-op without a host.
void MainMenu::Impl::do_save() {
  if (save_card == 0) {
    const int file_no = save_layout::page_file_of_row(page_cur, quick_save_slot, quick_save_first);
    if (!page || file_no < 1 || file_no > save::kOcFiles) {
      sfx(0x18);
      return;
    }
    try {
      page->write(file_no, gs->slot);
      saved = true;
      load_previews();
      begin_saving("Saving to OpenCross file " + save_layout::page_number(file_no) + "...");
    } catch (const std::exception& error) {
      log::warn("menu: OpenCross save {}: {}", file_no, error.what());
      sfx(0x18);
      say("Failed to save to OpenCross. Please try again.");
    }
    return;
  }
  const SavePrev& box = prev[static_cast<size_t>(std::clamp(save_cur + 1, 0, 14))];
  const bool auto_card = save_card == 1;
  const u32 failed = auto_card ? 0x801F3115 : 0x801F3116;
  std::array<bool, 15> taken{};
  taken[0] = auto_card;
  for (const SavePrev& other : prev)
    if (other.used && other.slot >= 0 && other.slot < 15) taken[static_cast<size_t>(other.slot)] = true;
  const int free_no = save_layout::saving_number(taken);
  const int slot_no = box.used ? box.slot : free_no;
  if (slot_no < 0 || (slot_no == 0 && auto_card)) {
    sfx(0x18);
    return;
  }
  save::MemCard* card = save_dat ? save_dat->card(save_card) : nullptr;
  if (!card) {
    sfx(0x18);
    say(menu_str(failed, ""));
    return;
  }
  try {
    const int block = save::write_slot(*card, slot_no, gs->slot);
    if (!block) {
      sfx(0x18);
      say(menu_str(failed, ""));
      return;
    }
    save_dat->write_ext(save_card, slot_no);
    if (!save_out.empty()) save_dat->save(save_out);
    saved = true;
    saving_file = free_no;
    begin_saving(menu_str(auto_card ? 0x801F2ECD : 0x801F2ECE, auto_card ? "Saving to Slot 1..." : "Saving to Slot 2..."));
  } catch (const std::exception&) {
    sfx(0x18);
    say(menu_str(failed, ""));
  }
}

// Save / Load list of the save screen: "Save" / "Load" (cmnmes セーブ / ロード) at the top right with leader lines, the dial and the
// needle at the 640-wide display's spots (save_layout). Save is dimmed while saving is blocked. Away from the Save / Load choice
// (target choice, grid, messages, saving) the whole list and dial draw at half brightness. Both art modes.
void MainMenu::Impl::save_dial() {
  namespace sl = save_layout;
  const float brightness = save_phase == 0 ? 1.0f : 0.5f;
  if (!texs.hd()) {
    if (Tex* deco = texs.mesh("deco", 0x800, 0x800, 0x808080, true))
      img_add = true, Img(deco, PX(sl::kPivotX + deco->ox), PY(sl::kPivotY + deco->oy), PX(deco->w), PY(deco->h), 0, 0, 1, 1, shade(kWhite, 0.25f * brightness)), img_add = false;
  } else if (Tex* deco = texs.load("hd/menu/menutim/menutim_02.png")) {
    Img(deco, PX(sl::kDialX), PY(sl::kDialY), PX(sl::kDialW), PY(sl::kDialH), 0, 0, 1, 1, shade(rgb(172, 172, 182), brightness));
  }
  Hand(sl::kPivotX, sl::kPivotY, hand_angle, brightness);
  const u32 line_colour = shade(rgb(200, 190, 190), brightness);
  const render::FaceId list_face = slot_face(mt_style(7, lang_index()).slot);
  // Played from the discs the leader lines (frame 3) sit at the dial's centre and the labels (frames 0x6A / 0x6B) 3 rows above it.
  if (!texs.hd()) {
    Sprite(3, sl::kPivotX, 0x89, shade(kWhite, brightness));
    for (int entry = 0; entry < 2; ++entry)
      Sprite(0x6A + entry, sl::kPivotX, 0x86,
             shade((entry == 0 && !can_save) ? ps1_colour(0x404040) : entry == top_cur ? ps1_colour(0x004E77) : kWhite, brightness));
  }
  for (int entry = 0; entry < (texs.hd() ? 2 : 0); ++entry) {
    const std::u32string label = capt(entry == 0 ? "\xE3\x82\xBB\xE3\x83\xBC\xE3\x83\x96" : "\xE3\x83\xAD\xE3\x83\xBC\xE3\x83\x89", entry == 0 ? "Save" : "Load");
    const u32 colour = shade((entry == 0 && !can_save) ? ps1_colour(0x404040) : entry == top_cur ? kSel : kText, brightness);
    HT(list_face, sl::kListX[entry], sl::kListY[entry], label, colour, sl::kListScale);
    const float y = sl::kListY[entry] + sl::kLeadDy, start_x = sl::kListX[entry] - 2.8f, bend_x = sl::kLeadBend[entry];
    rect(PX(start_x), PY(y) - 1.1f, PX(bend_x - start_x), 2.2f, line_colour);
    Seg(PX(bend_x), PY(y), PX(bend_x + sl::kLeadDx), PY(y + sl::kLeadDrop), 2.2f, line_colour);
  }
  if (save_locked)
    HT(list_face, sl::kListX[1] - 40.0f, sl::kListY[1] + 26.0f, U"Debug tools used this session", rgb(230, 170, 90), sl::kListScale * 0.62f);
}

const Tex* MainMenu::Impl::face_tex(int character) {
  if (character < 0 || character > 49) return nullptr;
  // Classic art + Ps1ResUi: cdrom/face/<stem>.tim (64 x 64; hd/face/1999 is its 4x redraw).
  if (ps1_screen())
    if (Tex* disc_face = texs.ps1("ps1:face" + std::to_string(character), [&] { return ps1::face(*vfs, character); })) return disc_face;
  const std::string set = face_set();
  auto [it, fresh] = face_files.try_emplace(set);
  if (fresh) {
    const std::string pre = "face/" + set + "/";
    for (const std::string& name : vfs->list("hd")) {
      if (name.rfind(pre, 0) != 0) continue;
      const std::string file = name.substr(pre.size());
      if (file.size() > 3 && std::isdigit(static_cast<unsigned char>(file[0])) && std::isdigit(static_cast<unsigned char>(file[1])) && file[2] == '_')
        it->second[(file[0] - '0') * 10 + (file[1] - '0')] = "hd/" + name;
    }
  }
  const auto found = it->second.find(character);
  return found == it->second.end() ? nullptr : texs.load(found->second);
}

// Face avatar: hd/face/<1999|2021>/NN_name.png in both art modes (folder by art mode); 64 x 64 art drawn at (x, y) size w x h canvas px.
void MainMenu::Impl::avatar(int character, float x, float y, float w, float h) {
  if (const Tex* tex = face_tex(character)) Img(tex, x, y, w, h);
}

// Location caption of a save (savetbl row save_layout::location_key), two lines split at the first newline.
std::pair<std::string, std::string> MainMenu::Impl::location_lines(u32 value) {
  std::string row = table_row("savetbl", save_layout::location_key(static_cast<int>(value)));
  std::string first_line = row, second_line;
  for (size_t pos; (pos = row.find('\r')) != std::string::npos;) row.erase(pos, 1);
  if (const size_t nl = row.find('\n'); nl != std::string::npos) first_line = row.substr(0, nl), second_line = row.substr(nl + 1);
  else first_line = row;
  return {trim(first_line), trim(second_line)};
}

// Label at ink (x, y) shrunk until it fits `maxw` PS1 px.
void MainMenu::Impl::HLfit(float x, float y, const std::u32string& str, float maxw, float sc) {
  const render::FaceId face_id = glyphs_ok(str) || face_kb == render::kNoFace ? face_gn : face_kb;
  text->prepare(face_id, str);
  while (sc > 0.18f && text->measure(face_id, str, sc) > PX(maxw)) sc -= 0.01f;
  HT(face_id, x, y, str, kText, sc);
}

// Slot icon of file number `file`: hd/menufaceicon/<set>/icon_NN.bmp.
const Tex* MainMenu::Impl::slot_icon(int file) {
  return texs.load(save_layout::slot_icon_path(face_set(), file));
}

// Save / Load screen (states 0 / 0x10 / 0x20 on the 640-wide display; layout: save_layout.h). No
// portrait strip, no title and no bottom bar here: the parchment, the Save / Load list with its dial, the slot grid (one fixed face icon
// per box, both art modes) or the OpenCross page's list, the detail frame of the cursor file and the message frame.
void MainMenu::Impl::build_save() {
  namespace sl = save_layout;
  const bool on_page = save_card == 0;
  // The grid / list shows in phase 1 and while saving (phase 4).
  const bool listed = save_phase == 1 || save_phase == 4;
  // Box index; box 0 is the auto-save entry. Page: the row = the file number.
  const int cursor = save_phase == 0 ? -1 : on_page ? page_cur : load_mode ? load_cur : save_cur + 1;
  // Played from the USA discs the texts are menu messages by number (one line of one, without its tab indent) and the overlay's words.
  const bool usa = !texs.hd() && !jp();
  const import::TextTable* usa_table = usa ? lt.table("menutest") : nullptr;
  auto usa_text = [&](const std::string& key) {
    const std::string* row = usa_table ? usa_table->get(key, lang) : nullptr;
    return row ? utf32(*row) : std::u32string();
  };
  auto mess = [&](int number) { return usa_text("mess:" + std::to_string(number)); };
  auto mess_line = [&](int number, int line) {
    const std::u32string text = mess(number);
    size_t start = 0;
    for (int i = 0; i < line && start < text.size(); ++i) {
      const size_t end = text.find(U'\n', start);
      start = end == std::u32string::npos ? text.size() : end + 1;
    }
    const size_t first = std::min(text.size(), text.find_first_not_of(U"\t ", start));
    return text.substr(first, text.find(U'\n', first) - first);
  };
  // Widescreen: list + dial right, slot grid left; the wide detail / message frames stay centred. The page's list takes the dial's place.
  if (!(on_page && listed) && !save_only) {
    group(Right);
    save_dial();
  }
  group(Centre);
  // State 0: only the list + dial and frame 0x55 with the description of the highlighted choice. The save choice and its "No save
  // data" message keep them and add frame 0x56: "Please choose a slot." and the lines OpenCross / Slot 1 / Slot 2 (save_layout
  // choice_y) with the pointer beside the current one. The save-list-only mode draws neither the list nor frame 0x55.
  if (!listed) {
    if (!save_only) {
      Frame(85, sl::kTopMsgX, sl::kTopMsgY);
      if (usa) {
        PT(sl::kUsaTopTextX, sl::kUsaTopTextY, mess(top_cur == 0 ? 38 : 39));
      } else {
        const std::u32string description = utf32(menu_str(top_cur == 0 ? 0x801F2BE0 : 0x801F2C18, top_cur == 0 ? "Save a File" : "Load a File"));
        HL(sl::kTopMsgInkX, sl::kTopMsgInkY, description, kText, sl::kMsgScale);
      }
    }
    if (save_phase == 0) return;
    Frame(86, sl::kMsgX, sl::kMsgY);
    auto line = [&](float x, float y, const std::string& str) { HLfit(x + 1.5f, y + 2.5f, utf32(str), sl::kMsgWidth, sl::kMsgScale); };
    if (save_phase == 3 && card_msg_corrupt) {
      line(146, 336, menu_str(save_card == 1 ? 0x801F2FF0 : 0x801F300C, save_card == 1 ? "Save data in Slot 1 is corrupted." : "Save data in Slot 2 is corrupted."));
      return;
    }
    if (save_phase == 3) {
      if (on_page) line(146, 336, "No save data in OpenCross.");
      else line(146, 336, menu_str(save_card == 1 ? 0x801F3181 : 0x801F3182, save_card == 1 ? "No save data in Slot 1." : "No save data in Slot 2."));
      return;
    }
    if (usa) {
      PT(sl::kUsaMsgTextX, sl::kUsaMsgTextY, mess_line(40, 0));
      PT(sl::kUsaChoiceX, sl::usa_choice_y(0), U"OpenCross");
      PT(sl::kUsaChoiceX, sl::usa_choice_y(1), mess_line(40, 1));
      PT(sl::kUsaChoiceX, sl::usa_choice_y(2), mess_line(40, 2));
      tri(sl::kUsaChoiceCursorX, sl::usa_choice_y(save_card), true);
      return;
    }
    line(146, 336, menu_str(0x801F2CA4, "Please choose a slot."));
    const import::Ps1Font* line_font = ps1_text() ? text->ps1_font(face_gn) : nullptr;
    const int font_line = line_font ? line_font->line_height() : 0;
    line(sl::kChoiceX, sl::choice_y(0, font_line), "OpenCross");
    line(sl::kChoiceX, sl::choice_y(1, font_line), menu_str(0x801F2CDC, "Slot 1"));
    line(sl::kChoiceX, sl::choice_y(2, font_line), menu_str(0x801F2CF8, "Slot 2"));
    tri(sl::kChoiceCursorX, sl::choice_y(save_card, font_line) + 1.0f, true);
    return;
  }
  const SavePrev cp = cursor < 0 ? SavePrev{} : on_page ? page_prev[static_cast<size_t>(cursor)] : prev[static_cast<size_t>(cursor)];
  if (on_page) {
    // ---- OpenCross page: frame 64 with the caption in its tab, kPageRows rows from page_top (save_layout.h)
    Frame(64, sl::kPageX, sl::kPageY);
    {
      text->prepare(face_gn, U"OpenCross");
      float scale = sl::kSlotCapScale;
      while (scale > 0.18f && text->measure(face_gn, U"OpenCross", scale) > PX(sl::kPageCapMaxW)) scale -= 0.01f;
      HT(face_gn, sl::kPageX + (sl::kSlotCapX - sl::kGridX), sl::caption_y(sl::kPageY, scale), U"OpenCross", kText, scale);
    }
    const u32 dim = rgb(140, 132, 132);
    const std::u32string empty_text = utf32(menu_str(0x801F2E78, "EMPTY"));
    auto face_of = [&](const std::u32string& str) { return glyphs_ok(str) || face_kb == render::kNoFace ? face_gn : face_kb; };
    // Leader (AUTO SAVE / QUICK SAVE captions) and first location line; one row scale for the whole page.
    const int page_last = sl::page_row_count(quick_save_slot) - 1;
    std::vector<std::pair<std::u32string, std::u32string>> labels(static_cast<size_t>(page_last + 1));
    float row_scale = sl::kRowScale;
    const float name_w = sl::kRowLocX - sl::kRowNameX - 4.0f;
    for (int display = 0; display <= page_last; ++display) {
      const SavePrev& row = page_prev[static_cast<size_t>(display)];
      if (!row.used) continue;
      const int file_no = sl::page_file_of_row(display, quick_save_slot, quick_save_first);
      std::u32string name = file_no == 0 ? utf32(sl::auto_save_caption(lang_index()))
                            : file_no == save::kOcQuickSave ? utf32(sl::quick_save_caption())
                                                           : row.leader;
      std::replace(name.begin(), name.end(), U'\n', U' ');
      labels[static_cast<size_t>(display)] = {std::move(name), sl::row_location(utf32(location_lines(row.scenario).first))};
      for (const std::u32string* str : {&labels[static_cast<size_t>(display)].first, &labels[static_cast<size_t>(display)].second}) {
        const render::FaceId face_id = face_of(*str);
        text->prepare(face_id, *str);
        const float width = str == &labels[static_cast<size_t>(display)].first ? name_w : sl::kRowLocW;
        while (row_scale > 0.18f && text->measure(face_id, *str, row_scale) > PX(width)) row_scale -= 0.01f;
      }
    }
    auto label = [&](float x, float y, const std::u32string& str, u32 colour) { HT(face_of(str), x, y, str, colour, row_scale); };
    for (int i = 0; i < sl::kPageRows; ++i) {
      const int number = page_top + i;
      if (number > page_last) break;
      const float y = sl::row_y(i);
      const SavePrev& row = page_prev[static_cast<size_t>(number)];
      const int file_no = sl::page_file_of_row(number, quick_save_slot, quick_save_first);
      const u32 colour = number == page_cur ? kSel : kText;
      if (number == page_cur) tri(sl::kRowCursorX, y - 1.5f, true);
      HL(sl::kRowNumX, y, utf32(sl::page_number(file_no)), colour, row_scale);
      if (!row.used) {
        HL(sl::kRowNameX, y, empty_text, number == page_cur ? kSel : dim, row_scale);
        continue;
      }
      label(sl::kRowNameX, y, labels[static_cast<size_t>(number)].first, colour);
      label(sl::kRowLocX, y, labels[static_cast<size_t>(number)].second, colour);
      HN(sl::kRowTimeRight, y, sl::playtime(row.frames), colour, row_scale);
      const u32 star_c = (row.flags & 1) ? sl::cleared_star_colour(colour) : colour;
      StarGlyph(sl::kRowStarX, y + sl::kRowStarDy, 0.55f, 0.0f, star_c);
      HT(face_kb != render::kNoFace ? face_kb : face_gn, sl::kRowStarsX, y, utf32(std::to_string(std::min(row.stars, 99))), star_c, row_scale);
    }
    if (page_top > 0) scroll_arrow(sl::kRowMarkX - 4.5f, sl::kRowY0 - 3.0f, true);
    if (page_top + sl::kPageRows <= page_last) scroll_arrow(sl::kRowMarkX - 4.5f, sl::row_y(sl::kPageRows - 1) + 10.0f, false);
    if (save_phase != 4) {
      Frame(84, sl::kDetailX, sl::kDetailY);
      // One size for every number: the widest caption's.
      const std::u32string caption = capt("File#", "File#") + utf32(sl::page_caption(sl::page_file_of_row(page_cur, quick_save_slot, quick_save_first)));
      float scale = sl::kFileCapScale;
      for (const char* widest : sl::kPageCaptionWidest) {
        const std::u32string str = capt("File#", "File#") + utf32(widest);
        text->prepare(face_gn, str);
        while (scale > 0.18f && text->measure(face_gn, str, scale) > PX(sl::kFileCapMaxW)) scale -= 0.01f;
      }
      text->prepare(face_gn, caption);
      if (texs.hd()) HT(face_gn, sl::kFileCapX, sl::caption_y(sl::kDetailY, scale), caption, kText, scale);
    }
  } else {
    group(Left);
    Frame(82 + save_card - 1, sl::kGridX, sl::kGridY);
    // Caption tab: cmnmes "slot" in bn.
    // Played from the discs the frames carry their own captions ("MEMORY CARD Slot N", "Block#", "Processing").
    if (texs.hd()) HT(face_gn, sl::kSlotCapX, sl::kSlotCapY, capt("slot", "Slot") + (save_card == 1 ? U" 1" : U" 2"), kText, sl::kSlotCapScale);
    group(Centre);
    if (save_phase != 4) Frame(84, sl::kDetailX, sl::kDetailY);
    // Caption tab (bn): "File#" + the number + 1 of the cursor box's FILE, parsed from the CHRONOnn name; an
    // empty box shows no number; "File#  1" = CHRONO00, the auto-save.
    if (cursor >= 0 && save_phase != 4 && texs.hd())
      HT(face_gn, sl::kFileCapX, sl::kFileCapY, capt("File#", "File#") + (cp.used ? utf32(sl::file_number(cp.slot)) : std::u32string()), kText,
         sl::kFileCapScale);
    if (cursor >= 0 && save_phase != 4 && !texs.hd() && cp.used) {
      const import::Ps1Font* disc_font = text->ps1_font(face_gn);
      const float number_x = sl::block_number_x(disc_font && (disc_font->build() == import::Ps1Font::Build::Usa || disc_font->build() == import::Ps1Font::Build::UsaMenu));
      const std::string number = padded_number(cp.slot + 1, 2);
      for (size_t i = 0; i < number.size(); ++i)
        if (number[i] != ' ') Sprite(21 + (number[i] - '0'), number_x + 8.0f * static_cast<float>(i), sl::kBlockNumY);
    }
    group(Left);
    // Boxes: no fill (the parchment shows); icon only when the box holds a file.
    int max_n = 0;
    for (const SavePrev& other : prev)
      if (other.used) max_n = std::max(max_n, other.slot + 1);
    // Classic art + Ps1ResUi: the PS1 box picture menutim.prd p<box>ic, texels 0..15 on the 32 x 32 box; else the face icon of
    // save_layout.h's box rule. The PS1 draws the file number + 1.
    auto box_picture = [&](float x, float y, int file_no, int icon) {
      Tex* p1 = ps1_screen() ? texs.ps1("ps1:icon" + std::to_string(file_no), [&] { return ps1::slot_icon(*vfs, file_no); }) : nullptr;
      if (p1) Img(p1, PX(x), PY(y), PX(sl::kBox), PY(sl::kBox), 0, 0, ps1::kSlotIconUv, ps1::kSlotIconUv);
      else if (const Tex* ic = slot_icon(icon)) Img(ic, PX(x), PY(y), PX(sl::kBox), PY(sl::kBox));
    };
    for (int box = 0; box < 15; ++box) {
      const float x = sl::box_x(box), y = sl::box_y(box);
      if (prev[static_cast<size_t>(box)].used) {
        const int file_no = prev[static_cast<size_t>(box)].slot;
        box_picture(x, y, file_no, sl::box_icon(box, file_no, cursor, max_n));
      }
      if (save_phase == 4 && box == cursor && saving_file >= 0) box_picture(x, y, saving_file, sl::saving_icon(cursor, saving_file, max_n));
      if (box == cursor) box_outline(PX(x - 1), PY(y - 1), PX(sl::kBox + 1), PY(sl::kBox + 1), 2, kWhite);
    }
    group(Centre);
  }
  // Saving: no detail panel; the progress frame (its bar stays empty: the write holds the screen until it is done), the saving line in
  // frame 0x55 and an empty frame 0x56 (USA discs, a card: the card's saving message and the do-not-remove warning in frame 0x56).
  if (save_phase == 4) {
    Frame(81, sl::kProgressX, sl::kProgressY);
    if (texs.hd())
      HT(face_gn, sl::kProgressX + sl::kProgressCapDx, sl::caption_y(sl::kProgressY, sl::kSlotCapScale), capt("process", "Progress"), kText, sl::kSlotCapScale);
    Frame(85, sl::kTopMsgX, sl::kTopMsgY);
    Frame(86, sl::kMsgX, sl::kMsgY);
    if (usa && !on_page) {
      PT(sl::kUsaTopTextX, sl::kUsaTopTextY, mess(save_card == 1 ? 47 : 48));
      PT(sl::kUsaMsgTextX, sl::kUsaMsgTextY, mess(43));
      return;
    }
    HLfit(sl::kTopMsgInkX, sl::kTopMsgInkY, utf32(msg), sl::kMsgWidth, sl::kMsgScale);
    return;
  }
  // message box (frame 0x56): "Please select a file." / the overwrite question / the result
  Frame(86, sl::kMsgX, sl::kMsgY);
  auto msg_line = [&](const std::u32string& str) { HLfit(sl::kMsgInkX, sl::kMsgInkY, str, sl::kMsgWidth, sl::kMsgScale); };
  if (save_confirm) {
    if (usa) PT(sl::kUsaMsgTextX, sl::kUsaMsgTextY, mess(49));
    else msg_line(utf32(menu_str(0x801F2EE0, "")));
    // Yes / No: frame 0x57 at (0x192, 0x150), cursor at (0x198, 0x160 + 0x16 row).
    Frame(87, 402, 336);
    if (usa) {
      PT(sl::kUsaYesNoX, sl::kUsaYesY, usa_text(kUsaYesKey));
      PT(sl::kUsaYesNoX, sl::kUsaNoY, usa_text(kUsaNoKey));
    } else {
      HL(434, 356, utf32(menu_str(0x801F2BD0, "Yes")), kText, sl::kMsgScale);
      HL(434, 378, utf32(menu_str(0x801F2BD8, "No")), kText, sl::kMsgScale);
    }
    tri(408, 352.0f + 22.0f * static_cast<float>(confirm_cur), true);
  } else if (!msg.empty()) {
    msg_line(utf32(msg));
  } else if (usa) {
    PT(sl::kUsaMsgTextX, sl::kUsaMsgTextY, mess(44));
  } else {
    msg_line(utf32(menu_str(0x801F2E08, "Please select a file.")));
  }
  // Detail panel of the cursor box: faces, name / AUTO SAVE, star + stars, Time, gold, location
  if (!cp.used) {
    if (usa && !on_page) PT(sl::kUsaEmptyX, sl::kUsaEmptyY, mess(46));
    else HL(sl::kFaceX + 7.0f, sl::kNameY, utf32(menu_str(0x801F2E78, "EMPTY")), kText, sl::kNameScale);
    return;
  }
  for (int i = 0; i < 3; ++i)
    if (cp.party[static_cast<size_t>(i)] <= save::kLastFace)
      avatar(cp.party[static_cast<size_t>(i)], PX(sl::kFaceX + sl::kFaceStep * static_cast<float>(i)), PY(sl::kFaceY), PX(sl::kFace), PY(sl::kFace));
  const std::u32string leader = cp.leader;
  // The auto-save FILES (card 1's CHRONO00, the page's file 0) show their caption wherever their box is.
  const bool quick_file = cp.slot == save::kOcQuickSave && save_card == 0;
  const bool auto_file = (cp.slot == 0 && save_card <= 1) || quick_file;
  const std::u32string name = quick_file ? utf32(sl::quick_save_caption()) : auto_file ? utf32(sl::auto_save_caption(lang_index())) : leader;
  const std::string stars = std::to_string(std::min(cp.stars, 99)), tb = sl::playtime(cp.frames);
  std::string gold = grouped_gold(cp.gold);
  gold.erase(0, gold.find_first_not_of(' '));
  const auto ln = location_lines(cp.scenario);
  if (!texs.hd()) {
    // Played from the discs both builds draw the detail as the load screen does: the name from (284, 246), the numbers as main-sheet
    // frames (the star (6) at (388, 250) and its count in big digits ending at x 414 on row 251, both yellow for a cleared save;
    // "Time" (36) at (437, 244) with the play time in small digits and ":" (35) from x 469; "G" (33) at (532, 258) with the gold
    // before it, "." (32) between the thousands, 8 px apart) and the location from (284, 268), its second line 19 below (JP: one line
    // from (284, 278)).
    PT(284, 246, name);
    const u32 star_colour = ps1_colour((cp.flags & 1) ? 0x108080 : 0x808080);
    Sprite(6, 388, 250, star_colour);
    float x = 414;
    for (auto it = stars.rbegin(); it != stars.rend(); ++it, x -= 12) Sprite(9 + (*it - '0'), x, 251, star_colour);
    Sprite(36, 437, 244);
    x = 469;
    for (char ch : tb) Sprite(ch == ':' ? 35 : 21 + (ch - '0'), x, 244), x += 8;
    x = 532;
    Sprite(33, x, 258);
    for (auto it = gold.rbegin(); it != gold.rend(); ++it) Sprite(*it == ',' ? 32 : 21 + (*it - '0'), x -= 8, 258);
    const float location_y = jp() ? 278.0f : 268.0f;
    PT(284, location_y, utf32(ln.first));
    PT(284, location_y + 19.0f, utf32(ln.second));
    return;
  }
  {
    // Name / auto-save caption: style 0x83 / 0xB7, shrink to 97, two lines for the auto-save outside EN / JP (save_layout.h name_fit).
    const int ds = jp() ? font::kKb : font::kBn;
    fonts.prepare(ds, name);
    const sl::NameFit nf = sl::name_fit(fonts.measure(ds, name, 0.35f), auto_file, lang_index());
    size_t line_start = 0;
    for (int line = 0;; ++line) {
      const size_t line_end = name.find(U'\n', line_start);
      HL(sl::kNameX, sl::kNameY + (nf.dy + nf.pitch * static_cast<float>(line)) * (448.0f / 960.0f),
         name.substr(line_start, line_end == std::u32string::npos ? line_end : line_end - line_start), kText, sl::kNameScale * nf.mul);
      if (line_end == std::u32string::npos) break;
      line_start = line_end + 1;
    }
  }
  // Detail frame at (0x54, 0xE6); frame 6 at (+0x130, +0x14). Star print: x - 2, style 0x10004 (slot 0, mul 0.625,
  // mode 4), y + 1 (instead of + 2).
  // The star sprite and count use colour 0x8080 | (flag bit 0 ? 0x100000 : 0x800000): a cleared save's stars are yellow.
  const u32 star_c = (cp.flags & 1) ? sl::cleared_star_colour(kText) : kText;
  StarGlyph(sl::kStarX, sl::kStarY, 0.625f, 0.0f, star_c);
  HT(face_kb != render::kNoFace ? face_kb : face_gn, sl::kStarsX, sl::kStarsY, utf32(stars), star_c, sl::kNumScale);
  HL(sl::kTimeLabelX, sl::kTimeLabelY, utf32(cm("PLAY")), kText, sl::kSmallScale);
  HN(sl::kTimeRight, sl::kTimeY, tb, kText, sl::kNumScale);
  HN(sl::kGoldRight, sl::kGoldY, gold, kText, sl::kNumScale);
  HL(sl::kGoldUnitX, sl::kGoldY, U"G", kText, sl::kGoldUnitScale);
  if (!ln.first.empty()) HLfit(sl::kLocX, ps1_text() ? sl::kLocY1Ps1 : sl::kLocY1, utf32(ln.first), 250, sl::kLocScale);
  if (!ln.second.empty()) HLfit(sl::kLocX, ps1_text() ? sl::kLocY2Ps1 : sl::kLocY2, utf32(ln.second), 250, sl::kLocScale);
}

}  // namespace oc::ui
