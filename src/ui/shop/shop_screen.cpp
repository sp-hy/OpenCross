#include "ui/shop/shop_screen.h"
#include "render/camera.h"

#include <SDL3/SDL_gamepad.h>

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <format>
#include <map>
#include <utility>

#include "core/element_icon.h"
#include "core/log.h"
#include "data/char_name.h"
#include "data/table_rows.h"
#include "data/tables.h"
#include "platform/config.h"
#include "platform/keymap.h"
#include "platform/pad_remap.h"
#include "render/element_icon_draw.h"
#include "ui/lowres.h"
#include "ui/menu/menu_common.h"
#include "ui/menu/ps1_art.h"
#include "ui/ps1_font.h"
#include "ui/scroll_text.h"

namespace oc::ui {

using namespace menudraw;

namespace {

const u32 kText = rgb(240, 240, 240), kGold = rgb(255, 214, 102);
constexpr int kPickWait = 30;
constexpr int kRefuseTicks = 60;

struct Nav {
  bool up = false, down = false, left = false, right = false, ok = false, cancel = false;
  // ok_rep: Circle with auto-repeat (the first press, then every repeat while held).
  bool ok_rep = false;
  // page: the item key / pad Square (the gear compare panel's next page).
  bool page = false;
  // The party strip's scroll: -1 a row up (L2), 1 a row down (R2).
  int strip_step = 0;
};

// One drawing command of the frame: a rectangle, an image, or a text drawn through FontSet in a font slot at canvas (x, y).
struct Cmd {
  // Icon: an element colour icon centred on (x, y), w canvas units wide; `icon` is its colour index.
  enum Kind : u8 { Rect, Img, Text, Icon } kind = Rect;
  render::TexRef set = {};
  float x = 0, y = 0, w = 0, h = 0, u0 = 0, v0 = 0, u1 = 1, v1 = 1;
  int icon = 0;
  u32 color = kWhite;
  std::u32string text;
  float scale = 1;
  int slot = -1;
  font::Ink ink;
  int align = 0;
  // Added to the picture (the PS1's B + F semi-transparency) instead of alpha-blended.
  bool add = false;
};

enum class Operation { None, Buy, SellElement, Forge, Break, SellGear };
enum class Stage { Top, Category, List, Quantity, Confirm, Pick };

}  // namespace

// ================================================================================================================
struct ShopScreen::Impl {
  int first_forged = 0;
  int forged_count = 0;
  // ---- services
  render::GpuContext* ctx = nullptr;
  const vfs::Vfs* vfs = nullptr;
  render::SpriteBatch* sprites = nullptr;
  render::TextBatch* text = nullptr;
  const data::GameTables* tables = nullptr;
  const MenuRules* rules = nullptr;
  import::Lang lang = import::Lang::En;
  import::LangTables lang_tables;
  // Font slots in the current art mode: the shop list's styles pick bn_70 (slot 4; JP kb_70 slot 0), kb_70 for numbers and ik_70
  // (slot 9) for JP style 7; large_ files in HD art, small_ in original art. Nothing draws the PS1 1-bit font.
  font::FontSet fonts;
  TexCache texs;
  Tex* skin = nullptr;
  Tex* cursor_tex = nullptr;
  // Classic art + [Video] Ps1ResUi: the shop rendered at the original menu's display size.
  LowRes lowres;
  bool ready = false;
  std::function<void(int)> sfx_fn;
  shop::ShopData shop_data;

  // ---- state
  GameState* gs = nullptr;
  ArtMode mode = ArtMode::Hd;
  ShopKind kind = ShopKind::Element;
  int shop_id = 0;
  bool closed = true;
  Stage stage = Stage::Top;
  Operation operation = Operation::None;
  int top_cur = 0, cat_cur = 0, category = 0;
  // ids: list entries (item / element ids). conf_cur: 0 Yes, 1 No.
  std::vector<int> ids;
  int cur = 0, scroll = 0;
  int qty = 1, qty_max = 1;
  int conf_cur = 1;
  // Element Sell past the bag count: per position the character (GameState::roster_at), the copies it
  // still has placed and the copies picked; the cursor over a page of 44 positions (two columns of 22; left / right past a column
  // turns the page when there is more than one) or the Confirm cell, and the frames since the picker opened (the list answers after 30).
  static constexpr int kPickColumn = save::kNumChars / 2, kPickPage = save::kNumChars;
  struct Pick {
    std::vector<int> who, placed, taken;
    int cursor = 0, wait = 0;
    bool on_confirm = false;
    int pages() const { return std::max(1, (static_cast<int>(who.size()) + kPickPage - 1) / kPickPage); }
    int at(int position) const { return position < static_cast<int>(who.size()) ? who[static_cast<size_t>(position)] : -1; }
    int taken_total() const {
      int total = 0;
      for (int count : taken) total += count;
      return total;
    }
    int placed_total() const {
      int total = 0;
      for (int count : placed) total += count;
      return total;
    }
  } pick;
  // Trading post: its own three-stage loop (greeting, goods list, Element offer) over the shop's trade.bin row. The goods and offer
  // lists prepare one row string per frame (`prepared`) and refuse input until every row is ready.
  struct Trade {
    // stage: 0 greeting, 1 goods list ("Exchange Rate"), 2 Element offer.
    // elements: offer list (192 entries, 0 = none); element_rows: listed offer rows (at least 11);
    // offered: offered copies per offer-list index.
    // offer_cur: offer cursor row 0..10, kept between visits; offer_top: offer list scroll.
    // scroll_dir: after a scroll 1 = up (prepare row 0), 2 = down (row 10), until the preparation ends.
    // yes_no: 0 Yes, 1 No; confirm_frames: frames since the confirmation opened (Circle needs more than 30).
    int stage = 0;
    shop::TradeRow row;
    std::vector<int> elements;
    int element_rows = 0;
    std::vector<int> offered;
    int goods_cur = 0;
    int offer_cur = 0;
    int offer_top = 0;
    int prepared = 0;
    int scroll_dir = 0;
    bool confirm = false;
    int yes_no = 0;
    int confirm_frames = 0;
  } trade;
  std::string msg;
  u32 msg_col = kGold;
  int msg_frames = 0;
  int refuse_ticks = 0;
  int frames = 0;
  // Compass needle of the element shop / smith top lists: eased once per frame toward the table angle of the selection (needle_tick).
  struct Needle {
    int angle = 0, settled = 0, step = 0;
    bool ticked = false;
  } needle;
  static constexpr int kNeedleAng[3] = {-960, -1100, -1248};
  NeedleTexture needle_tex;
  // Auto-repeat state for: up, down, left, right, Circle.
  DirectionRepeat<5> repeat;
  // [Enhancements] EquipCompare: the panel's page of the highlighted piece (`item`; another piece starts again at page 0). kb_mode: the
  // last input came from the keyboard, so the page button shows its key cap instead of the pad glyph.
  struct Compare {
    bool on = false;
    int item = 0, page = 0;
  } compare;
  bool kb_mode = false;
  // Detail panel tweaks: the info panels' description box (one at a time), scrolled by line.
  DescriptionOptions desc;
  ScrollText desc_text;
  ScrollKeys scroll_keys;

  // ---- drawing
  float zoom = 1, ox = 0, oy = 0;
  std::vector<Cmd> cmds;
  // [Video] Widescreen: the backdrop covers `reach` canvas units beyond each side of the 4:3 canvas (the window's widened frame, from
  // canvas_cols layer columns). [Video] WideHud: every primitive adds the current group's shift, the lists and the footer `spread`
  // canvas units to the left (Left), the info panels, prompts and the dial as far to the right (Right), the backdrop none (Centre).
  enum Group { Left = -1, Right = 1, Centre = 2 };
  float canvas_cols = 0, layout_cols = 0, reach = 0, spread = 0, group_dx = 0;
  void group(Group which) { group_dx = which == Left ? -spread : which == Right ? spread : 0.0f; }

  // ===================================================== setup
  // The PS1-resolution pass runs in every art mode (ps1_menus()); the PS1 disc textures replace the HD files in classic art only.
  bool ps1_on() const { return mode == ArtMode::Original && ps1_menus(); }
  Tex* ps1_tile() {
    return texs.ps1("ps1:tile", [&] { return ps1::parchment(*vfs); });
  }

  bool init(render::GpuContext& context, const vfs::Vfs& files, render::SpriteBatch& sprite_batch, render::TextBatch& text_batch,
            const data::GameTables& game_tables, import::Lang language) {
    ctx = &context;
    vfs = &files;
    sprites = &sprite_batch;
    text = &text_batch;
    tables = &game_tables;
    lang = language;
    lang_tables.init(&files);
    shop_data = shop::ShopData::from_tables(game_tables);
    if (!shop_data.load_waa_shop(files)) log::warn("shop: waa_shop.bin missing; the smiths have no stock");
    if (!texs.init(context, files, sprite_batch, "shop")) return false;
    lowres.init(context, sprite_batch);
    fonts.init(files, text_batch, true);
    fonts.set_classic(mode == ArtMode::Original);
    if (texs.hd()) {
      skin = texs.load("hd/window/w01.png");
      cursor_tex = texs.load("hd/menu/menutest_cur.png");
    }
    ready = fonts.face(font::kBn, false) != render::kNoFace;
    if (!ready) log::error("shop: no usable font");
    return ready;
  }

  void shutdown() {
    texs.shutdown();
    skin = cursor_tex = nullptr;
    lowres.shutdown();
    ctx = nullptr;
  }

  // ===================================================== names
  std::u32string item_name(int id) {
    if (id <= 0) return utf32("-");
    std::u32string name = lang_tables.item_name(id, lang);
    return name.empty() ? utf32(tables->item_name(id)) : name;
  }
  std::u32string element_name(int id) {
    if (const std::string* name = lang_tables.sysmes((0x17u << 16) | static_cast<u32>(id), lang); name && !name->empty()) return utf32(data::tech_label(id, *name));
    return utf32(tables->element_name(id));
  }
  const std::map<int, std::u32string>* custom_names = nullptr;
  std::u32string char_name(int character) {
    const int body = data::character_body(gs->slot.chars[static_cast<size_t>(character)].model_id, [this](int var) { return gs->slot.var(var); });
    return data::character_name(character, body, data::NameContext::Menu, false, {custom_names, &lang_tables, lang});
  }
  void sfx(int id) {
    if (sfx_fn) sfx_fn(id);
  }
  void say(const std::string& message_text, u32 colour = kGold, int hold_frames = 150) {
    msg = message_text;
    msg_col = colour;
    msg_frames = hold_frames;
  }

  // ===================================================== input
  Nav poll(const platform::Input& in) {
    Nav nav;
    using platform::Action;
    auto key_down = [&](Action action) { return platform::action_down(in, action); };
    auto key_pressed = [&](Action action) { return platform::action_pressed(in, action); };
    auto pad_down = [&](int button) { return in.pad_down[static_cast<size_t>(button)]; };
    auto pad_pressed = [&](int button) { return in.pad_pressed[static_cast<size_t>(button)]; };
    const bool down[5] = {key_down(Action::Up) || pad_down(SDL_GAMEPAD_BUTTON_DPAD_UP),
                          key_down(Action::Down) || pad_down(SDL_GAMEPAD_BUTTON_DPAD_DOWN),
                          key_down(Action::Left) || pad_down(SDL_GAMEPAD_BUTTON_DPAD_LEFT),
                          key_down(Action::Right) || pad_down(SDL_GAMEPAD_BUTTON_DPAD_RIGHT),
                          key_down(Action::Ok) || pad_down(SDL_GAMEPAD_BUTTON_SOUTH)};
    bool fire[5]{};
    repeat.poll(down, fire);
    nav.up = fire[0], nav.down = fire[1], nav.left = fire[2], nav.right = fire[3];
    nav.ok = key_pressed(Action::Ok) || pad_pressed(SDL_GAMEPAD_BUTTON_SOUTH);
    nav.cancel = key_pressed(Action::Cancel) || pad_pressed(SDL_GAMEPAD_BUTTON_EAST);
    nav.ok_rep = nav.ok || fire[4];
    nav.page = key_pressed(Action::Item) || pad_pressed(SDL_GAMEPAD_BUTTON_WEST);
    bool any_pad = false, any_key = false;
    for (bool pressed : in.pad_pressed) any_pad = any_pad || pressed;
    for (bool pressed : in.key_pressed) any_key = any_key || pressed;
    if (any_pad) kb_mode = false;
    if (any_key) kb_mode = true;
    // L2 / R2: the speed keys or the pad's triggers, one row per press.
    const bool l2 = key_down(Action::SlowSpeed) || (in.pad_connected && in.pad_axis[SDL_GAMEPAD_AXIS_LEFT_TRIGGER] >= 0.5f);
    const bool r2 = key_down(Action::FastSpeed) || (in.pad_connected && in.pad_axis[SDL_GAMEPAD_AXIS_RIGHT_TRIGGER] >= 0.5f);
    nav.strip_step = (r2 && !strip_r2_held ? 1 : 0) - (l2 && !strip_l2_held ? 1 : 0);
    strip_l2_held = l2, strip_r2_held = r2;
    return nav;
  }

  // ===================================================== flow
  void open(GameState& game_state, ShopKind shop_kind, int id) {
    gs = &game_state;
    kind = shop_kind;
    shop_id = id;
    closed = false;
    desc_text = ScrollText{};
    stage = Stage::Top;
    operation = Operation::None;
    top_cur = cat_cur = category = 0;
    needle = Needle{};
    needle_tex.reset();
    msg.clear();
    msg_frames = 0;
    refuse_ticks = 0;
    frames = 0;
    repeat.reset();
    if (kind == ShopKind::Trading) trade_open();
  }

  // Rebuilds `ids` for the current operation; the Cheats tab can widen the buy and forge lists to every element / piece of gear.
  void build_list() {
    ids.clear();
    switch (operation) {
      case Operation::None: break;
      case Operation::Buy:
        ids = shop_data.element_row(shop_id);
        if (platform::cheats().shop_all_elements) ids = shop::element_row_all(*gs, std::move(ids));
        break;
      case Operation::SellElement: ids = shop::element_sell_list(*gs); break;
      case Operation::Forge:
        ids = platform::cheats().shop_all_weapons ? shop::forge_list_all(*gs, shop_data, shop_id, category) : shop::forge_list(*gs, shop_data, shop_id, category);
        break;
      case Operation::Break: ids = shop::breakdown_list(*gs, category); break;
      case Operation::SellGear: ids = shop::gear_sell_list(*gs, category); break;
    }
    cur = std::min(cur, std::max(0, list_size() - 1));
    fix_scroll();
  }
  int list_size() const { return static_cast<int>(ids.size()); }
  void fix_scroll() {
    if (cur < scroll) scroll = cur;
    if (cur >= scroll + kVisibleRows) scroll = cur - kVisibleRows + 1;
    scroll = std::max(0, std::min(scroll, std::max(0, list_size() - kVisibleRows)));
  }
  void move_cursor(int& cursor, int count, int step) {
    if (count <= 0) return;
    cursor = (cursor + step + count) % count;
    sfx(1);
  }

  // Needle easing of the retail shops: a settled selection sits at its exact table angle; while the selection differs from the settled
  // one, angle += ((target - angle) / 10) * step (integer division) with step counting 0..10 once per frame, so the needle covers
  // 10 %, 20 % ... of the remaining way and lands exactly on the 11th frame, when the selection settles.
  void needle_tick(int sel) {
    sel = std::clamp(sel, 0, 2);
    const int target = kNeedleAng[sel];
    needle.ticked = true;
    if (sel == needle.settled) {
      needle.angle = target;
      return;
    }
    needle.angle += ((target - needle.angle) / 10) * needle.step;
    if (needle.step < 10) ++needle.step;
    else needle.step = 0, needle.settled = sel;
  }

  // `ticks` = 60 Hz sim ticks: the retail shop loop runs once per vsync, so the animations count ticks, not rendered frames.
  void update(const platform::Input& in, int ticks) {
    if (closed || !gs || !ready) return;
    frames += std::max(ticks, 0);
    if (msg_frames > 0 && --msg_frames == 0) msg.clear();
    const Nav nav = poll(in);
    // The right stick / ScrollUp / ScrollDown scroll the forge's party strip while it scrolls (with L2 / R2), else the description box.
    const bool strip = strip_scrolls();
    int strip_step = nav.strip_step;
    if (desc.enabled || strip) {
      scroll_keys.poll(in);
      if (strip) strip_step += scroll_keys.step;
      else desc_text.move(scroll_keys.step);
    }
    if (strip_step != 0 && strip) {
      const int before = strip_top;
      strip_top = std::clamp(strip_top + strip_step, 0, std::max(0, strip_rows() - kStripRows));
      if (strip_top != before) sfx(1);
    }
    if (refuse_ticks > 0) {
      refuse_ticks -= std::max(ticks, 0);
      return;
    }
    if (kind == ShopKind::Trading) return trade_update(nav);
    if (stage == Stage::Top || stage == Stage::Category) needle_tick(stage == Stage::Category && kind == ShopKind::Smith ? cat_cur : top_cur);
    switch (stage) {
      case Stage::Top: update_top(nav); break;
      case Stage::Category: update_category(nav); break;
      case Stage::List: update_list(nav); break;
      case Stage::Quantity: update_quantity(nav); break;
      case Stage::Confirm: update_confirm(nav); break;
      case Stage::Pick: update_pick(nav); break;
    }
  }

  int top_count() const { return kind == ShopKind::Element ? 2 : 3; }

  void update_top(const Nav& nav) {
    if (nav.up) move_cursor(top_cur, top_count(), -1);
    if (nav.down) move_cursor(top_cur, top_count(), 1);
    if (nav.cancel) {
      sfx(6);
      closed = true;
    } else if (nav.ok) {
      sfx(8);
      cur = scroll = 0;
      if (kind == ShopKind::Element) {
        operation = top_cur == 0 ? Operation::Buy : Operation::SellElement;
        build_list();
        if (ids.empty()) return deny("");
        stage = Stage::List;
      } else {
        operation = top_cur == 0 ? Operation::Forge : top_cur == 1 ? Operation::Break : Operation::SellGear;
        stage = Stage::Category;
      }
    }
  }

  void update_category(const Nav& nav) {
    if (nav.up) move_cursor(cat_cur, 3, -1);
    if (nav.down) move_cursor(cat_cur, 3, 1);
    if (nav.cancel) {
      sfx(6);
      stage = Stage::Top;
      operation = Operation::None;
    } else if (nav.ok) {
      category = cat_cur;
      cur = scroll = 0;
      build_list();
      if (ids.empty()) {
        sfx(0x18);
        return deny("");
      }
      sfx(8);
      stage = Stage::List;
    }
  }

  void update_list(const Nav& nav) {
    const int count = list_size();
    if (nav.up) move_cursor(cur, count, -1), fix_scroll();
    if (nav.down) move_cursor(cur, count, 1), fix_scroll();
    if (nav.page && kind == ShopKind::Smith && count > 0) page_compare(ids[static_cast<size_t>(cur)]);
    if (nav.cancel) {
      sfx(6);
      msg.clear();
      stage = kind == ShopKind::Smith ? Stage::Category : Stage::Top;
      return;
    }
    if (!nav.ok || count == 0) return;
    const int id = ids[static_cast<size_t>(cur)];
    switch (operation) {
      case Operation::None: break;
      case Operation::Buy:
        if (static_cast<u32>(shop::element_price(*gs, id)) > gs->gold()) return deny("");
        qty_max = shop::element_buy_max(*gs, id);
        if (qty_max < 1) return deny("");
        start_quantity();
        break;
      case Operation::SellElement:
        qty_max = shop::element_sell_max(*gs, id);
        start_quantity();
        break;
      case Operation::Forge: {
        const shop::Res result = shop::can_forge(*gs, id, platform::cheats().no_craft_cost);
        if (result == shop::Res::ShortMaterials) return refuse(ss(0x801DF8FDu + static_cast<u32>(std::clamp(category, 0, 2))), 8);
        if (result == shop::Res::NoGold) return refuse(ss(0x801DF914), 8);
        if (result != shop::Res::Ok) return deny("");
        start_confirm();
        break;
      }
      case Operation::Break:
        if (gs->item_count(id) < 1) return refuse(ss(0x801DF985), 8);
        start_confirm();
        break;
      case Operation::SellGear:
        if (gs->item_count(id) < 1) return refuse(ss(0x801DF9E5), 0x18);
        qty_max = gs->item_count(id);
        start_quantity();
        break;
    }
  }
  // The compare panel's page for `item`: another piece than the one paged last starts at page 0.
  int& compare_page(int item) {
    if (item != compare.item) compare.item = item, compare.page = 0;
    return compare.page;
  }
  // The page button: the next page of three characters, after the last one the party's page again.
  void page_compare(int item) {
    if (!compare.on || !shop::is_gear(*gs, item)) return;
    const int pages = (static_cast<int>(shop::compare_order(*gs, item).size()) + 2) / 3;
    if (pages < 2) return;
    int& page = compare_page(item);
    page = (page + 1) % pages;
    sfx(1);
  }
  void deny(const std::string& message_text) {
    sfx(0x18);
    if (!message_text.empty()) say(message_text, kText);
  }
  // A smith list refusal (short of materials or gold, a worn-only piece): the message stands for 60 ticks and the shop takes no
  // input meanwhile. Forge and break down confirm the press (sfx 8), the sale refuses it (sfx 0x18).
  void refuse(const std::string& message_text, int sound) {
    sfx(sound);
    say(message_text, kText, kRefuseTicks);
    refuse_ticks = kRefuseTicks;
  }
  void start_quantity() {
    sfx(8);
    qty = 1;
    msg.clear();
    stage = Stage::Quantity;
  }
  void start_confirm() {
    sfx(8);
    conf_cur = 1;
    msg.clear();
    stage = Stage::Confirm;
  }

  void update_quantity(const Nav& nav) {
    if (nav.right) qty += 1, sfx(1);
    if (nav.left) qty -= 1, sfx(1);
    if (nav.up) qty += 10, sfx(1);
    if (nav.down) qty -= 10, sfx(1);
    qty = std::max(1, qty);
    const int id = ids[static_cast<size_t>(cur)];
    if (qty > qty_max) {
      qty = qty_max;
      if (operation == Operation::SellElement && shop::party_copies(*gs, id) > 0) return start_pick(id);
    }
    if (nav.cancel) {
      sfx(6);
      stage = Stage::List;
      return;
    }
    if (!nav.ok) return;
    shop::Res result = shop::Res::NoStock;
    if (operation == Operation::Buy) result = shop::buy_element(*gs, id, qty);
    else if (operation == Operation::SellElement) result = shop::sell_element(*gs, id, qty);
    else if (operation == Operation::SellGear) result = shop::sell_gear(*gs, id, qty);
    if (result != shop::Res::Ok) {
      stage = Stage::List;
      return deny(result_text(result));
    }
    sfx(5);
    thank();
    if (operation == Operation::SellElement) cur = scroll = 0;
    after_change();
  }

  // After a buy or an element sale. Played from the discs no thank-you line follows: the overlay prepares it but never draws it.
  void thank() {
    if (texs.hd()) say(ss(0x801DF4A4), kText);
  }

  void start_pick(int id) {
    pick.who.clear();
    for (int row = 0; row < gs->roster_rows(); ++row) pick.who.push_back(gs->roster_at(row));
    pick.placed.clear();
    for (const int character : pick.who) pick.placed.push_back(gs->available(character) ? shop::placed_copies(*gs, character, id) : 0);
    pick.taken.assign(pick.who.size(), 0);
    pick.cursor = 0;
    pick.wait = 0;
    pick.on_confirm = false;
    stage = Stage::Pick;
  }

  void update_pick(const Nav& nav) {
    if (nav.cancel) {
      sfx(6);
      stage = Stage::List;
      return;
    }
    if (pick.wait <= kPickWait) {
      ++pick.wait;
      return;
    }
    const int id = ids[static_cast<size_t>(cur)];
    const int page = pick.cursor / kPickPage, place = pick.cursor % kPickPage;
    if (!pick.on_confirm) {
      const size_t member = static_cast<size_t>(pick.cursor);
      if (nav.ok_rep && gs->available(pick.at(pick.cursor)) && pick.placed[member] > 0) {
        --pick.placed[member];
        ++pick.taken[member];
        sfx(8);
      }
      if (nav.up) {
        if (place == 0 || place == kPickColumn) pick.on_confirm = true;
        else --pick.cursor;
        sfx(1);
      }
      if (nav.down) {
        if (place == kPickColumn - 1 || place == kPickPage - 1) pick.on_confirm = true;
        else ++pick.cursor;
        sfx(1);
      }
      if (nav.left || nav.right) {
        const bool right_column = place >= kPickColumn, turn = pick.pages() > 1 && (nav.right == right_column);
        const int to_page = !turn ? page : (page + (nav.right ? 1 : pick.pages() - 1)) % pick.pages();
        pick.cursor = to_page * kPickPage + (right_column ? place - kPickColumn : place + kPickColumn);
        sfx(1);
      }
      return;
    }
    if (nav.ok) {
      std::vector<int> taken_by_id;
      for (size_t position = 0; position < pick.who.size(); ++position)
        if (pick.taken[position] > 0) {
          const size_t character = static_cast<size_t>(pick.who[position]);
          taken_by_id.resize(std::max(taken_by_id.size(), character + 1), 0);
          taken_by_id[character] = pick.taken[position];
        }
      const shop::Res result = shop::sell_element(*gs, id, qty, taken_by_id);
      if (result != shop::Res::Ok) {
        stage = Stage::List;
        return deny(result_text(result));
      }
      sfx(5);
      thank();
      cur = scroll = 0;
      after_change();
      return;
    }
    if (nav.up) pick.cursor = page * kPickPage + kPickPage - 1, pick.on_confirm = false, sfx(1);
    if (nav.down) pick.cursor = page * kPickPage, pick.on_confirm = false, sfx(1);
  }

  // The stock changed: rebuild the list and fall back to the menu above when nothing is left.
  void after_change() {
    build_list();
    stage = Stage::List;
    if (ids.empty()) {
      stage = kind == ShopKind::Smith ? Stage::Category : Stage::Top;
      cur = scroll = 0;
    }
  }

  std::string result_text(shop::Res result) {
    return result == shop::Res::NoGold ? ss(0x801DF914) : result == shop::Res::Equipped ? ss(0x801DF985) : std::string();
  }

  void update_confirm(const Nav& nav) {
    if (nav.left || nav.right || nav.up || nav.down) conf_cur ^= 1, sfx(1);
    if (nav.cancel || (nav.ok && conf_cur == 1)) {
      sfx(6);
      stage = Stage::List;
      return;
    }
    if (!nav.ok) return;
    const int id = ids[static_cast<size_t>(cur)];
    shop::Res result = shop::Res::NoRecipe;
    int gain = 0;
    const bool first_copy = gs->item_count(id) == 0;
    if (operation == Operation::Forge) result = shop::forge(*gs, id, platform::cheats().no_craft_cost);
    else if (operation == Operation::Break) result = shop::breakdown(*gs, id, &gain);
    if (result != shop::Res::Ok) {
      stage = Stage::List;
      return deny(result_text(result));
    }
    if (operation == Operation::Forge && first_copy) first_forged = id;
    if (operation == Operation::Forge) ++forged_count;
    sfx(0xBF);
    say(operation == Operation::Forge ? ss(0x801DF92D) : gain > 0 ? ss(0x801DF92E) + "\n" + ss(0x801DF99C) : ss(0x801DF92E), kText);
    after_change();
  }

  // ===================================================== draw primitives
  // The shop overlay draws in a 512 x 432 unit space mapped onto the 1280 x 960 canvas: canvas X = 2.5 x, Y = 960 / 432 y. The frames
  // are hd/menu/shapes/menu-main-NNN (image = 4x the unit size; NNN = the PS1 sheet frame in decimal).
  //   rect / Img              canvas-px rectangle / image quad                SX / SY        unit -> canvas px
  //   Frame(frame, x, y)      panel shape with its top-left at unit (x, y)    RT(style, ...) shop-list text entry at unit (x, y)
  //   ss(key)                 shopmenu.txt row by its string key              cm(key)        cmnmes.txt row by its JP key
  //   fmt(format, value)      one-number snprintf                             full_width     JP full-width digits
  void rect(float x, float y, float w, float h, u32 colour) {
    Cmd cmd;
    cmd.kind = Cmd::Rect;
    cmd.set = texs.white_set();
    cmd.x = x + group_dx, cmd.y = y, cmd.w = w, cmd.h = h, cmd.color = colour;
    cmds.push_back(std::move(cmd));
  }
  void Img(const Tex* tex, float x, float y, float w, float h, float u0 = 0, float v0 = 0, float u1 = 1, float v1 = 1, u32 colour = kWhite) {
    if (!tex || !tex->set) return;
    Cmd cmd;
    cmd.kind = Cmd::Img;
    cmd.set = tex->set;
    cmd.x = x + group_dx, cmd.y = y, cmd.w = w, cmd.h = h, cmd.u0 = u0, cmd.v0 = v0, cmd.u1 = u1, cmd.v1 = v1, cmd.color = colour;
    cmd.add = img_add;
    cmds.push_back(std::move(cmd));
  }
  // The element colour icon of a colour index (0..5) centred on canvas (cx, cy), `size` canvas units wide, while the symbols are on.
  void symbol(int colour, float cx, float cy, float size) {
    if (!element_symbols() || colour < 0 || colour >= kElementIconCount) return;
    Cmd cmd;
    cmd.kind = Cmd::Icon;
    cmd.x = cx + group_dx, cmd.y = cy, cmd.w = size, cmd.icon = colour;
    cmds.push_back(std::move(cmd));
  }
  // Img() draws additively while set (the disc's semi-transparent compass meshes).
  bool img_add = false;
  // Fallback frame when a menu-main shape is missing: a 3 x 3 grid of the w01 window skin around a dark fill.
  void Panel(float x, float y, float w, float h) {
    if (skin && skin->set) {
      rect(x + 10, y + 10, w - 20, h - 20, rgb(6, 9, 34, 238));
      const float sheet_x0 = 224, sheet_y0 = 75, sheet_x1 = 416, sheet_y1 = 245, sheet_corner = 28, corner = 26;
      const float xs[4] = {x, x + corner, x + w - corner, x + w}, ys[4] = {y, y + corner, y + h - corner, y + h};
      const float us[4] = {sheet_x0, sheet_x0 + sheet_corner, sheet_x1 - sheet_corner, sheet_x1};
      const float vs[4] = {sheet_y0, sheet_y0 + sheet_corner, sheet_y1 - sheet_corner, sheet_y1};
      for (int j = 0; j < 3; ++j)
        for (int i = 0; i < 3; ++i)
          Img(skin, xs[i], ys[j], xs[i + 1] - xs[i], ys[j + 1] - ys[j], us[i] / skin->w, vs[j] / skin->h, us[i + 1] / skin->w, vs[j + 1] / skin->h);
    } else {
      rect(x, y, w, h, rgb(6, 9, 34, 238));
    }
  }

  static float SX(float x) { return x * 2.5f; }
  static float SY(float y) { return y * (960.0f / 432.0f); }
  // PS1 colour byte (0x80 = 1.0) -> modulation grey.
  static u32 grey(int value) {
    const int channel = std::min(255, value * 2);
    return rgb(channel, channel, channel);
  }
  // Panel frame with its top-left corner at unit (x, y), in both art modes. Classic art with the PS1 disc textures builds the frame from
  // the disc's "wind" sheet pieces (the shape only supplies the panel size and its caption notch); the interior stays transparent so
  // the parchment shows through.
  // Played from the discs (no HD art) the panel is the sheet frame itself (lines, caption words, icons), its size from the frame origin
  // to its far edges.
  void Frame(int frame, float x, float y, u32 colour = kWhite, float* out_w = nullptr, float* out_h = nullptr) {
    if (!texs.hd()) {
      Tex* panel = texs.sheet("main", frame);
      if (out_w) *out_w = panel ? panel->ox + panel->w : 100;
      if (out_h) *out_h = panel ? panel->oy + panel->h : 50;
      if (panel) Img(panel, SX(x + panel->ox), SY(y + panel->oy), SX(panel->w), SY(panel->h), 0, 0, 1, 1, colour);
      return;
    }
    Tex* tex = texs.shape(frame, lang);
    const float w = tex ? tex->w / 4.0f : 100, h = tex ? tex->h / 4.0f : 50;
    if (out_w) *out_w = w;
    if (out_h) *out_h = h;
    if (tex) {
      if (Tex* wind = ps1_on() ? texs.ps1("ps1:wind", [&] { return ps1::menutim(*vfs, "wind"); }) : nullptr) {
        const float gap = ps1::caption_gap_end(frame);
        ps1::frame_pieces(
            [&](float dx, float dy, float dw, float dh, float sx, float sy, float sw, float sh) {
              Img(wind, dx, dy, dw, dh, sx / wind->w, sy / wind->h, (sx + sw) / wind->w, (sy + sh) / wind->h, colour);
            },
            SX(x), SY(y), SX(w), SY(h), SX(1), SY(1), gap > 0 ? SX(8) : 0.0f, gap > 0 ? SX(gap - 8) : 0.0f);
        return;
      }
      Img(tex, SX(x), SY(y), SX(w), SY(h), 0, 0, 1, 1, colour);
    } else {
      Panel(SX(x), SY(y), SX(w), SY(h));
    }
  }
  std::string cm(std::string_view key) {
    if (const import::TextTable* table = lang_tables.table("cmnmes"))
      if (const std::string* row = table->get(key, lang); row && !row->empty()) return *row;
    return std::string(key);
  }
  std::string ss(u32 addr) {
    if (const import::TextTable* table = lang_tables.table("shopmenu"))
      if (const std::string* row = table->get(static_cast<u64>(addr), lang)) return *row;
    return {};
  }
  // ---- shop text. Every string is an entry of the shop list: {x, y in the 512 x 432 list space, style, text, PS1 colour
  // 0x00BBGGRR}. Default slot 4 bn_70 (JP: 0 kb_70), multiplier 0.7; flag 0x10000 forces the JP slot, 0x20000 the non-JP one.
  // X = x * 2.5 + offX * scale, Y = int(y + dy) * 960 / 432 + offY * scale (offsets at the scale before any shrink), scale = slot scale
  // * multiplier. Colour helpers by mode: Lines = H1(c, 20, 6), one draw per line at a 16 * sy pitch; H3(c, 0x6319, 3); H4(c, 0x6319, 1);
  // Base (style 0x80) = shrink to 97 units with H1(c, 20, 9); Centre (0x81) = centred, scale * min(1, 136 * 2.5 / w), 0x909090 ->
  // 0x808080 (not on the discs); Right (0x82). `align_override` >= 0 replaces the style's alignment (only where OpenCross keeps its own
  // geometry).
  // Language index, 5 = JP.
  int lang_index() const { return static_cast<int>(lang); }
  // How RT draws a style: the font slot, the factor of the slot's scale, the y nudge, the ink / alignment mode and the effective language
  // (`str` for the styles that shrink by width).
  enum class Mode { Lines, H3, H4, Base, Centre, Right };
  struct TextStyle {
    int slot;
    float mul, dy;
    Mode mode;
    bool jp_effective;
  };
  TextStyle text_style(int style, const std::u32string& str) {
    const int lang_i = std::clamp(lang_index(), 0, 5);
    const bool jp = lang_i == 5;
    // Effective language: flag 0x10000 forces JP, 0x20000 non-JP; it picks the default slot, style 7's slot and the baseline-shrink
    // constant. Width rules and per-language tables use the global language.
    const bool jp_effective = (style & 0x10000) ? true : (style & 0x20000) ? false : jp;
    int slot = jp_effective ? font::kKb : font::kBn;
    const int style_id = style & 0xFF;
    float mul = 0.7f, dy = 0;
    Mode colour_mode = Mode::Lines;
    auto per_language = [&](const float (&muls)[6], const float (&dys)[6]) { mul = muls[lang_i], dy = dys[lang_i]; };
    // trunc(width in the JP ik / bn slot at 0.35 / 2.5): the width rules of the shrinking styles.
    auto width_units = [&]() {
      const int width_slot = jp ? font::kIk : font::kBn;
      fonts.prepare(width_slot, str);
      return static_cast<float>(static_cast<int>(fonts.measure(width_slot, str, 0.35f) / 2.5f));
    };
    switch (style_id) {
      // JP numbers
      case 4: mul = 0.625f, colour_mode = Mode::H3; break;
      // small labels ("Lv", "G", "/")
      case 5: mul = 0.55f, colour_mode = Mode::H3; break;
      case 6: mul = 0.6f, colour_mode = Mode::H3; break;
      // compass labels
      case 7: slot = jp_effective ? font::kIk : font::kBn, colour_mode = Mode::H3; break;
      // offer-list "-"
      case 8: mul = 0.625f, colour_mode = Mode::H4; break;
      // offer-list "x"
      case 9: mul = 0.55f, colour_mode = Mode::H4; break;
      // forge confirmation prompt
      case 0x71: {
        static const float kDy[6] = {0, -2, -20, -2, 0, 0};
        dy = kDy[lang_i];
        break;
      }
      // break-down confirmation prompt
      case 0x72: {
        static const float kDy[6] = {0, -16, -16, -16, 0, 0};
        dy = kDy[lang_i];
        break;
      }
      case 0x75: mul = lang_i == 3 ? 0.64f : 0.7f, dy = lang_i == 3 ? 1.0f : 0.0f; break;
      // element target label
      case 0x79: per_language({.61f, .58f, .45f, .53f, .61f, .7f}, {4, 4, 6, 5, 4, 2}); break;
      // innate-only note
      case 0x7A: per_language({.67f, .58f, .58f, .62f, .67f, .7f}, {3, 5, 5, 4, 4, 2}); break;
      // element description
      case 0x7B: case 0xBA: per_language({.67f, .57f, .51f, .65f, .53f, .7f}, {3, 3, 4, 3, 5, 2}); break;
      // total amount
      case 0x7C: slot = font::kKb, mul = 0.625f, colour_mode = Mode::H3; break;
      case 0x80: colour_mode = Mode::Base; break;
      // list names centred on the plate
      case 0x81: colour_mode = Mode::Centre; break;
      // goods names right-aligned
      case 0x82: colour_mode = Mode::Right; break;
      // gear description
      case 0x8F: per_language({.7f, .65f, .68f, .68f, .69f, .7f}, {-12, -10, -11, -11, -12, -10}); break;
      // kb numbers and "/"
      case 0x90: case 0xB0: slot = font::kKb, mul = 0.55f, colour_mode = Mode::H3; break;
      // kb prices / counts
      case 0x91: slot = font::kKb, mul = 0.625f, colour_mode = Mode::H3; break;
      // trading post numbers
      case 0x98: slot = font::kKb; break;
      // offer-list digits
      case 0x99: slot = font::kKb, mul = 0.55f, dy = 1, colour_mode = Mode::H4; break;
      // smith list names: shrink by width
      case 0xAE: {
        const float width = width_units();
        mul = width <= 119 ? 0.7f : width <= 161 ? 0.7f - 0.005f * (width - 119) : 0.7f - 0.00414f * (width - 119);
        break;
      }
      // material names: shrink by width, lowered when shrunk
      case 0xAF: {
        const float width = width_units();
        mul = width <= 75 ? 0.7f : width <= 107 ? 0.7f - 0.0065f * (width - 75) : 0.7f - 0.0055f * (width - 75);
        dy = jp ? 0.0f : width > 107 ? 3.0f : width > 75 ? 2.0f : 0.0f;
        break;
      }
      case 0xB1: slot = font::kKb, mul = 0.55f, dy = 2, colour_mode = Mode::H3; break;
      // trading post colour condition: shrink by width
      case 0xB5: {
        const float width = width_units();
        mul = width <= 152 ? 0.7f : 0.7f - 0.005f * (width - 152);
        break;
      }
      default: break;
    }
    return {slot, mul, dy, colour_mode, jp_effective};
  }
  // The PS1 width of `str` (one line) in style `style`: RT's font and scale in the RDE fonts.
  float text_width(int style, const std::u32string& str) {
    const TextStyle resolved = text_style(style, str);
    const float scale = font::slot(resolved.slot).scale * resolved.mul;
    fonts.prepare(resolved.slot, str);
    return fonts.measure(resolved.slot, str, scale) / 2.5f;
  }
  void RT(int style, float x, float y, const std::u32string& str, u32 col = 0x808080, int align_override = -1) {
    if (str.empty()) return;
    const auto [slot, mul, dy, colour_mode, jp_effective] = text_style(style, str);
    // Played from the discs: the disc's menu font at one font pixel per PS1 pixel, its pen at the PS1 point (no RDE nudges).
    const bool disc_font = fonts.ps1();
    if (colour_mode == Mode::Centre && (col & 0xFFFFFF) == 0x909090 && !disc_font) col = 0x808080;
    const font::SlotInfo& slot_info = font::slot(slot);
    float scale = disc_font ? 2.5f / render::TextBatch::kPs1PixelScale : slot_info.scale * mul;
    const float sy = 960.0f / 432.0f;
    const float canvas_x = disc_font ? x * 2.5f : x * 2.5f + slot_info.off_x * scale;
    float canvas_y = disc_font ? y * sy : std::floor(y + dy) * sy + slot_info.off_y * scale;
    fonts.prepare(slot, str);
    font::Ink ink = font::h1(col, 20, 6);
    int align = font::kLeft;
    switch (colour_mode) {
      case Mode::Lines: break;
      case Mode::H3: ink = font::h3(col, 0x6319, 3); break;
      case Mode::H4: ink = font::h4(col, 0x6319, 1); break;
      case Mode::Base: {
        ink = font::h1(col, 20, 9);
        const float width = fonts.measure(slot, str, scale) / 2.5f, drop = jp_effective ? 32.0f : 28.0f;
        if (width > 97.0f) {
          scale *= 97.0f / width;
          canvas_y += drop - drop * 97.0f / width;
        }
        break;
      }
      case Mode::Centre: {
        const float width = fonts.measure(slot, str, scale);
        if (width > 0) scale *= std::min(1.0f, 136.0f * 2.5f / width);
        align = font::kCentre;
        break;
      }
      case Mode::Right: align = font::kRight; break;
    }
    if (align_override >= 0) align = align_override;
    // Played from the discs the PS1 colour word (0x80 = 1.0) modulates the font's own greys; a channel over 0x80 brightens past them,
    // the part over 1.0 drawn as a second, additive copy. Base / Centre keep the PS1 size.
    u32 boost = 0;
    if (disc_font) {
      const int red = static_cast<int>(col & 0xFF), green = static_cast<int>(col >> 8 & 0xFF), blue = static_cast<int>(col >> 16 & 0xFF);
      ink.normal = rgb(std::min(255, red * 2), std::min(255, green * 2), std::min(255, blue * 2));
      if (std::max({red, green, blue}) > 0x80) boost = rgb(std::max(0, red - 0x80) * 2, std::max(0, green - 0x80) * 2, std::max(0, blue - 0x80) * 2);
      scale = 2.5f / render::TextBatch::kPs1PixelScale;
    }
    // The console font's centred strings sit 3 pixels right of the measured centre.
    const import::Ps1Font* face_font = disc_font ? text->ps1_font(fonts.face(slot)) : nullptr;
    const float centre_dx = align == font::kCentre && face_font && face_font->build() == import::Ps1Font::Build::Console ? 3.0f * 2.5f : 0.0f;
    auto push = [&](const std::u32string& line_text, float line_y) {
      Cmd cmd;
      cmd.kind = Cmd::Text;
      cmd.text = line_text;
      cmd.slot = slot;
      cmd.ink = ink;
      cmd.align = align;
      cmd.scale = scale;
      cmd.x = canvas_x + group_dx + centre_dx, cmd.y = line_y;
      cmds.push_back(cmd);
      if (boost) {
        cmd.ink.normal = boost;
        cmd.add = true;
        cmds.push_back(std::move(cmd));
      }
    };
    if (colour_mode != Mode::Lines) {
      push(str, canvas_y);
      return;
    }
    size_t start = 0;
    for (int line = 0;; ++line) {
      const size_t newline = str.find(U'\n', start);
      std::u32string line_text = str.substr(start, newline == std::u32string::npos ? std::u32string::npos : newline - start);
      std::erase(line_text, U'\r');
      if (!line_text.empty()) push(line_text, canvas_y + 16.0f * sy * static_cast<float>(line));
      if (newline == std::u32string::npos) break;
      start = newline + 1;
    }
  }
  void RT(int style, float x, float y, const std::string& str, u32 col = 0x808080, int align_override = -1) {
    RT(style, x, y, utf32(str), col, align_override);
  }
  // Digit count of the magnitude, at least 1.
  static int digit_count(long long value) {
    int count = 1;
    for (value = value < 0 ? -value : value; value >= 10; value /= 10) ++count;
    return count;
  }
  static std::string fmt(const char* format, int value) {
    char buf[32];
    std::snprintf(buf, sizeof buf, format, value);
    return buf;
  }
  // JP: every printable ASCII character, pad spaces included (0x20 -> U+3000), becomes its full-width form.
  std::u32string full_width(const std::string& str) const {
    std::u32string wide = utf32(str);
    if (lang_index() == 5)
      for (char32_t& ch : wide)
        if (ch == U' ') ch = 0x3000;
        else if (ch == U'"') ch = 0x201D;
        else if (ch == U'\'') ch = 0x2019;
        else if (ch == U'\\') ch = 0xFFE5;
        else if (ch == U'`') ch = 0x2018;
        else if (ch > U' ' && ch < 0x7F) ch += 0xFEE0;
    return wide;
  }
  // The cursor triangle (23 x 11 units): the cursor sprite in HD art, the PS1's flat red triangle with the disc textures; pulsing while
  // `pulse` (choosing), flat dark red otherwise.
  void marker(float x, float y, bool pulse) {
    const u32 colour = cursor_sprite_colour(pulse, frames);
    if (!ps1_on() && cursor_tex && cursor_tex->set) Img(cursor_tex, SX(x), SY(y), SX(23), SY(11), 0, 0, 1, 1, colour);
    else
      for (int i = 0; i < 12; ++i) {
        const float width = 1.0f - std::fabs(static_cast<float>(i) + 0.5f - 6.0f) / 6.0f;
        rect(SX(x), SY(y + static_cast<float>(i)), SX(23.0f * width), SY(1) + 0.6f, colour);
      }
  }
  // Scroll arrow of the "roll" sheet, 9 x 5 units, bobbing 0..4 units away from the list every 4 ticks.
  void scroll_arrow(float x, float y, bool up) {
    const float bob = static_cast<float>((frames / 4) % 5);
    const float arrow_y = up ? y - bob : y + bob;
    if (Tex* tex = texs.roll(ps1_on())) Img(tex, SX(x), SY(arrow_y), SX(9), SY(5), 52.0f / 96, up ? 0.5f : 0.0f, 88.0f / 96, up ? 0.0f : 0.5f);
  }
  // Detail panel tweaks: an info panel's description box. `paragraphs` in style `style` wrapped at x kDescRight, `rows` rows from
  // (x, y) kDescPitch apart, scrolled by desc_text (the position kept from item to item); the arrows on the panel's right edge as the
  // lists' sit on theirs, at `up_y` / `down_y`.
  static constexpr float kDescRight = 0x142 + 156, kDescPitch = 16, kDescArrowX = 494;
  // The element panel's box: the vanilla description's two rows above the counts; the goods panels' four (the three description slots
  // and one more).
  static constexpr int kElementDescRows = 2, kGoodsDescRows = 4;
  void desc_rows(const std::vector<std::u32string>& paragraphs, int style, float x, float y, int rows, float up_y, float down_y) {
    const auto measure = [&](std::u32string_view str) { return text_width(style, std::u32string(str)); };
    std::vector<TextLine> lines;
    for (const std::u32string& paragraph : paragraphs)
      if (!paragraph.empty())
        for (TextLine& line : wrap_spans({{paragraph}}, kDescRight - x, measure)) lines.push_back(std::move(line));
    desc_text.show(std::move(lines), rows);
    for (int row = 0; row < rows; ++row) {
      const size_t index = static_cast<size_t>(desc_text.top() + row);
      if (index >= desc_text.lines().size()) break;
      std::u32string shown;
      for (const TextSpan& span : desc_text.lines()[index]) shown += span.text;
      RT(style, x, y + kDescPitch * static_cast<float>(row), shown);
    }
    if (desc_text.more_above()) scroll_arrow(kDescArrowX, up_y, true);
    if (desc_text.more_below()) scroll_arrow(kDescArrowX, down_y, false);
  }
  // A goods info panel's description (the smith's trade-in, the trading post): waa_spec row item * 3 at (x, 0x5E), style 0x8F, one
  // entry with its own line breaks; with Detail panel tweaks the item's three rows in the description box.
  void goods_description(int item, int x) {
    if (desc.enabled) {
      desc_rows({join_rows({table_row("waa_spec", item * 3), table_row("waa_spec", item * 3 + 1), table_row("waa_spec", item * 3 + 2)})},
                0x8F, static_cast<float>(x), 0x5E, kGoodsDescRows, 73, 147);
      return;
    }
    if (const std::string spec = table_row("waa_spec", item * 3); !trim(spec).empty()) RT(0x8F, static_cast<float>(x), 0x5E, spec);
  }
  // Colour TIM of the element plate per colour index 0..5 (green, white, black, red, yellow, blue).
  static constexpr int kPlateTim[6] = {9, 12, 10, 11, 13, 8};
  // Row plate (184 x 24 units) behind an element name, in the element's lowest colour bit.
  void plate(int id, float x, float y) {
    if (!rules) return;
    const int colour_bits = rules->el_colour(id);
    int colour_slot = 0;
    for (int bit = 7; bit >= 2; --bit)
      if (colour_bits & (1 << bit)) colour_slot = bit - 2;
    if (Tex* tex = texs.plate(kPlateTim[colour_slot], ps1_on())) Img(tex, SX(x), SY(y), SX(184), SY(24), 0, 0, 1, 1, grey(0x70));
    symbol(data::colour_index_of_bit(static_cast<u8>(colour_bits & 0xFC)), SX(x + 15.0f), SY(y + 12.0f), 40.0f);
  }
  // The dial needle (handle.png turned by `angle`, 4096 = 2 pi) centred on the pivot at unit (pivot_x, pivot_y); see NeedleTexture.
  void Hand(float pivot_x, float pivot_y, int angle, u32 tint = kWhite) {
    const NeedleTexture::Quad quad = needle_tex.get(texs, *vfs, angle, 2.5f, 960.0f / 432.0f);
    if (!quad.tex) {
      log::warn("shop: hd/menu/handle.png not available");
      return;
    }
    Img(quad.tex, SX(pivot_x) - quad.half_w, SY(pivot_y) - quad.half_h, 2 * quad.half_w, 2 * quad.half_h, 0, 0, 1, 1,
        texs.hd() ? shade(rgb(222, 222, 222), static_cast<float>(tint & 0xFF) / 255.0f) : tint);
  }

  // Caption and icon in the top notch of a list panel at unit (x, y): the weapon / armour / accessory frames 0x9A..0x9C and 0xA0..0xA2
  // use EquipIcon cells 0..2 with their own caption offsets, every other frame the Elements cell 3. Classic art with the disc textures
  // draws the frame's own header part from the menutim "icon" sheet at its part offset instead of the EquipIcon cell.
  void panel_caption(int frame, float x, float y) {
    if (!texs.hd()) return;
    int cell = 3;
    float caption_x = 35;
    const char* key = "Elements";
    if (frame >= 0x9A && frame <= 0x9C) cell = frame - 0x9A;
    else if (frame >= 0xA0 && frame <= 0xA2) cell = frame - 0xA0;
    if (cell < 3) {
      static const float kCaptionX[3] = {32, 36, 33};
      static const char* const kKey[3] = {"Weapon", "Armor", "Accessories"};
      caption_x = kCaptionX[cell];
      key = kKey[cell];
    }
    if (Tex* icon_sheet = ps1_on() ? texs.ps1("ps1:icon", [&] { return ps1::menutim(*vfs, "icon"); }) : nullptr) {
      const ps1::IconCell& part = ps1::kEquipIcon[cell];
      Img(icon_sheet, SX(x + static_cast<float>(part.dx)), SY(y + static_cast<float>(part.dy)), SX(static_cast<float>(part.w)), SY(static_cast<float>(part.h)),
          static_cast<float>(part.u) / icon_sheet->w, static_cast<float>(part.v) / icon_sheet->h, static_cast<float>(part.u + part.w) / icon_sheet->w,
          static_cast<float>(part.v + part.h) / icon_sheet->h);
    } else if (Tex* icons = texs.load("hd/menu/menutim/EquipIcon.png")) {
      Img(icons, SX(x + 10), SY(y - 7), SX(26), SY(32), 0.0075f + 0.2f * static_cast<float>(cell), 0.0075f,
          0.0075f + 0.2f * static_cast<float>(cell) + 0.185f, 0.0075f + 0.985f);
    }
    RT(0x20006, x + caption_x, y - 2, cm(key));
  }
  // Row plate by the trading post's colour index 1..6 (0 = none), modulated by the low byte of `colour`.
  void plate_indexed(int colour_index, float x, float y, u32 colour) {
    if (colour_index < 1 || colour_index > 6) return;
    if (Tex* tex = texs.plate(kPlateTim[colour_index - 1], ps1_on())) Img(tex, SX(x), SY(y), SX(184), SY(24), 0, 0, 1, 1, grey(static_cast<int>(colour & 0xFF)));
    symbol(colour_index - 1, SX(x + 15.0f), SY(y + 12.0f), 40.0f);
  }

  // Parchment: 8 x 7 tiles of hd/map/etc/tile.tim (the whole 256 x 256 image is one tile) in both art modes, the disc tile with the
  // PS1 textures or when the HD file is missing; widescreen continues the grid over the widened frame. Then the two faint compass swirls.
  void backdrop() {
    Tex* tile = ps1_on() ? ps1_tile() : texs.load("hd/map/etc/tile.tim");
    if (!tile) tile = ps1_tile();
    if (tile) {
      ps1::parchment_grid([&](float x, float y, float w, float h, float u0, float u1) { Img(tile, x, y, w, h, u0, 0, u1, 1); }, kCanvasW, kCanvasH, -reach,
                          kCanvasW + 1.0f + reach);
    } else {
      rect(-reach, 0, kCanvasW + 2.0f * reach, kCanvasH, rgb(60, 38, 18));
    }
    if (!texs.hd()) {
      // Added at a quarter, the PS1's B + F / 4.
      img_add = true;
      if (Tex* deco = texs.mesh("deco", ps1::kMeshAspect, 0x1000, 0x808080, true))
        Img(deco, SX(0x48 + deco->ox), SY(0x187 + deco->oy), SX(deco->w), SY(deco->h), 0, 0, 1, 1, shade(kWhite, 0.25f));
      if (Tex* dec1 = texs.mesh("dec1", ps1::kMeshAspect * 0xCCC >> 12, 0xCCC, 0x808080, true))
        Img(dec1, SX(0xD9 + dec1->ox), SY(-0x10 + dec1->oy), SX(dec1->w), SY(dec1->h), 0, 0, 1, 1, shade(kWhite, 0.25f));
      img_add = false;
    } else if (Tex* deco = texs.load("hd/menu/menutim/menutim_02.png")) {
      Img(deco, SX(-56), SY(242), SX(256), SY(298), 0, 0, 1, 1, rgb(150, 150, 170));
      Img(deco, SX(115), SY(-135), SX(204), SY(238), 0, 0, 1, 1, rgb(150, 150, 170));
    }
  }
  // Compass dial of the top lists: the deco disc at (382, 293) 128 x 149, the needle on the pivot (446, 367) aimed at the selected
  // label, the labels (2 for the element shop, 3 for the smith) with leader lines for list entries 2..4: along the label, a diagonal
  // 11.5 across and 10.8 down, then on toward the needle tip.
  // Played from the discs the dial is sheet art at its centre (446, 367) over the half-scale deco mesh: the leader lines (frame
  // `lines_frame`, 0x88 element shop, 0x8B blacksmith) and one label frame per entry from `label_frame` (element shop 0x89 Buy / Sell,
  // blacksmith 0x94 Forge / Disassemble / Trade-in, 0x97 Weapons / Armor / Accessories), the chosen one in 0x004E77. While a list
  // has the focus (`bright` false) the lines, labels and needle are drawn at half brightness; the deco keeps its own.
  void disc_dial(int sel, int lines_frame, int label_frame, int count, bool bright) {
    if (Tex* deco = texs.mesh("deco", ps1::kMeshAspect * 0x800 >> 12, 0x800, 0x808080, true))
      img_add = true, Img(deco, SX(446 + deco->ox), SY(367 + deco->oy), SX(deco->w), SY(deco->h), 0, 0, 1, 1, shade(kWhite, 0.25f)), img_add = false;
    const float level = bright ? 1.0f : 0.5f;
    Sprite(lines_frame, 446, 367, shade(kWhite, level));
    Hand(446, 367, needle.ticked ? needle.angle : kNeedleAng[std::clamp(sel, 0, 2)], shade(kWhite, level));
    for (int entry = 0; entry < count; ++entry) Sprite(label_frame + entry, 446, 367, shade(entry == sel ? rgb(0xEE, 0x9C, 0) : kWhite, level));
  }
  // `level` scales the needle, the leader lines and the labels (0.5 under a list).
  void compass(int sel, const std::vector<std::string>& labels, bool bright, float level = 1.0f) {
    static const float kPos[2][3][2] = {{{301, 333}, {292, 349}, {0, 0}}, {{299, 332}, {289, 349}, {279, 365}}};
    const bool two_labels = labels.size() == 2;
    if (Tex* deco = texs.load("hd/menu/menutim/menutim_02.png")) {
      Img(deco, SX(382), SY(293), SX(128), SY(149), 0, 0, 1, 1, bright ? rgb(200, 200, 215) : rgb(100, 100, 108));
    }
    // Without update() (screenshots) the needle sits at the exact table angle.
    const int angle = needle.ticked ? needle.angle : kNeedleAng[std::clamp(sel, 0, 2)];
    Hand(446, 367, angle, shade(kWhite, level));
    if (std::getenv("OC_SHOP_LOG"))
      log::info("shop compass: sel {} angle {} theta {:.2f} deg tip dir (canvas) {:.1f} deg", sel, angle, (angle + 1024) * 180.0 / 2048.0,
                std::atan2(-std::sin((angle + 1024) * 3.14159265 / 2048.0) * 960.0 / 432.0, -std::cos((angle + 1024) * 3.14159265 / 2048.0) * 2.5) * 180.0 / 3.14159265);
    const u32 line_colour = shade(rgb(156, 148, 148), level);
    const float thickness = 2.2f, diag_w = 11.5f, diag_h = 10.8f;
    for (size_t i = 0; i < labels.size(); ++i) {
      const int entry = 2 + static_cast<int>(i);
      const float line_x = kPos[two_labels ? 0 : 1][i][0] + 0.5f, line_y = kPos[two_labels ? 0 : 1][i][1] + 13.6f;
      const float bend_x = 380.9f - 10.65f * static_cast<float>(entry), end_x = 379.9f + 2.4f * static_cast<float>(entry);
      rect(SX(line_x), SY(line_y) - thickness * 0.5f, SX(bend_x - line_x), thickness, line_colour);
      for (int step = 0; step <= 24; ++step) {
        const float along = static_cast<float>(step) / 24.0f;
        rect(SX(bend_x + diag_w * along) - thickness * 0.5f, SY(line_y + diag_h * along) - thickness * 0.5f, thickness, thickness, line_colour);
      }
      rect(SX(bend_x + diag_w), SY(line_y + diag_h) - thickness * 0.5f, SX(end_x - bend_x - diag_w), thickness, line_colour);
    }
    for (size_t i = 0; i < labels.size(); ++i)
      RT(7, kPos[two_labels ? 0 : 1][i][0], kPos[two_labels ? 0 : 1][i][1], labels[i], shade(static_cast<int>(i) == sel ? 0x004E77u : 0x808080u, level));
  }
  // Played from the discs: frame `frame` of the menu sheet with its origin at unit (x, y), and a run of small sheet digits (frames 21..30,
  // ":" 35, "." 32) from x, 8 apart, or big ones (9..18, 12 apart).
  void Sprite(int frame, float x, float y, u32 colour = kWhite) { Sprite("main", frame, x, y, colour); }
  void Sprite(std::string_view sheet, int frame, float x, float y, u32 colour = kWhite) {
    if (Tex* tex = texs.sheet(sheet, frame)) Img(tex, SX(x + tex->ox), SY(y + tex->oy), SX(tex->w), SY(tex->h), 0, 0, 1, 1, colour);
  }
  void SpriteText(const std::string& str, float x, float y, bool big, u32 colour = kWhite) {
    for (char ch : str) {
      if (ch >= '0' && ch <= '9') Sprite((big ? 9 : 21) + (ch - '0'), x, y, colour);
      else if (!big && ch == ':') Sprite(35, x, y, colour);
      else if (!big && ch == ',') Sprite(32, x, y, colour);
      x += big ? 12.0f : 8.0f;
    }
  }
  // A grouped amount (the 11-cell gold template) in small digits from x, then "G" (frame 0x21) at x + 0x58.
  void SpriteAmount(long long amount, float x, float y) {
    SpriteText(grouped_gold(static_cast<u32>(std::max(0LL, amount))), x, y, false);
    Sprite(0x21, x + 0x58, y);
  }
  // A count as the "suji" sheet draws it: its sign or "x" frame at x, the tens digit (frame 0x0B + digit, only when not 0) at x + 8,
  // the units at x + 16.
  void SujiCount(int sign_frame, int value, float x, float y, u32 colour) {
    Sprite("suji", sign_frame, x, y, colour);
    if (value / 10 % 10) Sprite("suji", 0x0B + value / 10 % 10, x + 8, y, colour);
    Sprite("suji", 0x0B + value % 10, x + 16, y, colour);
  }
  // PS1 colour word (0x80 = 1.0) as a modulation colour.
  static u32 ps1_colour(u32 bgr) {
    return rgb(static_cast<int>(std::min(255u, (bgr & 0xFF) * 2)), static_cast<int>(std::min(255u, (bgr >> 8 & 0xFF) * 2)),
               static_cast<int>(std::min(255u, (bgr >> 16 & 0xFF) * 2)));
  }
  // Played from the USA discs, whose shop overlay lays several panels out again and names its words by menu message number.
  bool usa_disc() {
    const import::Ps1Font* disc_font = text->ps1_font(fonts.face(font::kBn));
    return disc_font && (disc_font->build() == import::Ps1Font::Build::Usa || disc_font->build() == import::Ps1Font::Build::UsaMenu);
  }
  // A string of the disc's shop overlay itself, by its address there.
  std::string ss_prg(u32 address) {
    if (const import::TextTable* table = lang_tables.table("shopmenu"))
      if (const std::string* row = table->get(std::format("prg:{:08X}", address), lang)) return *row;
    return {};
  }
  // Played from the JP discs, the overlay's own string at `address` (where RDE's row joins it with the next one, the PS1 draws the two
  // apart); otherwise the shopmenu.txt row.
  std::string ss_jp_part(u32 address) {
    if (texs.hd() || usa_disc()) return ss(address);
    const std::string part = ss_prg(address);
    return part.empty() ? ss(address) : part;
  }
  // Played from the JP discs a count's unit is one 16-px cell of a label string: its first character.
  std::u32string unit(u32 key) {
    const std::u32string label = utf32(ss(key));
    return label.substr(0, 1);
  }
  std::string usa_mess(int number) {
    if (const import::TextTable* table = lang_tables.table("shopmenu"))
      if (const std::string* row = table->get("mess:" + std::to_string(number), lang)) return *row;
    return {};
  }
  // USA digits of a formatted number: each digit from 4 px right of the pen, the pen moving by the glyph's width + 2; any other
  // character moves it 9.
  void usa_number(const std::string& str, float x, float y, u32 colour = 0x808080) {
    float pen = 0;
    for (char ch : str) {
      if (ch < '0' || ch > '9') {
        pen += 9;
        continue;
      }
      const std::u32string digit(1, static_cast<char32_t>(ch));
      RT(1, x + 4 + pen, y, digit, colour);
      fonts.prepare(font::kBn, digit);
      pen += fonts.measure(font::kBn, digit, 2.5f / render::TextBatch::kPs1PixelScale) / 2.5f + 2;
    }
  }
  // Footer: star count (star glyph at x, y + 2), "%2d" counts, PLAY label + time, gold + unit. Played from the discs the same sheet
  // frames as the main menu's bar at the same points.
  void footer() {
    group(Left);
    if (!texs.hd()) {
      Sprite(6, 0x1E, 0x186);
      SpriteText(padded_number(std::min<int>(gs->slot.stars_current(), 99), 2), 0x2C, 0x188, true);
      Sprite(0x13, 0x42, 0x188);
      SpriteText(padded_number(std::min<int>(gs->slot.stars_total(), 99), 2), 0x4E, 0x188, true);
      Sprite(0x24, 0x74, 0x17E);
      const u32 seconds = gs->play_seconds();
      char time[24];
      std::snprintf(time, sizeof time, "%03u:%02u:%02u", std::min<u32>(seconds / 3600, 999), seconds / 60 % 60, seconds % 60);
      SpriteText(time, 0x94, 0x17E, false);
      SpriteText(grouped_gold(gs->gold()), 0x7C, 400, false);
      Sprite(0x21, 0xD4, 400);
      return;
    }
    const bool jp = lang_index() == 5;
    RT(0x10004, 0x1E, 0x186 + 2, U"\u2605");    RT(jp ? 4 : 0x91, 0x2C, 0x188, padded_number(std::min<int>(gs->slot.stars_current(), 99), 2));
    RT(jp ? 5 : 0xB0, 0x42, 0x188, U"/");    RT(jp ? 4 : 0x91, 0x4E, 0x188, padded_number(std::min<int>(gs->slot.stars_total(), 99), 2));
    RT(5, 0x74 - (lang_index() == 4 ? 9.0f : 0.0f), 0x17E, cm("PLAY"));
    const u32 sec = gs->play_seconds();
    char buffer[24];
    std::snprintf(buffer, sizeof buffer, "%03u:%02u:%02u", sec / 3600, sec / 60 % 60, sec % 60);
    RT(jp ? 5 : 0x90, 0x94, 0x17E, buffer);
    // Gold x offset by digit count, from x 0x7C + 3.2.
    static const int kX7C[9] = {37, 34, 30, 27, 23, 19, 16, 12, 0};
    RT(jp ? 5 : 0x90, 0x7C + 3.2f + static_cast<float>(kX7C[std::min(digit_count(gs->gold()), 9) - 1]), 400, grouped_gold(gs->gold()));
    RT(5, jp ? 0xD4 - 10.0f : 0xD4 - 8.0f, jp ? 400.0f : 401.0f, U"G");
  }
  std::string table_row(std::string_view table, int key) {
    if (const import::TextTable* rows = lang_tables.table(table))
      if (const std::string* row = rows->get(static_cast<u64>(key), lang)) return *row;
    return {};
  }
  // The 3-row typed message on the backdrop at (336, 270 + 16 k).
  // `ov` is a transient result text (thanks / refusal) that replaces the standing prompt.
  std::string ov;
  // Prompt strip at (0x150, 0x10E), one multi-line entry, style 1 (0x71 / 0x72: the smith confirm prompts).
  void message(const std::string& prompt, int style = 1) { RT(style, 0x150, 0x10E, ov.empty() ? prompt : ov); }
  void banner(const std::string& title_text) {
    Frame(119, 276, 132);
    // Per-language x offset (dx0) of the title string for the element shop, trading post and blacksmith.
    static const int kEl[6] = {0x1D, 4, 7, 0x1A, 0, 0x12}, kTr[6] = {0x20, 6, 0x10, 0x18, 0xB, 0xE}, kSm[6] = {-0x17, 1, -1, -10, -9, 4};
    const int lang_idx = std::clamp(lang_index(), 0, 5);
    const int dx0 = kind == ShopKind::Element ? kEl[lang_idx] : kind == ShopKind::Trading ? kTr[lang_idx] : kSm[lang_idx];
    // Played from the discs the title is centred on x 368 (element shop and blacksmith alike).
    if (fonts.ps1()) return RT(1, 368.0f, 0x92, title_text, 0x808080, font::kCentre);
    // Strip base: element shop / trading post (0x124, 0x92), 10 cells; blacksmith (0x15C, 0x92), 3 cells.
    RT(1, static_cast<float>((kind == ShopKind::Smith ? 0x15C : 0x124) + dx0), 0x92, title_text);
  }
  std::string title_text() {
    switch (kind) {
      case ShopKind::Element: return ss(0x801DF40C);
      case ShopKind::Smith: return ss(0x801DFAC8);
      case ShopKind::Trading: return ss(0x801DF688);
    }
    return {};
  }
  // Total amount at (0x16E, 0xED): the 11-character grouped string (style 0x7C, dx
  // 0x2A - 4d (JP 0x23 - 4d), dy -4 (JP -3)), then "G" at x + 0x58, dy -2 (JP dx -6). Always colour 0x808080.
  void total_g(long long amount) {
    if (!texs.hd()) return SpriteAmount(amount, 0x16E, 0xED);
    const u32 clamped = static_cast<u32>(std::max(0LL, amount));
    const bool jp = lang_index() == 5;
    const int digits = clamped == 0 ? 0 : digit_count(clamped);
    RT(0x7C, static_cast<float>(0x16E + (jp ? 0x23 : 0x2A) - 4 * digits), static_cast<float>(0xED + (jp ? -3 : -4)), grouped_gold(clamped));
    RT(5, static_cast<float>(0x16E + 0x58 + (jp ? -6 : 0)), 0xED - 2, U"G");
  }

  void build() {
    cmds.clear();
    group(Centre);
    ov = msg;
    fonts.set_classic(mode == ArtMode::Original);
    backdrop();
    if (kind == ShopKind::Trading) return build_trading();
    if (stage == Stage::Top || stage == Stage::Category) {
      group(Right);
      banner(title_text());
      if (kind == ShopKind::Element) {
        message(stage == Stage::Top ? ss(0x801DF424) : std::string());
        if (!texs.hd()) disc_dial(top_cur, 0x88, 0x89, 2, stage == Stage::Top);
        else compass(top_cur, {cm("買う"), cm("売る")}, stage == Stage::Top);
      } else if (stage == Stage::Top) {
        message(ss(0x801DF814));
        if (!texs.hd()) disc_dial(top_cur, 0x8B, 0x94, 3, true);
        else compass(top_cur, {cm("鍛造"), cm("分解"), cm("下取り")}, true);
      } else {
        static const u32 kForge[3] = {0x801DF835, 0x801DF845, 0x801DF855};
        message(ss(kForge[std::min(2, top_cur)]));
        if (!texs.hd()) disc_dial(cat_cur, 0x8B, 0x97, 3, true);
        else compass(cat_cur, {cm("武器"), cm("防具"), cm("アクセサリー")}, true);
      }
      footer();
      return;
    }
    // The blacksmith's dial stays under its lists with its needle, lines and labels at half brightness (the forge's party strip covers
    // it); the HD deco disc keeps its brightness. Played from the discs the element shop's dial stays too.
    group(Right);
    if (!texs.hd()) {
      if (kind == ShopKind::Element) disc_dial(top_cur, 0x88, 0x89, 2, false);
      else disc_dial(cat_cur, 0x8B, 0x97, 3, false);
    } else if (kind == ShopKind::Smith) {
      compass(cat_cur, {cm("武器"), cm("防具"), cm("アクセサリー")}, true, 0.5f);
    }
    if (kind == ShopKind::Element) build_element_list();
    else build_smith_list();
    // Played from the discs the bottom bar is not drawn while the sell-from-party list is up.
    if (texs.hd() || stage != Stage::Pick) footer();
  }

  // The info panel's x: 314, on the USA discs 294 (their wider panel frame starts further left).
  float info_panel_x() { return usa_disc() ? 294.0f : 314.0f; }
  // ---- element shop lists: list panel at (20,32), info panel at (314,70)
  // The element description (sysmes 0x1A row id * 3 + 1, its second line joined after a newline).
  std::string element_description(int id) {
    const std::string* description = lang_tables.sysmes((0x1Au << 16) | static_cast<u32>(id * 3 + 1), lang);
    return description && !trim(*description).empty() ? *description : std::string();
  }
  // Played from the discs: the description's lines 18 px apart from (x, 0x72).
  void disc_description(const std::string& description, float x) {
    size_t start = 0;
    for (float y = 0x72; start <= description.size(); y += 0x12) {
      const size_t end = description.find('\n', start);
      RT(1, x, y, description.substr(start, end == std::string::npos ? std::string::npos : end - start));
      if (end == std::string::npos) break;
      start = end + 1;
    }
  }
  // The USA discs' element info panel (frame 133 at x 294): menu messages 0x95 / 0x96 at (0x12E, 0x9E / 0xB0) with the counts
  // in small digits from x 0x1A2, the description from (0x12A, 0x72), a consumable's message 0xA3 or an innate-only element's 0xA4
  // and its colour (0xA5 + colour) at (0x12A, 0x60), and the level row on y 0x4E: "Lv" at 0x12A, the level at 0x14A, the sign at
  // 0x15E, the level change at 0x166, the target word (messages 0x9B..0xA1) at 0x17A.
  void info_panel_element_usa(int id, int allocated, int stock) {
    Frame(133, 294, 70);
    RT(1, 0x12E, 0x9E, usa_mess(0x95));
    RT(1, 0x12E, 0xB0, usa_mess(0x96));
    if (id <= 0) return;
    SpriteText(fmt("%4d", allocated), 0x1A2, 0xA0, false);
    SpriteText(fmt("%4d", stock), 0x1A2, 0xB2, false);
    disc_description(element_description(id), 0x12A);
    const data::ElemRec* record = rules ? rules->elem(id) : nullptr;
    if (!record) return;
    if (rules->el_innate_only(id)) {
      int ci = 0;
      for (int bit_index = 2; bit_index < 8; ++bit_index)
        if (rules->el_colour(id) & (1 << bit_index)) ci = bit_index - 2;
      const std::u32string note = utf32(usa_mess(0xA4));
      RT(1, 0x12A, 0x60, note);
      fonts.prepare(font::kBn, note);
      RT(1, 0x12A + fonts.measure(font::kBn, note, 2.5f / render::TextBatch::kPs1PixelScale) / 2.5f, 0x60, usa_mess(0xA5 + ci));
    } else if (id >= 0x61 && id <= 0x7D) {
      RT(1, 0x12A, 0x60, usa_mess(0xA3));
    }
    RT(1, 0x12A, 0x4E, ss_prg(0x801DF44C));
    usa_number(fmt("%1d", rules->el_level(id)), 0x14A, 0x4E);
    Sprite("suji", 1, 0x15E, 0x4C), Sprite("suji", 2, 0x15E, 0x52);
    usa_number(fmt("%1d", record->raw[0x12] & 0xF), 0x166, 0x4E);
    const shop::TargetWord word = shop::element_target_word(record->raw[4]);
    int target = word.side == shop::TargetSide::Both ? (word.all ? 0x9F : 0xA0) : word.side == shop::TargetSide::Enemy ? (word.all ? 0x9B : 0x9D)
                                                                                                                       : (word.all ? 0x9C : 0x9E);
    if (record->raw[4] & 4) target = 0xA1;
    RT(1, 0x17A, 0x4E, usa_mess(target));
  }
  void info_panel_element(int id, int allocated, int stock) {
    if (!texs.hd() && usa_disc()) return info_panel_element_usa(id, allocated, stock);
    Frame(133, 314, 70);
    RT(1, 0x142, 0xA6, ss(0x801DF538));
    RT(1, 0x176, 0x9E, ss(0x801DF540));
    RT(1, 0x176, 0xB0, ss(0x801DF54C));
    // Played from the discs the counts' unit stands after them at (0x1DC, 0xA7).
    if (!texs.hd()) RT(1, 0x1DC, 0xA7, unit(0x801DF558));
    if (id <= 0) return;
    // counts "%4d" at (0x1B6, 0xA0 / 0xB2): style 0x90 (JP 5), dx d == 1 ? 0x21 : 0x1E (JP 3 : 0); small sheet digits from the discs
    auto count = [&](float y, int value) {
      if (!texs.hd()) return SpriteText(fmt("%4d", value), 0x1B6, y, false);
      const int dx = lang_index() == 5 ? (digit_count(value) == 1 ? 3 : 0) : (digit_count(value) == 1 ? 0x21 : 0x1E);
      RT(lang_index() == 5 ? 5 : 0x90, static_cast<float>(0x1B6 + dx), y, fmt("%4d", value));
    };
    count(0xA0, allocated);
    count(0xB2, stock);
    // description: one entry, sysmes 0x1A row id*3+1 at (0x13E, 0x72), style 0x7B (row id*3+2 is never drawn).
    // Consumables (0x61..0x7D, or a mod's element record past the vanilla ones with a consumable stack; not JP) use 0xBA = 0x7B plus the
    // "(Consum.)" label at canvas (791, Y) with its own scale.
    // Detail panel tweaks: the status chance line and both rows in the description box; ConsumIcon draws the label as the x1 icon.
    const bool consum = ((id >= 0x61 && id <= 0x7D) || (id >= data::kVanillaElemRecs && rules && rules->el_stack(id))) && lang_index() != 5;
    if (desc.enabled) {
      std::vector<std::u32string> paragraphs;
      if (const data::ElemRec* record = rules ? rules->elem(id) : nullptr; record && desc.status_chance)
        paragraphs.push_back(status_chance_line(*record, lang_tables, lang));
      const auto row = [&](int line) {
        const std::string* found = lang_tables.sysmes((0x1Au << 16) | static_cast<u32>(id * 3 + line), lang);
        return found ? *found : std::string();
      };
      paragraphs.push_back(join_rows({row(1), row(2)}));
      desc_rows(paragraphs, consum ? 0xBA : 0x7B, 0x13E, 0x72, kElementDescRows, 0x72 - 5, 0x72 + kDescPitch * kElementDescRows - 6);
    } else if (!texs.hd()) {
      disc_description(element_description(id), 0x13E);
    } else if (const std::string description = element_description(id); !description.empty()) {
      RT(consum ? 0xBA : 0x7B, 0x13E, 0x72, description);
    }
    if (consum && texs.hd()) {
      static const char* const kLbl[5] = {"(Consum.)", "(consommable)", "(consumabile)", "(Einweg)", "(consumible)"};
      static const float kY[5] = {214, 219, 219, 217, 216.5f}, kS[5] = {0.335f, 0.3f, 0.3f, 0.306f, 0.33f};
      const int lang_idx = std::clamp(lang_index(), 0, 4);
      const std::u32string name = desc.enabled && desc.consum_icon ? element_name(id) : std::u32string();
      const bool icon = !name.empty() && (name[0] == U'α' || name[0] == U'γ');
      const std::u32string label = icon ? std::u32string(1, name[0]) : utf32(kLbl[lang_idx]);
      fonts.prepare(font::kBn, label);
      Cmd cmd;
      cmd.kind = Cmd::Text;
      cmd.text = label;
      cmd.slot = font::kBn;
      cmd.ink = font::h1(0x808080, 20, 6);
      cmd.scale = kS[lang_idx];
      cmd.x = 791 + group_dx, cmd.y = kY[lang_idx];
      cmds.push_back(std::move(cmd));
    }
    const data::ElemRec* record = rules ? rules->elem(id) : nullptr;
    if (!record) return;
    if (rules->el_innate_only(id)) {
      int ci = 0;
      for (int bit_index = 2; bit_index < 8; ++bit_index)
        if (rules->el_colour(id) & (1 << bit_index)) ci = bit_index - 2;
      // Innate-only note at (0x13E, 0x60), style 0x7A.
      RT(0x7A, 0x13E, 0x60, ss(0x801DF5A9 + 12u * static_cast<u32>(ci)));
    }
    // "Lv" label, the level at (0x15E, 0x4E) with dy 3, the "+-" sign (the second sign frame is suppressed), then the
    // element-type text at (0x18E, 0x4E), style 0x79.
    RT(1, 0x13E, 0x4E, ss(0x801DF568));
    RT(1, 0x15E, 0x4E + 3, full_width(fmt("%1d", rules->el_level(id))));
    // Played from the discs the sign is the "suji" sheet's "+" (frame 1) over its "-" (frame 2), 0x38 right of the panel.
    if (!texs.hd()) Sprite("suji", 1, info_panel_x() + 0x38, 0x4C), Sprite("suji", 2, info_panel_x() + 0x38, 0x52);
    else RT(0x10001, 0x172 - 2, 0x4C + 5, U"\u00B1");
    RT(1, static_cast<float>(0x17A + (lang_index() != 5 ? 2 : 0) + 1), 0x4E + 3, full_width(fmt("%1d", record->raw[0x12] & 0xF)));
    const shop::TargetWord word = shop::element_target_word(record->raw[4]);
    const u32 key = (word.all ? 0x801DF589u : 0x801DF581u) + static_cast<u32>(word.side);
    RT(0x79, 0x18E, 0x4E, ss(key));
  }
  // Quantity window: labels at (0x15E, 0xD4 / 0xE8) style 1; the count:
  // buying "%2d" at (0x19E, 0xD6), dx (JP 10 : 0x11) + (n < 10 ? 4 : 0), style 0x91; selling "%4d" at (0x186, 0xD6), dx 0x2B - 4 x (JP (9 - x)
  // * 4), x = digits; dy -1 (not JP); then the total (no colour change when it exceeds the gold).
  void qty_window(u32 lbl1, u32 lbl2, bool selling, long long total, int shown) {
    Frame(134, 342, 200);
    RT(1, 0x15E, 0xD4, ss(lbl1));
    RT(1, 0x15E, 0xE8, ss(lbl2));
    // Played from the JP discs the count's unit follows at (0x1BE, 0xD4).
    if (!texs.hd() && !usa_disc()) RT(1, 0x1BE, 0xD4, unit(kind == ShopKind::Smith ? 0x801DFB08 : 0x801DF558));
    const bool jp = lang_index() == 5;
    const float dy = jp ? 0.0f : -1.0f;
    // Played from the discs the count is in big sheet digits: "%2d" from x 0x19E, the sell-from-party list's "%4d" from x 0x186.
    if (!texs.hd()) {
      SpriteText(fmt(stage == Stage::Pick ? "%4d" : "%2d", shown), stage == Stage::Pick ? 0x186 : 0x19E, 0xD6, true);
      return total_g(total);
    }
    if (selling) {
      const int x = digit_count(shown);
      RT(jp ? 4 : 0x91, static_cast<float>(0x186 + (jp ? (9 - x) * 4 : 0x2B - 4 * x)), 0xD6 + dy, fmt("%4d", shown));
    } else {
      RT(jp ? 4 : 0x91, static_cast<float>(0x19E + (jp ? 10 : 0x11) + (shown < 10 ? 4 : 0)), 0xD6 + dy, fmt("%2d", shown));
    }
    total_g(total);
  }
  void build_pick() {
    const int id = ids[static_cast<size_t>(cur)];
    const int shown = qty + pick.taken_total();
    group(Left);
    Frame(135, 20, 16);
    group(Right);
    info_panel_element(id, pick.placed_total(), gs->element_count(id) - qty);
    qty_window(0x801DF558, 0x801DF560, true, shop::element_sell_total(*gs, id, shown), shown);
    const bool listed = pick.wait > kPickWait;
    message(ss(listed ? 0x801DF470 : 0x801DF438));
    group(Left);
    const int first = pick.cursor / kPickPage * kPickPage;
    for (int place = 0; place < kPickPage; ++place) {
      const int character = pick.at(first + place);
      if (!gs->available(character)) continue;
      const float x = place < kPickColumn ? 40.0f : 168.0f, y = 28.0f + 16.0f * static_cast<float>(place % kPickColumn);
      const int count = pick.placed[static_cast<size_t>(first + place)];
      RT(1, x, y, char_name(character), count != 0 ? 0x4E77u : 0x808080u);
      if (count == 0) continue;
      // Played from the discs the count is the "suji" sheet's "x" and digits from x + 0x60.
      if (!texs.hd()) {
        SujiCount(10, count, x + 0x60, y, kWhite);
        continue;
      }
      RT(1, x + 0x60, y, U"×");
      RT(1, x + 0x68 + (count < 10 ? 8.0f : 0.0f), y, fmt("%d", count));
    }
    if (!listed) return;
    Frame(140, 200, 392);
    RT(1, !texs.hd() && usa_disc() ? 0xE0 : 0xFA, 0x194, ss(0x801DF590));
    if (pick.on_confirm) marker(0xD0, 0x195, true);
    else marker(pick.cursor % kPickPage < kPickColumn ? 16.0f : 144.0f, 16.0f * static_cast<float>(pick.cursor % kPickColumn) + 29.0f, true);
  }
  void build_element_list() {
    if (stage == Stage::Pick) return build_pick();
    const bool buying = operation == Operation::Buy;
    group(Left);
    Frame(132, 20, 32);
    panel_caption(0x84, 20, 32);
    const int count = static_cast<int>(ids.size());
    int sel_id = (count > 0 && cur < count) ? ids[static_cast<size_t>(cur)] : 0;
    const bool selling_qty = !buying && stage == Stage::Quantity && sel_id > 0;
    group(Right);
    info_panel_element(sel_id, sel_id > 0 ? shop::party_copies(*gs, sel_id) : 0,
                       sel_id > 0 ? gs->element_count(sel_id) - (selling_qty ? qty : 0) : 0);
    group(Left);
    if (scroll > 0) scroll_arrow(306, 50, true);
    if (scroll + kVisibleRows < std::max(count, kVisibleRows)) scroll_arrow(306, 307, false);
    for (int row = 0; row < kVisibleRows; ++row) {
      const int index = scroll + row;
      if (index >= count) break;
      const int id = ids[static_cast<size_t>(index)];
      const float y0 = 32.0f + 24.0f * static_cast<float>(row);
      const bool sel = index == cur;
      plate(id, 42, 47.0f + 24.0f * static_cast<float>(row));
      // Name centred on x 0x84 (style 0x81), colour 0x909090 / 0x7A6AA5 when selected.
      RT(0x81, 0x84, 0x34 + 24.0f * static_cast<float>(row), element_name(id), sel ? 0x7A6AA5u : 0x909090u);
      // price "%5d" at (0xE4, 0x34 + 24 r): dx 0xF - 4d, style 0x91 (JP 4)
      const int price = static_cast<int>(buying ? shop::element_price(*gs, id) : shop::element_sell_unit(*gs, id));
      // Played from the discs: "%5d" in big sheet digits from x 0xE4 (USA 0xDC).
      if (!texs.hd()) SpriteText(fmt("%5d", price), usa_disc() ? 0xDC : 0xE4, y0 + 20, true);
      else RT(lang_index() == 5 ? 4 : 0x91, static_cast<float>(0xE4 + 0xF - 4 * digit_count(price)), y0 + 20, fmt("%5d", price));
    }
    marker(20, 52.0f + 24.0f * static_cast<float>(cur - scroll), stage == Stage::List);
    group(Right);
    if (stage == Stage::Quantity && count > 0) {
      const int id = ids[static_cast<size_t>(cur)];
      long long total = buying ? static_cast<long long>(shop::element_price(*gs, id)) * qty : shop::element_sell_total(*gs, id, qty);
      qty_window(0x801DF558, 0x801DF560, !buying, total, qty);
      message(ss(buying ? 0x801DF4D6 : 0x801DF4E6));
    } else if (stage == Stage::List) {
      message(ss(buying ? 0x801DF4D5 : 0x801DF4E5));
    }
  }

  // ---- blacksmith lists
  // Party strip at (0xE6, 0x13A): the plate frame at (x - 3, y - 8), 270 x 107,
  // then the 44 character records r (11 x 4, 24 px pitch): face (hd/face) in 0x707070,
  // 0 when not recruited, 0x303030 when the cursor item cannot be equipped by r; on a bright face the smithy mark
  // (hd/menu/smithy.png): weapon / armour n = 3 when it is the
  // one worn, else 1 when the item's power is higher than the worn one's, 2 when lower; accessory n = 3 when worn in any of the 3 slots.
  void party_strip(int item) {
    const bool disc = !texs.hd();
    if (disc) {
      if (Tex* plate_frame = texs.sheet("main", 173)) Img(plate_frame, SX(230 + plate_frame->ox), SY(314 + plate_frame->oy), SX(plate_frame->w), SY(plate_frame->h));
    } else if (Tex* plate_frame = texs.shape(173, lang)) {
      Img(plate_frame, SX(230 - 3), SY(314 - 8), SX(plate_frame->w / 4.0f), SY(plate_frame->h / 4.0f));
    }
    if (!rules || !rules->tables) return;
    const data::GameTables& tb = *rules->tables;
    const data::ItemInfo* ii = item >= 0 && item < static_cast<int>(tb.item_info.size()) ? &tb.item_info[static_cast<size_t>(item)] : nullptr;
    auto power = [&](int id) { return id >= 0 && id < static_cast<int>(tb.gear.size()) ? tb.gear[static_cast<size_t>(id)].power() : 0; };
    Tex* smithy = disc ? nullptr : texs.load("hd/menu/smithy.png");
    strip_top = std::clamp(strip_top, 0, std::max(0, strip_rows() - kStripRows));
    for (int place = 0; place < kStripRows * kStripColumns; ++place) {
      const int character = gs->roster_at(strip_top * kStripColumns + place);
      if (character < 0) continue;
      const float x = 230.0f + 24.0f * static_cast<float>(place % kStripColumns), y = 314.0f + 24.0f * static_cast<float>(place / kStripColumns);
      const save::SaveChar& ch = gs->slot.chars[static_cast<size_t>(character)];
      int brightness = 0x70;
      if (!gs->slot.recruited(character)) brightness = 0;
      else if (!ii || !ii->can_equip(character)) brightness = 0x30;
      strip_face(character, x, y, brightness);
      if (item <= 0 || brightness != 0x70 || !ii) continue;
      int mark = 0;
      const int ik = ii->cat & 0xF;
      if (ik == 0 || ik == 1) {
        const int worn = ik == 0 ? ch.weapon : ch.armour;
        if (worn == item) mark = 3;
        else if (power(worn) > power(item)) mark = 2;
        else if (power(worn) < power(item)) mark = 1;
      } else if (ik == 2) {
        for (int k = 0; k < 3; ++k)
          if (ch.accessory[static_cast<size_t>(k)] == item) mark = 3;
      }
      if (!mark) continue;
      // The disc's marks are frames 52..54 of the same sheet, at their own offsets from the face.
      if (disc) {
        if (Tex* tex = texs.sheet("face", 51 + mark)) Img(tex, SX(x + tex->ox), SY(y + tex->oy), SX(tex->w), SY(tex->h));
        continue;
      }
      if (!smithy) continue;
      // The three mark rects in smithy.png (480 x 1024): (236, 972, 36, 40), (332, 972, 36, 40), (440, 972, 24, 36).
      static const float kU[3] = {236, 332, 440}, kMw[3] = {36, 36, 24}, kMh[3] = {40, 40, 36};
      const int mark_index = mark - 1;
      Img(smithy, SX(x), SY(y), SX(kMw[mark_index] / 4.0f), SY(kMh[mark_index] / 4.0f), kU[mark_index] / smithy->w, 972.0f / smithy->h,
          (kU[mark_index] + kMw[mark_index]) / smithy->w, (972.0f + kMh[mark_index]) / smithy->h);
    }
    if (strip_top > 0) scroll_arrow(497, 310, true);
    if (strip_top + kStripRows < strip_rows()) scroll_arrow(497, 408, false);
  }
  // The party strip: rows of 11 characters (GameState::roster_at), 4 shown from strip_top; the game's 44 fill it exactly, the
  // characters mods add follow in more rows (L2 / R2, the right stick or ScrollUp / ScrollDown scroll a row, arrows at the edge).
  static constexpr int kStripColumns = 11, kStripRows = 4;
  int strip_top = 0;
  // L2 / R2 held on the last poll (a scroll per press).
  bool strip_l2_held = false, strip_r2_held = false;
  int strip_rows() const { return gs ? (gs->roster_rows() + kStripColumns - 1) / kStripColumns : 0; }
  bool strip_scrolls() const { return !closed && operation == Operation::Forge && !compare.on && strip_rows() > kStripRows; }
  // A character mods add in its own body: its face by name (hd/face/<2021 | 1999>/<name>.png) when its mod adds one.
  const Tex* own_face(int character) {
    if (!gs || !gs->own_body(character)) return nullptr;
    const std::string path = std::string(mode == ArtMode::Original ? "hd/face/1999/" : "hd/face/2021/") +
                             data::table_rows().name_of("char", static_cast<size_t>(character)) + ".png";
    return vfs->added(path) ? texs.load(path) : nullptr;
  }
  // A face of the party strip, 24 x 24 units at (x, y) and PS1 brightness `brightness`: a character mods add, its own face (own_face);
  // else the smithy sheet's face frame (model id + 1, frames 1..0x33) played from the discs, else face_tex.
  void strip_face(int character, float x, float y, int brightness) {
    if (const Tex* own = own_face(character)) {
      Img(own, SX(x), SY(y), SX(24), SY(24), 0, 0, 1, 1, grey(brightness));
      return;
    }
    const int frame_no = (gs->slot.chars[static_cast<size_t>(character)].model_id & 0xFF) + 1;
    if (frame_no < 1 || frame_no > 0x33) return;
    if (!texs.hd()) {
      if (Tex* face = texs.sheet("face", frame_no)) Img(face, SX(x + face->ox), SY(y + face->oy), SX(face->w), SY(face->h), 0, 0, 1, 1, grey(brightness));
    } else if (const Tex* face = face_tex(frame_no - 1)) {
      Img(face, SX(x), SY(y), SX(24), SY(24), 0, 0, 1, 1, grey(brightness));
    }
  }

  // ---- gear compare panel ([Enhancements] EquipCompare)
  // The panel's own words by language (en fr it de es jp); the stat captions are the Equip screen's (cmnmes).
  enum CompareText { kEquipped, kCannotEquip, kNoChange, kOneOther, kOthers, kCompareTexts };
  static constexpr const char* kCompareText[kCompareTexts][6] = {
      {"Equipped", "Équipé", "Equipaggiato", "Ausgerüstet", "Equipado", "装備中"},
      {"Can't equip", "Non équipable", "Non equipaggiabile", "Nicht ausrüstbar", "No equipable", "装備できない"},
      {"No change", "Aucun changement", "Nessuna modifica", "Keine Änderung", "Sin cambios", "変化なし"},
      {"Also usable by: 1 other", "Aussi pour : 1 autre", "Usabile anche da: 1 altro", "Auch für: 1 weitere Person", "También para: 1 más",
       "ほかに1人が装備できる"},
      {"Also usable by: %d others", "Aussi pour : %d autres", "Usabile anche da: %d altri", "Auch für: %d weitere Personen",
       "También para: %d más", "ほかに%d人が装備できる"},
  };
  std::string compare_text(CompareText which, int count = 0) {
    char buffer[96];
    std::snprintf(buffer, sizeof buffer, kCompareText[which][std::clamp(lang_index(), 0, 5)], count);
    return buffer;
  }
  // The page button's glyph (Square, wherever the player's button map put it), 16 x 16 units at (x, y): the disc's sheet glyph played
  // from the discs or with the PS1 textures, the keyboard key cap after keyboard input, else the pad glyph.
  void page_glyph(float x, float y) {
    const int button = platform::map_source(platform::active_map(), 2) & 7;
    if (!texs.hd() || ps1_on()) {
      if (Tex* tex = texs.sheet("main", 0x7C + button)) {
        const float k = 16.0f / 24.0f;
        Img(tex, SX(x + tex->ox * k), SY(y + tex->oy * k), SX(tex->w * k), SY(tex->h * k));
      }
      return;
    }
    static const char* const kAtlas[6] = {"e", "f", "i", "g", "s", "j"};
    if (kb_mode) {
      if (Tex* tex = texs.load(std::string("ui/keyboard_") + kAtlas[std::clamp(lang_index(), 0, 5)] + ".png")) {
        const int cell = platform::keyboard_cell(platform::action_vk(platform::button_action(button)));
        Img(tex, SX(x), SY(y), SX(16), SY(16), static_cast<float>(cell & 15) / 16.0f, static_cast<float>(cell >> 4) / 7.0f,
            static_cast<float>((cell & 15) + 1) / 16.0f, static_cast<float>((cell >> 4) + 1) / 7.0f);
      }
    } else if (Tex* tex = texs.load("ui/gamepad.png")) {
      const int cell = platform::pad_glyph_cell(button), column = cell % 13, row = (cell / 13) * 2 + 1;
      Img(tex, SX(x), SY(y), SX(16), SY(16), static_cast<float>(column) / 13.0f, static_cast<float>(row) / 4.0f, static_cast<float>(column + 1) / 13.0f,
          static_cast<float>(row + 1) / 4.0f);
    }
  }
  // An up or down arrow, 7 x 6 units, its top-left corner at (x, y).
  void stat_arrow(float x, float y, bool up, u32 colour) {
    for (int i = 0; i < 6; ++i) {
      const float width = 7.0f * static_cast<float>(up ? i + 1 : 6 - i) / 6.0f;
      rect(SX(x + (7.0f - width) * 0.5f), SY(y + static_cast<float>(i)), SX(width), SY(1) + 0.6f, colour);
    }
  }
  // The panel in the party strip's frame (frame 173 at (230, 314)) for the highlighted piece `item` (weapon, armour or accessory): three
  // rows 24 units apart, each a face (dimmed when the character cannot wear the piece) and up to three changed stats (caption, the
  // value with the piece, an arrow in the Equip screen's raised / lowered colour), or "Equipped", "Can't equip", "No change"; under them
  // "Also usable by: N others" and, with more than one page, the page button and "page/pages". Page 0 is the party.
  void compare_panel(int item) {
    if (!compare.on || !shop::is_gear(*gs, item)) return;
    if (!texs.hd()) {
      if (Tex* plate_frame = texs.sheet("main", 173)) Img(plate_frame, SX(230 + plate_frame->ox), SY(314 + plate_frame->oy), SX(plate_frame->w), SY(plate_frame->h));
    } else if (Tex* plate_frame = texs.shape(173, lang)) {
      Img(plate_frame, SX(230 - 3), SY(314 - 8), SX(plate_frame->w / 4.0f), SY(plate_frame->h / 4.0f));
    }
    int others = 0;
    const std::vector<int> order = shop::compare_order(*gs, item, &others);
    const int pages = (static_cast<int>(order.size()) + 2) / 3;
    int& page = compare_page(item);
    page = std::clamp(page, 0, std::max(0, pages - 1));
    // Caption keys of the caption table; without the table (played from the discs) the key itself in Japanese, else the English word.
    static const struct {
      const char* key;
      const char* en;
    } kCaption[6] = {{"攻撃力", "ATK."}, {"魔法攻撃", "M. ATT."}, {"命中率", "HIT%"}, {"防御力", "DEF."}, {"魔法防御", "M. DEF."}, {"回避率", "EVD%"}};
    for (int row = 0; row < 3; ++row) {
      const size_t index = static_cast<size_t>(page * 3 + row);
      if (index >= order.size()) break;
      const shop::GearCompare result = shop::gear_compare(*gs, order[index], item);
      const float y = 314.0f + 24.0f * static_cast<float>(row);
      strip_face(result.character, 230, y, result.wearable ? 0x70 : 0x30);
      if (!result.wearable || result.worn) {
        RT(1, 262, y + 4, compare_text(result.worn ? kEquipped : kCannotEquip), result.worn ? 0x808080u : 0x404040u);
        continue;
      }
      const std::vector<shop::StatChange> changes = shop::stat_changes(result.now, result.with);
      if (changes.empty()) RT(1, 262, y + 4, compare_text(kNoChange));
      for (size_t i = 0; i < std::min<size_t>(changes.size(), 3); ++i) {
        const shop::StatChange& change = changes[i];
        const float x = 262.0f + 78.0f * static_cast<float>(i);
        const bool up = change.with > change.now;
        const u32 colour = up ? 0x004E77u : 0x9F6D00u;
        const auto& caption = kCaption[static_cast<int>(change.stat)];
        const std::string word = cm(caption.key);
        RT(5, x, y + 7, word == caption.key && lang_index() != 5 ? std::string(caption.en) : word);
        RT(lang_index() == 5 ? 5 : 0x90, x + 63, y + 6, fmt("%d", change.with), colour, font::kRight);
        stat_arrow(x + 66, y + 9, up, ps1_colour(colour));
      }
    }
    RT(1, 236, 388, others == 1 ? compare_text(kOneOther) : compare_text(kOthers, others));
    if (pages > 1) {
      page_glyph(438, 389);
      RT(lang_index() == 5 ? 5 : 0x90, 458, 392, fmt("%d", page + 1) + "/" + fmt("%d", pages));
    }
  }

  // Face sprites: hd/face/<2021 | 1999>/NN_name.png by art mode. faces_listed: 1 = 2021, 2 = 1999.
  std::map<int, std::string> face_files;
  int faces_listed = 0;
  const Tex* face_tex(int character) {
    const bool classic = mode == ArtMode::Original;
    // Classic + Ps1ResUi: cdrom/face/<stem>.tim.
    if (ps1_on() && character >= 0 && character < 50)
      if (Tex* disc_face = texs.ps1("ps1:face" + std::to_string(character), [&] { return ps1::face(*vfs, character); })) return disc_face;
    if (faces_listed != (classic ? 2 : 1)) {
      faces_listed = classic ? 2 : 1;
      face_files.clear();
      const std::string pre = classic ? "face/1999/" : "face/2021/";
      for (const std::string& name : vfs->list("hd")) {
        if (name.rfind(pre, 0) != 0) continue;
        const std::string file = name.substr(10);
        if (file.size() > 3 && std::isdigit(static_cast<unsigned char>(file[0])) && std::isdigit(static_cast<unsigned char>(file[1])) && file[2] == '_')
          face_files[(file[0] - '0') * 10 + (file[1] - '0')] = "hd/" + name;
      }
    }
    const auto it = face_files.find(character);
    return it == face_files.end() ? nullptr : texs.load(it->second);
  }
  void build_smith_list() {
    const int row_count = static_cast<int>(ids.size());
    const int item = (row_count > 0 && cur < row_count) ? ids[static_cast<size_t>(cur)] : 0;
    const bool forge_like = operation == Operation::Forge || operation == Operation::Break;
    group(Left);
    if (forge_like) {
      Frame(154 + std::clamp(category, 0, 2), 20, 32);
      panel_caption(0x9A + std::clamp(category, 0, 2), 20, 32);
      // Played from the USA discs: messages 0x8E / 0x8F at (0x1E, 0x144 / 0x154), no caption; from the JP discs the count's unit at
      // (0xBE, 0x14C).
      if (!texs.hd() && usa_disc()) {
        RT(1, 0x1E, 0x144, usa_mess(0x8E));
        RT(1, 0x1E, 0x154, usa_mess(0x8F));
      } else {
        RT(1, 0x1E, 0x14C, ss(0x801DFAD0));
        RT(1, 0x50, 0x144, ss(0x801DFAD8));
        RT(1, 0x50, 0x154, ss(0x801DFAE4));
        if (!texs.hd()) RT(1, 0xBE, 0x14C, unit(0x801DFB08));
      }
      // "%2d" counts at (0xA0, 0x148 / 0x158): style 0x90, dy -2, dx by language and digit count; small sheet digits from the discs.
      if (item > 0) {
        auto count = [&](float y, int value) {
          if (!texs.hd()) return SpriteText(fmt("%2d", value), 0xA0, y, false);
          const bool one = digit_count(value) == 1;
          const int lang_idx = lang_index(),
                    dx = lang_idx == 5 ? (one ? 4 : 0) : lang_idx == 4 ? (one ? 0x26 : 0x22) : (one ? 0x18 : 0x14);
          RT(lang_idx == 5 ? 5 : 0x90, static_cast<float>(0xA0 + dx), y - 2, fmt("%2d", value));
        };
        count(0x148, shop::equipped_copies(*gs, item));
        count(0x158, gs->item_count(item));
      }
      if (scroll > 0) scroll_arrow(210, 50, true);
      if (scroll + kVisibleRows < std::max(row_count, kVisibleRows)) scroll_arrow(210, 302, false);
    } else {
      Frame(160 + std::clamp(category, 0, 2), 20, 32);
      panel_caption(0xA0 + std::clamp(category, 0, 2), 20, 32);
      if (scroll > 0) scroll_arrow(304, 50, true);
      if (scroll + kVisibleRows < std::max(row_count, kVisibleRows)) scroll_arrow(304, 312, false);
    }
    for (int row = 0; row < kVisibleRows; ++row) {
      const int index = scroll + row;
      if (index >= row_count) break;
      const int id = ids[static_cast<size_t>(index)];
      // Name at (0x44, 0x30 + 24 r), constant 0x808080 (the marker shows the row), style 0xAE.
      RT(0xAE, 0x44, 0x30 + 24.0f * static_cast<float>(row), item_name(id));
      // Sell price "%6d" at (0xC4, 0x32 + 24 r): dx 0x16 - 4d, style 0x91 (JP 4).
      if (!forge_like) {
        const int price = static_cast<int>(shop::gear_sell_price(*gs, id, 1));
        if (!texs.hd()) {
          SpriteText(fmt("%6d", price), 0xC4, 0x32 + 24.0f * static_cast<float>(row), true);
          continue;
        }
        RT(lang_index() == 5 ? 4 : 0x91, static_cast<float>(0xC4 + 0x16 - 4 * digit_count(price)), 0x32 + 24.0f * static_cast<float>(row),
           fmt("%6d", price));
      }
    }
    marker(30, 48.0f + 24.0f * static_cast<float>(cur - scroll), stage == Stage::List);
    group(Right);
    if (forge_like) {
      // material panel: forge (266x210) / disassemble (266x168) at (220,32)
      Frame(operation == Operation::Forge ? 157 : 159, 220, 32);
      // Played from the USA discs the caption is message 0x91 at (0x174, 0x1C) / 0x93 at (0x134, 0x1C); from the JP discs the
      // disassemble caption has a second part at (0x19C, 0x1C).
      if (!texs.hd() && usa_disc()) {
        RT(1, operation == Operation::Forge ? 0x174 : 0x134, 0x1C, usa_mess(operation == Operation::Forge ? 0x91 : 0x93));
      } else {
        RT(1, operation == Operation::Forge ? 364.0f : 300.0f, 0x1C, ss(operation == Operation::Forge ? 0x801DFAF8 : 0x801DFB0C));
        if (!texs.hd() && operation == Operation::Break) RT(1, 0x19C, 0x1C, ss(0x801DFB1C));
      }
      if (operation == Operation::Forge) {
        RT(1, 0x154, 0xD4, !texs.hd() && usa_disc() ? usa_mess(0x90) : ss(0x801DFAF0));
        // fee: 11-character grouped string at (0x174, 0xD8), style 0x90, dx 0x35 - 4d (JP 0x37 - 4d); "G" (0x1CC, 0xD8) dy +1.
        // The "No crafting cost" cheat makes it free.
        if (item > 0) {
          const u32 fee = platform::cheats().no_craft_cost ? 0u : static_cast<u32>(std::max(0LL, static_cast<long long>(shop::forge_cost(*gs, item))));
          const bool jp = lang_index() == 5;
          if (!texs.hd()) {
            SpriteAmount(fee, 0x174, 0xD8);
          } else {
            RT(jp ? 5 : 0x90, static_cast<float>(0x174 + (jp ? 0x37 : 0x35) - 4 * digit_count(fee)), 0xD8, grouped_gold(fee));
            RT(5, 0x1CC, jp ? 216.0f : 217.0f, U"G");
          }
        }
      }
      if (item > 0) {
        int material_index = 0;
        for (const shop::Mat& material : shop::recipe(*gs, item)) {
          if (material_index >= 32) break;
          // Name at (0xE4 + 0x80 (u & 1), 0x30 + 24 (u >> 1)), style 0xAF (JP 1), colour 0x303080 on a forge shortage;
          // at x + 0x50: need "%2d" (x, y + 2) or "-" (style 5) at (x + 2, y) when disassembling, "/" (x + 0x10, y + 2),
          // have "%2d" (x + 0x18, y + 2); numbers style 0x90 with dx 3 below 10.
          const float x = 228.0f + 128.0f * static_cast<float>(material_index & 1), y = 48.0f + 24.0f * static_cast<float>(material_index >> 1);
          const int have = gs->item_count(material.id);
          const bool shortage = operation == Operation::Forge && have < material.qty && !platform::cheats().no_craft_cost;
          const u32 col = shortage ? 0x303080u : 0x808080u;
          // drop_first removes the material glyph U+03B4.
          RT(lang_index() == 5 ? 1 : 0xAF, x, y, drop_first(item_name(material.id)), col);
          const float xb = x + 0x50;
          // Played from the discs: "%2d" small sheet digits at (x, y + 2) or the dash frame 0x9E at (x + 2, y), the slash frame 0x13 at
          // (x + 0x10, y), the stock at (x + 0x18, y + 2).
          if (!texs.hd()) {
            if (operation == Operation::Forge) SpriteText(fmt("%2d", std::min(material.qty, 99)), xb, y + 2, false, ps1_colour(col));
            else Sprite(0x9E, xb + 2, y, ps1_colour(col));
            Sprite(0x13, xb + 0x10, y, ps1_colour(col));
            SpriteText(fmt("%2d", std::min(have, 99)), xb + 0x18, y + 2, false, ps1_colour(col));
            ++material_index;
            continue;
          }
          const int nst = lang_index() == 5 ? 5 : 0x90;
          if (operation == Operation::Forge)
            RT(nst, xb + (std::min(material.qty, 99) < 10 ? 3.0f : 0.0f), y + 2, fmt("%2d", std::min(material.qty, 99)), col);
          else RT(5, xb + 2, y, U"-", col);
          RT(lang_index() == 5 ? 5 : 0xB0, xb + 0x10, y + 2, U"/", col);
          RT(nst, xb + 0x18 + (std::min(have, 99) < 10 ? 3.0f : 0.0f), y + 2, fmt("%2d", std::min(have, 99)), col);
          ++material_index;
        }
      }
      if (operation == Operation::Forge && !compare.on) party_strip(item);
    } else {
      // trade-in: info panel with Stock / No. equipped / No. stockpiled and the item description
      // Played from the USA discs: messages 0x8E / 0x8F at (0x12E, 0x9D / 0xAF), the counts from x 0x1AE, the description from
      // x 0x12E, no caption; from the JP discs the count's unit at (0x1DC, 0xA7).
      const bool usa = !texs.hd() && usa_disc();
      Frame(133, info_panel_x(), 70);
      if (usa) {
        RT(1, 0x12E, 0x9D, usa_mess(0x8E));
        RT(1, 0x12E, 0xAF, usa_mess(0x8F));
      } else {
        RT(1, 0x142, 0xA6, ss(0x801DFAD0));
        RT(1, 0x172, 0x9D, ss(0x801DFAD8));
        RT(1, 0x172, 0xAF, ss(0x801DFAE4));
        if (!texs.hd()) RT(1, 0x1DC, 0xA7, unit(0x801DFB08));
      }
      // "%2d" counts at (0x1C2, 0xA1 / 0xB3): style 0x90, dy -2, dx by language; small sheet digits from the discs.
      if (item > 0) {
        auto count = [&](float y, int value) {
          if (!texs.hd()) return SpriteText(fmt("%2d", value), usa ? 0x1AE : 0x1C2, y, false);
          static const int kOne[6] = {13, 19, 5, -12, 0x21, 4}, kMore[6] = {10, 16, 2, -15, 0x1E, 0};
          const int lang_idx = std::clamp(lang_index(), 0, 5), dx = digit_count(value) == 1 ? kOne[lang_idx] : kMore[lang_idx];
          RT(lang_idx == 5 ? 5 : 0x90, static_cast<float>(0x1C2 + dx), y - 2, fmt("%2d", value));
        };
        count(0xA1, shop::equipped_copies(*gs, item));
        count(0xB3, gs->item_count(item));
        // description: one entry waa_spec row item * 3 at (0x142, 0x5E), style 0x8F (the 0x6E / 0x7E slots stay empty)
        goods_description(item, usa ? 0x12E : 0x142);
      }
    }
    compare_panel(item);
    // messages / Yes-No rows / quantity window
    if (stage == Stage::Confirm) {
      if (operation == Operation::Forge) message(ss(0x801DF834), 0x71);
      else message(ss(0x801DF95C), 0x72);
      RT(1, 0x150, 0x10E + 16, ss(0x801DF8A0));
      RT(1, 0x150, 0x10E + 32, ss(0x801DF8AC));
      marker(336 - 4, 286.0f + 16.0f * static_cast<float>(conf_cur), true);
    } else if (stage == Stage::Quantity) {
      qty_window(0x801DFB28, 0x801DFB30, false, item > 0 ? shop::gear_sell_price(*gs, item, qty) : 0, qty);
      message(ss(0x801DF859));
    } else if (stage == Stage::List) {
      static const u32 kF[3] = {0x801DF892, 0x801DF893, 0x801DF894}, kD[3] = {0x801DF846, 0x801DF847, 0x801DF848}, kS[3] = {0x801DF856, 0x801DF857, 0x801DF858};
      const int clamped_category = std::clamp(category, 0, 2);
      message(ss(operation == Operation::Forge ? kF[clamped_category] : operation == Operation::Break ? kD[clamped_category] : kS[clamped_category]));
    }
  }

  // ===================================================== trading post
  // Per frame: state 0 greeting (banner + "Welcome!"), 1 goods list ("Exchange Rate" panel + info panel), 2 Element offer
  // (offer list, "levels' worth to go", "Make the exchange?"). Prompts at (0x150, 0x10E). Text goes through the shop list, same
  // path in both art modes.
  // kTradeCol: the colour dot of each colour index (green .. blue).
  static constexpr u32 kTradeCol[6] = {0x008000, 0x808080, 0x000000, 0x000080, 0x008080, 0x800000};
  // Drops the first character (the material glyph U+03B4).
  static std::u32string drop_first(std::u32string str) {
    if (!str.empty()) str.erase(0, 1);
    return str;
  }
  // The goods id / element id under the cursor (0 = none).
  int trade_goods() const { return trade.goods_cur >= 0 && trade.goods_cur < 16 ? trade.row.goods[static_cast<size_t>(trade.goods_cur)] : 0; }
  const shop::TradeSlot& trade_slot() const { return trade.row.slot[static_cast<size_t>(std::clamp(trade.goods_cur, 0, 15))]; }
  int trade_element(int index) const {
    return index >= 0 && index < static_cast<int>(trade.elements.size()) ? trade.elements[static_cast<size_t>(index)] : 0;
  }
  // Opens the shop's trade.bin row at state 0; the cursors start at 0.
  void trade_open() {
    trade = Trade{};
    trade.row = shop::trade_row(shop_data, shop_id);
    trade.offered.assign(192, 0);
    std::string goods_text;
    for (int i = 0; i < 16; ++i)
      if (trade.row.goods[static_cast<size_t>(i)] > 0)
        goods_text += std::format("{}(mask {:#x} lv {}) ", trade.row.goods[static_cast<size_t>(i)], trade.row.slot[static_cast<size_t>(i)].mask,
                                  trade.row.slot[static_cast<size_t>(i)].need);
    log::info("trade: row {} goods {}", shop_id, goods_text);
  }
  void trade_log_stock(const char* when) {
    std::string offer_text;
    for (int k = 0; k < trade.element_rows; ++k)
      if (const int id = trade_element(k); id > 0)
        offer_text += std::format("{}:{}x{} ", id, rules ? rules->el_level(id) : 0, shop::element_stock(*gs, id));
    log::info("trade: {} goods {} stock {}, offer list {}", when, trade_goods(), shop::item_stock(*gs, trade_goods()), offer_text);
  }
  void trade_update(const Nav& nav) {
    // State 0: greeting.
    if (trade.stage == 0) {
      if (nav.ok) {
        sfx(8);
        trade.row = shop::trade_row(shop_data, shop_id);
        trade.prepared = 0;
        trade.stage = 1;
        trade.goods_cur = 0;
        log::info("trade: goods list ({} entries)", trade.row.count);
      } else if (nav.cancel) {
        sfx(6);
        closed = true;
        log::info("trade: closed");
      }
      return;
    }
    // State 1: goods list; one goods name is prepared per frame, then the 3 description lines (0x10..0x12).
    if (trade.stage == 1) {
      if (trade.prepared < 0x10) trade.prepared = trade.row.goods[static_cast<size_t>(trade.prepared)] > 0 ? trade.prepared + 1 : 0x10;
      else if (trade.prepared < 0x13) ++trade.prepared;
      const bool go = trade.prepared > 0xF;
      if (nav.up && go) {
        trade.goods_cur = std::max(0, trade.goods_cur - 1);
        trade.prepared = 0x10;
        sfx(1);
      }
      if (nav.down && go) {
        trade.goods_cur = std::max(0, std::min(trade.row.count - 1, trade.goods_cur + 1));
        trade.prepared = 0x10;
        sfx(1);
      }
      if (nav.ok && go) {
        sfx(8);
        trade.elements = shop::trade_elements(*gs, &trade.element_rows);
        trade.stage = 2;
        trade.confirm = false;
        trade.prepared = trade.offer_top = trade.scroll_dir = 0;
        trade.offered.assign(192, 0);
        trade_log_stock("offer");
      }
      if (nav.cancel) {
        trade.stage = 0;
        sfx(6);
      }
      if (nav.page && go) page_compare(trade_goods());
      return;
    }
    // State 2: Element offer; one row name is prepared per frame (after a scroll only the new row 0 / 10).
    if (trade.prepared < 11) {
      const int row = trade.scroll_dir == 1 ? 0 : trade.scroll_dir == 2 ? 10 : trade.prepared;
      trade.prepared = trade_element(trade.offer_top + row) > 0 ? trade.prepared + 1 : 11;
      if (trade.prepared >= 11) trade.scroll_dir = 0;
    }
    const shop::TradeSlot& goods_slot = trade_slot();
    int sum = shop::offer_levels(*gs, trade.elements, trade.offered);
    if (!trade.confirm) {
      const bool go = trade.prepared > 10;
      if (nav.up && go) {
        sfx(1);
        trade.prepared = 11;
        if (--trade.offer_cur < 0) {
          if (trade.offer_top > 0) {
            --trade.offer_top;
            trade.prepared = 0;
            trade.scroll_dir = 1;
          }
          trade.offer_cur = 0;
        }
      }
      if (nav.down && go) {
        sfx(1);
        trade.prepared = 11;
        if (++trade.offer_cur < 11) {
          // No move onto an empty row.
          if (trade_element(trade.offer_top + trade.offer_cur) == 0) --trade.offer_cur;
        } else {
          const int last = trade.element_rows - 11;
          if (trade.offer_top + 1 <= last) {
            ++trade.offer_top;
            trade.prepared = 0;
            trade.scroll_dir = 2;
          }
          trade.offer_cur = 10;
        }
      }
      // Circle with auto-repeat: holding it keeps adding. Sound 8 on every press, also on a refused row.
      if (nav.ok_rep && trade.prepared > 10) {
        sfx(8);
        const int element_index = trade.offer_top + trade.offer_cur, id = trade_element(element_index);
        if (shop::trade_accepts(*gs, goods_slot.mask, id) && sum < goods_slot.need) {
          int& offered_count = trade.offered[static_cast<size_t>(element_index)];
          if (shop::element_stock(*gs, id) != offered_count) ++offered_count;
          sum = shop::offer_levels(*gs, trade.elements, trade.offered);
          if (goods_slot.need <= sum) {
            trade.confirm_frames = 0;
            trade.confirm = true;
            trade.yes_no = 0;
          }
        }
      }
      // Back to the goods list; the offer is cleared on the next visit.
      if (nav.cancel) {
        sfx(6);
        trade.row = shop::trade_row(shop_data, shop_id);
        trade.prepared = 0;
        trade.stage = 1;
      }
      return;
    }
    ++trade.confirm_frames;
    if (nav.up || nav.down) {
      sfx(1);
      trade.yes_no ^= 1;
    }
    if (nav.ok && trade.confirm_frames > 0x1E) {
      if (trade.yes_no == 0) {
        const int goods = trade_goods(), before = shop::item_stock(*gs, goods);
        if (!shop::trade_commit(*gs, trade.elements, trade.offered, goods)) {
          sfx(0x18);
        } else {
          sfx(0x1B);
          log::info("trade: traded {} levels for goods {} (stock {} -> {})", sum, goods, before, shop::item_stock(*gs, goods));
          trade_log_stock("after");
        }
      } else {
        sfx(8);
      }
      std::fill(trade.offered.begin(), trade.offered.end(), 0);
      trade.confirm = false;
    }
    if (nav.cancel) {
      std::fill(trade.offered.begin(), trade.offered.end(), 0);
      sfx(6);
      trade.confirm = false;
    }
  }

  // "Exchange Rate" panel at (0x14, 0x20), one row per entry at y = 0x44 + 18 i: the goods name (first character dropped, ":" added,
  // style 0x82 = right edge at 0x92, 0x94 on the JP discs), the colour column at 0x94 (a colour dot from kTradeCol, or a text for mask 0) and the level
  // sum "%d" at (0xA4, y) (style 0x98).
  // Played from the discs the colour dot is frame 0x5A in the colour; on the USA discs the caption is message 0x87, the name ends at
  // x 0x90 with ":" there, and the level sum is in USA digits from x 0xA4.
  void trade_goods_list() {
    const bool usa = !texs.hd() && usa_disc();
    Frame(144, 0x14, 0x20);
    RT(1, 0x24, 0x2C, usa ? usa_mess(0x87) : ss(0x801DF784));
    const int entry_count = std::min(trade.row.count, 16);
    for (int i = 0; i < entry_count; ++i) {
      const float y = 0x44 + 18.0f * static_cast<float>(i);
      const shop::TradeSlot& entry = trade.row.slot[static_cast<size_t>(i)];
      if (usa) {
        if (const int goods = trade.row.goods[static_cast<size_t>(i)]; goods > 0) RT(1, 0x90, y, drop_first(item_name(goods)), 0x808080, font::kRight);
        RT(1, 0x90, y, U":");
        if (const int colour = shop::colour_index(entry.mask); colour != 0) Sprite(0x5A, 0x94, y, ps1_colour(kTradeCol[colour - 1]));
        usa_number(fmt("%d", entry.need), 0xA4, y);
        continue;
      }
      if (const int goods = trade.row.goods[static_cast<size_t>(i)]; goods > 0)
        RT(0x82, texs.hd() ? 146.0f : 148.0f, y, drop_first(item_name(goods)) + (lang_index() == 5 ? U"：" : U":"));
      const int colour = shop::colour_index(entry.mask);
      if (colour == 0) RT(1, 0x94, y, ss(0x801DF7C4));
      else if (!texs.hd()) Sprite(0x5A, 0x94, y, ps1_colour(kTradeCol[colour - 1]));
      else RT(0x10001, 0x94, y, U"●", kTradeCol[colour - 1]);
      RT(0x98, 0xA4, y, full_width(fmt("%d", entry.need)));
    }
  }
  // Info panel at (0x13A, 0x46) (description, "No. in Stock" + "%9d"), colour box at (0x146, 200) ("All Element
  // Colors" / "<colour> Elements only!" merged under the 5-cell strip at (0x14E, 0xD2), style 0xB5) and "<need> levels' worth".
  // The USA discs' trading-post info panel (frame 133 at x 0x12C): the description's three lines from (0x134, 0x5E), message 0x88 at
  // (0x134, 0xA6) with the stock "%9d" in USA digits from x 0x17C, the colour condition at (0x14E, 0xD2) (message 0xAA + colour, then
  // message 0x89 after it; 0x8A for any colour), the need "%5d" from x 0x146 and message 0x8B at x 0x176 on row 0xE4.
  void trade_info_usa() {
    Frame(133, 0x12C, 0x46);
    Frame(145, 0x146, 200);
    if (const int goods = trade_goods(); goods > 0) {
      const std::string spec = table_row("waa_spec", goods * 3);
      size_t start = 0;
      for (float y = 0x5E; start <= spec.size(); y += 0x10) {
        const size_t end = spec.find('\n', start);
        RT(1, 0x134, y, spec.substr(start, end == std::string::npos ? std::string::npos : end - start));
        if (end == std::string::npos) break;
        start = end + 1;
      }
    }
    RT(1, 0x134, 0xA6, usa_mess(0x88));
    usa_number(fmt("%9d", shop::item_stock(*gs, trade_goods())), 0x17C, 0xA7);
    if (const int colour = shop::colour_index(trade_slot().mask); colour != 0) {
      const std::u32string name = utf32(usa_mess(0xAA + colour));
      RT(1, 0x14E, 0xD2, name);
      fonts.prepare(font::kBn, name);
      RT(1, 0x14E + fonts.measure(font::kBn, name, 2.5f / render::TextBatch::kPs1PixelScale) / 2.5f, 0xD2, usa_mess(0x89));
    } else {
      RT(1, 0x14E, 0xD2, usa_mess(0x8A));
    }
    usa_number(fmt("%5d", trade_slot().need), 0x146, 0xE4);
    RT(1, 0x176, 0xE4, usa_mess(0x8B));
  }
  void trade_info() {
    if (!texs.hd() && usa_disc()) return trade_info_usa();
    const bool jp = lang_index() == 5;
    const int lang_idx = std::clamp(lang_index(), 0, 5);
    Frame(133, 0x13A, 0x46);
    Frame(145, 0x146, 200);
    const int goods = trade_goods();
    // Description: waa_spec row goods * 3 at (0x142, 0x5E), style 0x8F.
    if (goods > 0) goods_description(goods, 0x142);
    // "No. in Stock"
    RT(1, 0x142, 0xA6, ss(0x801DF73C));
    RT(1, 0x1DC, 0xA7, texs.hd() ? utf32(ss(0x801DF735)) : unit(0x801DF734));
    // Stock "%9d" at (0x13A, 0xA7): dx n < 10 ? 0x72 : 0x6E (JP 4 : 0), dy -2. Played from the JP discs the PS1's 16-px cells from
    // the point itself, as the need below and the offer list's remaining count.
    const bool cells = !texs.hd();
    const int stock = shop::item_stock(*gs, goods);
    if (cells) RT(0x98, 0x13A, 0xA7, full_width(fmt("%9d", stock)));
    else RT(0x98, static_cast<float>(0x13A + (stock < 10 ? (jp ? 4 : 0x72) : (jp ? 0 : 0x6E))), 0xA7 - 2, full_width(fmt("%9d", stock)));
    // Colour condition strip at (0x14E, 0xD2), x shifted per language. Played from the JP discs: the first five cells of the
    // post's title at (0x14E, 0xD2), then the colour's name in its colour at 0x19E and the "only" word at 0x1AE, or "all colours"
    // at 0x19E.
    const int colour = shop::colour_index(trade_slot().mask);
    if (!texs.hd()) {
      RT(1, 0x14E, 0xD2, utf32(ss(0x801DF688)).substr(0, 5));
      if (colour != 0) {
        RT(1, 0x19E, 0xD2, ss(0x801DF79C + 4u * static_cast<u32>(colour - 1)), kTradeCol[colour - 1]);
        RT(1, 0x1AE, 0xD2, ss(0x801DF77C));
      } else {
        RT(1, 0x19E, 0xD2, ss(0x801DF72C));
      }
    } else {
      static const int kDx0[6] = {0x20, 6, 0x10, 0x18, 0xB, 0xE};
      RT(0xB5, static_cast<float>(0x14E + kDx0[lang_idx]), 0xD2, ss(0x801DF689));
      if (colour == 0) {
        RT(0xB5, 0x14E, 0xD2, ss(0x801DF72D));
      } else {
        RT(1, 0x19E, 0xD2, ss(0x801DF79C + 4u * static_cast<u32>(colour - 1)), kTradeCol[colour - 1]);
        RT(0xB5, 0x14E, 0xD2, ss(0x801DF77C + static_cast<u32>(colour)));
      }
    }
    RT(1, 0x14E, 0xE4, ss(0x801DF794));
    // "levels' worth" label at (0x1BE, 0xE4): dx0 (JP 0 : -0x23) + per language, dy +1 (not JP).
    static const int kLw[6] = {-0xC, -0x3A, -0x36, -0xC, -0x36, 0};
    RT(1, static_cast<float>(0x1BE + (jp ? 0 : -0x23) + kLw[lang_idx]), 0xE4 + (jp ? 0.0f : 1.0f), ss(0x801DF774));
    // Need "%5d" at (0x16E, 0xE4): dx (L in 1, 2, 4 ? -0x2A : 0) + (n < 10 ? 4 : 0).
    const int need = trade_slot().need;
    if (cells) RT(0x98, 0x16E, 0xE4, full_width(fmt("%5d", need)));
    else
      RT(0x98, static_cast<float>(0x16E + ((lang_idx == 1 || lang_idx == 2 || lang_idx == 4) ? -0x2A : 0) + (need < 10 ? 4 : 0)), 0xE4,
         full_width(fmt("%5d", need)));
  }
  // Offer list at (0x14, 0x20); row r at y = 0x38 + 24 r: plate (colour sheet frame 3) at (0x4A, 0x33 + 24 r),
  // "Lv" at 0x32, level "%d" at 0x42, "x" + stock - offered (suji) at 0x100, "-" + offered at 0x118 in 0x7A6AA5, the name
  // centred on 0xA4 (style 0x81). Rows the entry's colour mask refuses are 0x404040.
  // Played from the discs: the "Lv" frame 0x92 at (0x32, y), the level in small digits from x 0x42, the stock and offered counts as
  // the "suji" sheet's "x" / "-" and digits from x 0x100 / 0x118; the USA discs draw the whole list 10 px further left.
  void trade_offer_list() {
    const bool disc = !texs.hd();
    const float saved_dx = group_dx;
    if (disc && usa_disc()) group_dx -= SX(10);
    Frame(147, 0x14, 0x20);
    panel_caption(0x93, 0x14, 0x20);
    if (trade.offer_top + 11 < trade.element_rows) scroll_arrow(0x132, 0x133, false);
    if (trade.offer_top > 0) scroll_arrow(0x132, 0x32, true);
    const int mask = trade_slot().mask;
    // Two digits; the tens digit only when non-zero.
    auto digits2 = [&](float x, float y, int value, u32 colour) {
      if (value / 10) RT(0x99, x + 8, y + 3, std::string(1, static_cast<char>('0' + value / 10 % 10)), colour);
      RT(0x99, x + 16, y + 3, std::string(1, static_cast<char>('0' + value % 10)), colour);
    };
    for (int row = 0; row < 11; ++row) {
      const int element_index = trade.offer_top + row;
      if (element_index >= trade.element_rows) break;
      const int id = trade_element(element_index);
      if (id <= 0) continue;
      const bool ok = shop::trade_accepts(*gs, mask, id);
      const u32 c12 = ok ? 0x808080u : 0x404040u, c14 = ok ? (row == trade.offer_cur ? 0x7A6AA5u : 0x909090u) : 0x404040u;
      const float y = 0x38 + 24.0f * static_cast<float>(row);
      plate_indexed(shop::colour_index(rules ? rules->el_colour(id) : 0), 0x4A, 0x33 + 24.0f * static_cast<float>(row), c12);
      if (disc) {
        const int offered = trade.offered[static_cast<size_t>(element_index)];
        Sprite(0x92, 0x32, y, ps1_colour(c12));
        SpriteText(fmt("%d", rules ? rules->el_level(id) : 0), 0x42, y, false, ps1_colour(c12));
        SujiCount(10, std::clamp(shop::element_stock(*gs, id) - offered, 0, 99), 0x100, y, ps1_colour(c12));
        if (offered) SujiCount(2, offered, 0x118, y, ps1_colour(0x7A6AA5));
        RT(0x81, 0xA4, y, element_name(id), c14);
        continue;
      }
      RT(5, 0x32, y, U"Lv", c12);
      RT(lang_index() == 5 ? 5 : 0x90, 0x42, y, fmt("%d", rules ? rules->el_level(id) : 0), c12);
      const int offered_count = trade.offered[static_cast<size_t>(element_index)];
      RT(9, 0x100, y + 3, U"x", c12);
      digits2(0x100, y, std::clamp(shop::element_stock(*gs, id) - offered_count, 0, 99), c12);
      if (offered_count) {
        RT(8, 0x118, y, U"-", 0x7A6AA5u);
        digits2(0x118, y, offered_count, 0x7A6AA5u);
      }
      RT(0x81, 0xA4, y, element_name(id), c14);
    }
    group_dx = saved_dx;
  }
  void build_trading() {
    const int lang_idx = std::clamp(lang_index(), 0, 5);
    if (trade.stage == 0) {
      group(Right);
      banner(title_text());
      RT(1, 0x150, 0x10E, ss(0x801DF6DC));
      RT(1, 0x150, 0x11E, ss(0x801DF6B4));
      RT(1, 0x150, 0x12E, ss(0x801DF6C8));
    } else if (trade.stage == 1) {
      group(Left);
      trade_goods_list();
      group(Right);
      trade_info();
      RT(1, 0x150, 0x10E, ss_jp_part(0x801DF6EC));
      RT(1, 0x150, 0x11E, texs.hd() || usa_disc() ? ss(0x801DF6F9) : ss_prg(0x801DF6F8));
      compare_panel(trade_goods());
      group(Left);
      marker(0x1E, 0x46 + 18.0f * static_cast<float>(trade.goods_cur), true);
    } else {
      group(Left);
      trade_offer_list();
      group(Right);
      trade_info();
      group(Left);
      const int sum = shop::offer_levels(*gs, trade.elements, trade.offered), need = trade_slot().need;
      // Status line at (0x26, 0x14E): dx by language, no style remap.
      static const int kDx[6] = {0x41, 0x41, 0x24, 0x41, 0x24, 0};
      if (!texs.hd() && usa_disc()) {
        // USA discs: the remaining "%5d" in USA digits from x 0x26 and message 0x8C at x 0x53, or message 0x8D.
        if (sum < need) {
          usa_number(fmt("%5d", need - sum), 0x26, 0x14E);
          RT(1, 0x53, 0x14E, usa_mess(0x8C));
        } else {
          RT(1, 0x26, 0x14E, usa_mess(0x8D));
        }
      } else if (sum < need) {
        // "levels' worth to go"
        RT(1, static_cast<float>(0x26 + kDx[lang_idx]), 0x14E, ss_jp_part(0x801DF760));
        RT(1, 0xB6, 0x14E, ss(0x801DF76C));
        // Remaining "%5d" at (0x66, 0x14E), dy -1.
        const int remaining = need - sum;
        const int dx = lang_idx == 5 ? (remaining < 10 ? 0 : -4) : (remaining < 10 ? 4 : 0) - ((lang_idx == 2 || lang_idx == 4) ? 0x3D : 0x20);
        if (!texs.hd()) RT(0x98, 0x66, 0x14E, full_width(fmt("%5d", remaining)));
        else RT(0x98, static_cast<float>(0x66 + dx), 0x14E - 1, full_width(fmt("%5d", remaining)));
      } else {
        // "Required Lv reached"
        RT(1, static_cast<float>(0x26 + kDx[lang_idx]), 0x14E, ss_jp_part(0x801DF668));
        RT(1, 0xA6, 0x14E, ss(0x801DF67C));
      }
      if (!trade.confirm) {
        marker(0x14, 0x38 + 24.0f * static_cast<float>(trade.offer_cur), true);
        group(Right);
        RT(1, 0x150, 0x10E, ss(0x801DF6A0));
        RT(1, 0x150, 0x11E, ss(0x801DF708));
        RT(1, 0x150, 0x12E, ss(0x801DF718));
      } else {
        group(Right);
        marker(0x150, 0x11E + 16.0f * static_cast<float>(trade.yes_no), true);
        // "Make the exchange?", then Yes / No
        RT(1, 0x150, 0x10E, ss(0x801DF6F8));
        RT(1, 0x170, 0x11E, ss(0x801DF7B4));
        RT(1, 0x170, 0x12E, ss(0x801DF7BC));
      }
    }
    footer();
  }

  // Classic art with [Video] Ps1ResUi: the whole shop is drawn into a target of the original menu's display size
  // (512 x 448 buffer; 432 of its rows map onto the canvas, so one PS1 pixel = one target pixel), scaled up nearest.
  // Widescreen: the target grows with the canvas (512 + 3.2 e texels for e columns per side) and is shown in the window rectangle of
  // the widened 240-row frame.
  void draw(const render::Frame& frame, float vw, float vh, bool resume) {
    if (closed || !gs || !ready) return;
    spread = 4.0f * layout_cols;
    render::Frame lf;
    if (ps1_menus()) {
      const float canvas_w = kCanvasW + 8.0f * canvas_cols;
      Ps1Display display = kShop;
      display.w = static_cast<u32>(std::lround(static_cast<float>(display.w) * canvas_w / kCanvasW));
      // The window is cleared first: the target covers the picture only, and the field's own edge columns can lie just outside it.
      sprites->begin(frame, vw, vh, resume);
      sprites->draw(texs.white_set(), 0, 0, vw, vh, 0, 0, 1, 1, rgb(0, 0, 0, 255));
      sprites->end();
      resume = true;
      if (lowres.begin(frame, display, text, lf, canvas_w, kCanvasH)) {
        draw_view(lf, canvas_w, kCanvasH, resume, true);
        if (canvas_cols > 0.0f) {
          const render::Letterbox letterbox = render::Letterbox::wide(vw, vh, canvas_cols);
          const render::Letterbox::Rect target_rect{letterbox.left(), letterbox.oy, letterbox.width(), render::kLayerH * letterbox.scale};
          lowres.end(frame, vw, vh, &target_rect);
        } else {
          lowres.end(frame, vw, vh);
        }
        return;
      }
    }
    draw_view(frame, vw, vh, resume, false);
  }
  // `in_pass`: vw x vh is the widened canvas itself (zoom 1; canvas x = 0 sits 4 units per widescreen column in). Otherwise the window:
  // RDE's canvas over the field (render::overlay_fit, drawn in a view whose y unit is sy / sx pixels so one zoom serves both axes),
  // or with widescreen the widened frame's zoom (a quarter of the layer-column scale) and origin. The 4:3 fit cuts everything after
  // the clear at the canvas's sides.
  void draw_view(const render::Frame& frame, float vw, float vh, bool resume, bool in_pass) {
    const bool clipped = !in_pass && canvas_cols <= 0.0f;
    float flat = 1.0f;
    if (in_pass) {
      zoom = 1.0f, ox = reach = 4.0f * canvas_cols, oy = 0.0f;
    } else if (canvas_cols > 0.0f) {
      const render::Letterbox letterbox = render::Letterbox::wide(vw, vh, canvas_cols);
      zoom = letterbox.scale * 0.25f, ox = letterbox.ox, oy = letterbox.oy;
      reach = -4.0f * letterbox.x0;
    } else {
      const render::OverlayFit fit = render::overlay_fit(vw, vh);
      flat = fit.sy / fit.sx;
      zoom = fit.sx, ox = fit.ox, oy = fit.oy / flat;
      reach = 0.0f;
    }
    build();
    sprites->begin(frame, vw, vh, resume);
    sprites->draw(texs.white_set(), 0, 0, vw, vh, 0, 0, 1, 1, rgb(0, 0, 0, 255));
    if (clipped) {
      sprites->end();
      frame.set_scissor(ps1::columns_clip(frame, vw, ox, kCanvasW * zoom));
      sprites->begin(frame, vw, vh, true);
    }
    if (flat != 1.0f) {
      sprites->set_view(vw, vh / flat);
      text->set_pixel_grid(1.0f, flat);
    }
    bool adding = false;
    // A PS1 font pixel is one pixel of the 512 x 432 display.
    const float old_aspect = text->pixel_aspect();
    if (fonts.ps1()) text->set_pixel_aspect(960.0f / 432.0f / 2.5f);
    for (const Cmd& cmd : cmds) {
      if (cmd.add != adding) sprites->set_blend(cmd.add ? render::BlendMode::Add : render::BlendMode::Alpha), adding = cmd.add;
      if (cmd.kind == Cmd::Text) fonts.draw(cmd.slot, cmd.text, cmd.x + ox / zoom, cmd.y + oy / zoom, cmd.ink, cmd.scale, cmd.align, zoom);
      else if (cmd.kind == Cmd::Icon) render::draw_element_icon(*sprites, texs.white_set(), cmd.icon, ox + cmd.x * zoom, oy + cmd.y * zoom, cmd.w * zoom, cmd.w * zoom);
      else sprites->draw(cmd.set, ox + cmd.x * zoom, oy + cmd.y * zoom, cmd.w * zoom, cmd.h * zoom, cmd.u0, cmd.v0, cmd.u1, cmd.v1, cmd.color);
    }
    if (adding) sprites->set_blend(render::BlendMode::Alpha);
    sprites->end();
    if (flat != 1.0f) {
      sprites->set_view(vw, vh);
      text->set_pixel_grid(0.0f, 0.0f);
    }
    text->set_pixel_aspect(old_aspect);
    if (clipped) frame.set_scissor(frame.full());
  }
};

// ================================================================================================================
ShopScreen::ShopScreen() : impl_(std::make_unique<Impl>()) {}
int ShopScreen::take_first_forged() { return std::exchange(impl_->first_forged, 0); }
int ShopScreen::take_forged_count() { return std::exchange(impl_->forged_count, 0); }
ShopScreen::~ShopScreen() { shutdown(); }

bool ShopScreen::init(render::GpuContext& ctx, const vfs::Vfs& vfs, render::SpriteBatch& sprites, render::TextBatch& text,
                      const data::GameTables& tables, import::Lang lang) {
  return impl_->init(ctx, vfs, sprites, text, tables, lang);
}
void ShopScreen::shutdown() {
  if (impl_ && impl_->ctx) impl_->shutdown();
}
void ShopScreen::set_rules(const MenuRules* rules) { impl_->rules = rules; }
void ShopScreen::set_mode(ArtMode mode) { impl_->mode = mode; }
ArtMode ShopScreen::mode() const { return impl_->mode; }
void ShopScreen::set_language(import::Lang lang) { impl_->lang = lang; }
void ShopScreen::set_wide_columns(float canvas_columns, float layout_columns) {
  impl_->canvas_cols = std::max(0.0f, canvas_columns);
  impl_->layout_cols = std::clamp(layout_columns, 0.0f, impl_->canvas_cols);
}
void ShopScreen::set_custom_names(const std::map<int, std::u32string>* names) { impl_->custom_names = names; }
void ShopScreen::set_equip_compare(bool on) { impl_->compare.on = on; }
void ShopScreen::set_description_options(const DescriptionOptions& options) { impl_->desc = options; }
void ShopScreen::set_stock_map(shop::StockMap map) { impl_->shop_data.stock_map = std::move(map); }
void ShopScreen::set_sfx(std::function<void(int)> fn) { impl_->sfx_fn = std::move(fn); }
void ShopScreen::open(GameState& state, ShopKind kind, int shop_id) { impl_->open(state, kind, shop_id); }
void ShopScreen::close() { impl_->closed = true; }
bool ShopScreen::closed() const { return impl_->closed; }
bool ShopScreen::strip_takes_triggers() const { return impl_->strip_scrolls(); }
ShopKind ShopScreen::kind() const { return impl_->kind; }
int ShopScreen::shop_id() const { return impl_->shop_id; }
std::string ShopScreen::state_name() const {
  // Trading post states.
  if (impl_->kind == ShopKind::Trading) {
    const auto& trade = impl_->trade;
    return trade.stage == 0 ? "top" : trade.stage == 1 ? "list" : trade.confirm ? "confirm" : "offer";
  }
  static const char* const kNames[] = {"top", "category", "list", "quantity", "confirm", "pick"};
  return kNames[static_cast<int>(impl_->stage)];
}
void ShopScreen::update(const platform::Input& in, int ticks) { impl_->update(in, ticks); }
void ShopScreen::draw(const render::Frame& frame, float vw, float vh, bool resume) { impl_->draw(frame, vw, vh, resume); }

}  // namespace oc::ui
