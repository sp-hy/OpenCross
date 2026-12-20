#include "game/route_script.h"

#include <SDL3/SDL_gamepad.h>
#include <SDL3/SDL_scancode.h>

#include <algorithm>
#include <bit>
#include <cmath>
#include <cstdlib>
#include <format>
#include <sstream>

#include "core/log.h"
#include "platform/keymap.h"
#include "render/camera.h"

namespace oc::game {

namespace {

constexpr float kPi = 3.14159265358979323846f;
constexpr float kUnitsPerRad = 4096.0f / (2.0f * kPi);
constexpr u64 kDefaultTimeout = 1800;

int key_for(const std::string& name) {
  using platform::Action;
  auto first = [](Action action) { return platform::action_keys(action)[0]; };
  if (name == "up") return first(Action::Up);
  if (name == "down") return first(Action::Down);
  if (name == "left") return first(Action::Left);
  if (name == "right") return first(Action::Right);
  if (name == "confirm" || name == "ok") return first(Action::Ok);
  if (name == "cancel") return first(Action::Cancel);
  if (name == "run") return platform::action_keys(Action::Cancel)[1];
  if (name == "escape") return SDL_SCANCODE_ESCAPE;
  if (name == "tab" || name == "menu") return platform::action_keys(Action::Menu)[1];
  if (name == "triangle") return first(Action::Menu);
  if (name == "item") return first(Action::Item);
  if (name == "select") return platform::kSelectKey;
  if (name == "scrollup") return first(Action::ScrollUp);
  if (name == "scrolldown") return first(Action::ScrollDown);
  if (name == "start" || name == "space") return platform::kStartKey;
  if (name.size() == 1 && name[0] >= 'a' && name[0] <= 'z') return SDL_SCANCODE_A + (name[0] - 'a');
  // f1..f9: the hotkeys.
  if (name.size() == 2 && name[0] == 'f' && name[1] >= '1' && name[1] <= '9') return SDL_SCANCODE_F1 + (name[1] - '1');
  return -1;
}

int pad_button_for(const std::string& name) {
  if (name == "a") return SDL_GAMEPAD_BUTTON_SOUTH;
  if (name == "b") return SDL_GAMEPAD_BUTTON_EAST;
  if (name == "x") return SDL_GAMEPAD_BUTTON_WEST;
  if (name == "y") return SDL_GAMEPAD_BUTTON_NORTH;
  if (name == "start") return SDL_GAMEPAD_BUTTON_START;
  if (name == "l3") return SDL_GAMEPAD_BUTTON_LEFT_STICK;
  if (name == "r3") return SDL_GAMEPAD_BUTTON_RIGHT_STICK;
  if (name == "back") return SDL_GAMEPAD_BUTTON_BACK;
  if (name == "lb") return SDL_GAMEPAD_BUTTON_LEFT_SHOULDER;
  if (name == "rb") return SDL_GAMEPAD_BUTTON_RIGHT_SHOULDER;
  return -1;
}

bool to_int(const std::string& text, int& value) {
  if (text.empty()) return false;
  char* end = nullptr;
  const long parsed = std::strtol(text.c_str(), &end, 0);
  if (*end) return false;
  value = static_cast<int>(parsed);
  return true;
}

bool to_hex(const std::string& text, int& value) {
  char* end = nullptr;
  const long parsed = std::strtol(text.c_str(), &end, 16);
  if (!end || *end || text.empty()) return false;
  value = static_cast<int>(parsed);
  return true;
}

u64 timeout_arg(const std::vector<std::string>& args, size_t idx) {
  int timeout;
  return idx < args.size() && to_int(args[idx], timeout) && timeout > 0 ? static_cast<u64>(timeout) : kDefaultTimeout;
}

}  // namespace

bool side_columns_lit(const u8* rgba, u32 width, u32 height, float& left, float& right) {
  const render::Letterbox picture = render::Letterbox::fit(static_cast<float>(width), static_cast<float>(height));
  const u32 left_end = static_cast<u32>(std::max(0.0f, std::floor(picture.ox)));
  const u32 right_begin = std::min(width, static_cast<u32>(std::ceil(picture.ox + render::kLayerW * picture.scale)));
  if (left_end == 0 || right_begin >= width || height == 0) return false;
  auto lit_share = [&](u32 x_begin, u32 x_end) {
    u64 lit = 0;
    for (u32 y = 0; y < height; ++y)
      for (u32 x = x_begin; x < x_end; ++x) {
        const u8* pixel = rgba + (static_cast<size_t>(y) * width + x) * 4;
        if (std::max({pixel[0], pixel[1], pixel[2]}) > 8) ++lit;
      }
    return static_cast<float>(lit) / static_cast<float>(static_cast<u64>(x_end - x_begin) * height);
  };
  left = lit_share(0, left_end);
  right = lit_share(right_begin, width);
  return true;
}

bool Route::load(const std::filesystem::path& file, std::string* err) {
  std::ifstream in(file);
  if (!in) {
    if (err) *err = "cannot open " + file.string();
    return false;
  }
  std::string line;
  int line_no = 0;
  while (std::getline(in, line)) {
    ++line_no;
    const size_t comment_pos = line.find_first_of("#;");
    if (comment_pos != std::string::npos) line.erase(comment_pos);
    std::istringstream ss(line);
    Cmd cmd;
    cmd.line = line_no;
    std::string tok;
    if (!(ss >> cmd.when)) continue;
    while (ss >> tok) cmd.args.push_back(tok);
    if (cmd.args.empty()) {
      if (err) *err = "line " + std::to_string(line_no) + ": missing command";
      return false;
    }
    cmds_.push_back(std::move(cmd));
  }
  return true;
}

void Route::hold(int sc, bool down) {
  if (sc >= 0 && sc < platform::Input::kKeys) held_[static_cast<size_t>(sc)] = down;
}

void Route::fail(RouteOut& out, const Cmd& cmd, const std::string& why) {
  out.failed = true;
  out.done = true;
  out.message = "route line " + std::to_string(cmd.line) + " (" + cmd.args[0] + "): " + why;
}

bool Route::ready(const Cmd& cmd, const RouteState& st) const {
  if (cmd.when == "-") return true;
  if (cmd.when[0] == '+') {
    int ticks = 0;
    to_int(cmd.when.substr(1), ticks);
    return st.tick >= prev_end_ + static_cast<u64>(ticks);
  }
  int ticks = 0;
  to_int(cmd.when, ticks);
  return st.tick >= static_cast<u64>(ticks);
}

void Route::step(const RouteState& st, platform::Input& in, RouteOut& out) {
  prev_held_ = held_;
  pad_prev_held_ = pad_held_;
  if (pc_ >= cmds_.size()) {
    out.done = true;
  } else {
    const Cmd& cmd = cmds_[pc_];
    if (!started_ && ready(cmd, st)) {
      started_ = true;
      cmd_start_ = st.tick;
      phase_ = 0;
      aux_ = 0;
      quiet_ = 0;
      stuck_tick_ = st.tick;
      stuck_x_ = st.px;
      stuck_z_ = st.pz;
      cmd_room_ = st.room;
      path_.clear();
      path_i_ = 0;
      path_tick_ = st.tick;
      path_smooth_ = true;
      move_tick_ = st.tick;
      move_x_ = st.px;
      move_z_ = st.pz;
    }
    if (started_ && run(cmd, st, in, out)) {
      started_ = false;
      prev_end_ = st.tick;
      stick_on_ = false;
      ++pc_;
    }
  }
  if (read_ticks_ > 0) read_step(st);
  if (as_left_ > 0 && st.tick >= as_next_ && out.screenshot.empty()) {
    out.screenshot = std::format("{}{:02}.png", as_prefix_, as_n_++);
    as_next_ = st.tick + static_cast<u64>(std::max(1, as_every_));
    --as_left_;
  }
  if (anim_mark_ && st.ent_xz && st.party_ent) {
    for (size_t slot = 0; slot < anim_last_.size(); ++slot) {
      float y = 0, anim_bits = 0;
      const int ent_id = st.party_ent(static_cast<int>(slot));
      if (ent_id < 0 || !st.ent_xz(-3000 - ent_id, y, anim_bits)) continue;
      const int anim = static_cast<int>(anim_bits) & 0xFFFF;
      if (anim_last_[slot] >= 0 && anim != anim_last_[slot]) ++anim_changes_[slot];
      anim_last_[slot] = anim;
    }
  }
  if (track_left_ > 0 && st.ent_xz && st.party_ent) {
    std::string row;
    auto add = [&](char kind, int label, int ent_id) {
      float x = 0, z = 0, y = 0, anim_bits = 0;
      if (ent_id < 0 || !st.ent_xz(ent_id, x, z)) return;
      st.ent_xz(-3000 - ent_id, y, anim_bits);
      row += std::format(" {}{} {:.2f} {:.2f} {:.2f} {} {:03X}", kind, label, static_cast<double>(x), static_cast<double>(z), static_cast<double>(y),
                         static_cast<int>(anim_bits) & 0xFFFF, st.ent_facing ? st.ent_facing(ent_id) : 0);
      if (!track_keys_) return;
      const int clip_key = st.ent_clip ? st.ent_clip(ent_id, false) : -1;
      row += clip_key < 0 ? std::string(" -") : std::format(" {}:{}", clip_key >> 12, clip_key & 0xFFF);
    };
    for (int slot = 0; slot < 3; ++slot) add('p', slot, st.party_ent(slot));
    for (const int ent_id : track_ents_) add('e', ent_id, ent_id);
    log::info("route: track {} t {}{}", st.room, track_n_++, row);
    --track_left_;
  }
  for (size_t i = 0; i < held_.size(); ++i) {
    in.key_down[i] = held_[i];
    in.key_pressed[i] = held_[i] && !prev_held_[i];
  }
  if (pad_on_) {
    in.pad_connected = true;
    for (size_t i = 0; i < pad_held_.size(); ++i) {
      in.pad_down[i] = pad_held_[i];
      in.pad_pressed[i] = pad_held_[i] && !pad_prev_held_[i];
    }
  }
  if (stick_on_) {
    in.pad_connected = true;
    in.pad_axis[SDL_GAMEPAD_AXIS_LEFTX] = stick_x_;
    in.pad_axis[SDL_GAMEPAD_AXIS_LEFTY] = stick_y_;
  }
}

// `read`: a message window whose typewriter has not moved for read_ticks_ ticks is confirmed (held for 2 ticks), as a player who
// reads each page and then presses on.
void Route::read_step(const RouteState& st) {
  if (read_hold_ > 0) {
    if (--read_hold_ == 0) hold(SDL_SCANCODE_RETURN, false);
    return;
  }
  if (!st.dialogue) {
    read_still_ = 0;
    read_prev_.clear();
    return;
  }
  const std::vector<int> now = st.dialogue_progress ? st.dialogue_progress() : std::vector<int>();
  if (now == read_prev_) {
    ++read_still_;
  } else {
    read_still_ = 0;
    read_prev_ = now;
  }
  if (read_still_ >= read_ticks_) {
    hold(SDL_SCANCODE_RETURN, true);
    read_hold_ = 2;
    read_still_ = 0;
  }
}

// Returns true when the command is finished (this tick still applies the input set so far).
bool Route::run(const Cmd& cmd, const RouteState& st, platform::Input&, RouteOut& out) {
  const std::vector<std::string>& args = cmd.args;
  const std::string& op = args[0];
  const u64 elapsed = st.tick - cmd_start_;
  auto bad = [&](const std::string& why) {
    fail(out, cmd, why);
    return true;
  };
  auto timed_out = [&](size_t timeout_idx) { return elapsed > timeout_arg(args, timeout_idx); };
  // Returns true once the tap and its release gap are over.
  auto tap_step = [&](int sc, u64 hold_ticks) {
    if (phase_ == 0) {
      hold(sc, true);
      aux_ = st.tick;
      phase_ = 1;
    } else if (phase_ == 1 && st.tick >= aux_ + hold_ticks) {
      hold(sc, false);
      phase_ = 2;
      aux_ = st.tick;
    } else if (phase_ == 2 && st.tick >= aux_ + 3) {
      phase_ = 3;
      return true;
    }
    return false;
  };

  if (op == "key") {
    if (args.size() < 3) return bad("key down|up <name>");
    const int sc = key_for(args[2]);
    if (sc < 0) return bad("unknown key " + args[2]);
    hold(sc, args[1] == "down");
    return true;
  }
  if (op == "tap" || op == "action") {
    const int sc = op == "action" ? SDL_SCANCODE_RETURN : key_for(args.size() > 1 ? args[1] : "");
    if (sc < 0) return bad("unknown key");
    int ticks = 3;
    if (op == "tap" && args.size() > 2) to_int(args[2], ticks);
    return tap_step(sc, static_cast<u64>(std::max(1, ticks)));
  }
  if (op == "pad") {
    if (args.size() < 2) return bad("pad on|off|tap <button>");
    if (args[1] == "on" || args[1] == "off") {
      pad_on_ = args[1] == "on";
      pad_held_.fill(false);
      return true;
    }
    if (args[1] != "tap" || args.size() < 3) return bad("pad on|off|tap <button>");
    // Buttons joined by '+' are held together (a chord).
    std::vector<size_t> buttons;
    for (size_t from = 0;;) {
      const size_t plus = args[2].find('+', from);
      const std::string name = args[2].substr(from, plus == std::string::npos ? std::string::npos : plus - from);
      const int button = pad_button_for(name);
      if (button < 0) return bad("unknown pad button " + name);
      buttons.push_back(static_cast<size_t>(button));
      if (plus == std::string::npos) break;
      from = plus + 1;
    }
    int ticks = 3;
    if (args.size() > 3) to_int(args[3], ticks);
    pad_on_ = true;
    if (phase_ == 0) {
      for (const size_t index : buttons) pad_held_[index] = true;
      aux_ = st.tick;
      phase_ = 1;
    } else if (phase_ == 1 && st.tick >= aux_ + static_cast<u64>(std::max(1, ticks))) {
      for (const size_t index : buttons) pad_held_[index] = false;
      phase_ = 2;
      aux_ = st.tick;
    } else if (phase_ == 2 && st.tick >= aux_ + 3) {
      return true;
    }
    return false;
  }
  if (op == "wait") {
    if (args.size() < 2) return bad("wait <ticks|room|dialogue|battle|idle>");
    int wait_ticks;
    if (to_int(args[1], wait_ticks)) return elapsed >= static_cast<u64>(std::max(0, wait_ticks));
    if (args[1] == "room") {
      if (args.size() < 3) return bad("wait room <name>");
      if (st.room_valid && st.room == args[2] && !st.battle) return true;
      if (timed_out(3)) return bad("timed out waiting for room " + args[2] + " (in " + st.room + ")");
      return false;
    }
    // wait text <words...>: an open dialogue whose message contains the words (default timeout)
    if (args[1] == "text") {
      std::string want;
      for (size_t i = 2; i < args.size(); ++i) want += (i > 2 ? " " : "") + args[i];
      const std::string got = st.dialogue && st.dialogue_text ? st.dialogue_text() : std::string();
      if (st.dialogue && got.find(want) != std::string::npos) return true;
      if (elapsed > kDefaultTimeout) return bad("timed out waiting for dialogue text '" + want + "'" + (st.dialogue ? " (showing '" + got + "')" : ""));
      return false;
    }
    if (args[1] == "dialogue") {
      const bool want = args.size() > 2 && args[2] == "open";
      if (st.dialogue == want) return true;
      if (timed_out(3)) return bad(std::string("timed out waiting for dialogue ") + (want ? "open" : "closed"));
      return false;
    }
    if (args[1] == "battle") {
      const bool start = args.size() > 2 && args[2] == "start";
      // The post-battle results screen is showing.
      if (args.size() > 2 && args[2] == "results") {
        if (st.battle_finished) return true;
        if (timed_out(3)) return bad("timed out waiting for the results screen");
        return false;
      }
      if (args.size() > 2 && args[2] == "retry") {
        if (st.retry) return true;
        if (timed_out(3)) return bad("timed out waiting for the retry choice");
        return false;
      }
      if (args.size() > 2 && args[2] == "idle") {
        if (st.battle && st.battle_idle) return true;
        if (timed_out(3)) return bad("timed out waiting for the battle view to be idle");
        return false;
      }
      if (start ? st.battle : !st.battle) return true;
      if (timed_out(3)) return bad(std::string("timed out waiting for battle ") + (start ? "start" : "end"));
      return false;
    }
    if (args[1] == "idle") {
      if (st.field_idle && !st.settling && !st.battle) return true;
      if (timed_out(2)) return bad("timed out waiting for the controls");
      return false;
    }
    if (args[1] == "flow") {
      if (args.size() < 3) return bad("wait flow <state>");
      if (st.flow == args[2] && !st.movie) return true;
      if (timed_out(3)) return bad("timed out waiting for flow state " + args[2] + " (in " + st.flow + ")");
      return false;
    }
    // wait parity odd|even: the field tick count has that parity. The scripted-turn bookkeeping runs on odd ticks only, so a
    // cutscene's timing after a rotation op depends on the parity it started on; aligning first keeps a route's numbers stable.
    if (args[1] == "parity") {
      if (args.size() < 3 || (args[2] != "odd" && args[2] != "even")) return bad("wait parity <odd|even>");
      if ((st.field_ticks & 1u) == (args[2] == "odd" ? 1u : 0u)) return true;
      if (timed_out(3)) return bad("timed out waiting for tick parity " + args[2]);
      return false;
    }
    if (args[1] == "records") {
      if (st.records_ready) return true;
      if (timed_out(2)) return bad("timed out waiting for the records scan");
      return false;
    }
    if (args[1] == "guide") {
      int page;
      if (args.size() < 3 || !to_int(args[2], page)) return bad("wait guide <0|1|2>");
      if (st.guide_page == page) return true;
      if (timed_out(3)) return bad("timed out waiting for guide page " + args[2] + " (on " + std::to_string(st.guide_page) + ")");
      return false;
    }
    if (args[1] == "movie" || args[1] == "menu" || args[1] == "shop") {
      const bool want = args.size() > 2 && (args[2] == "start" || args[2] == "open");
      const bool cur = args[1] == "movie" ? st.movie : args[1] == "menu" ? st.menu : st.shop;
      if (cur == want) return true;
      if (timed_out(3)) return bad("timed out waiting for " + args[1] + (want ? " to start" : " to end"));
      return false;
    }
    return bad("unknown wait kind " + args[1]);
  }
  if (op == "walk" || op == "walk_ent" || op == "approach") {
    float tx = 0, tz = 0;
    size_t next = 2;
    // approach <ent> [tol] [timeout]: walk_ent that never fails - it also ends when blocked, timed out or a dialogue opened (sweeps
    // that talk to every NPC of a room).
    const bool lenient = op == "approach";
    if (lenient && (st.dialogue || !st.field_idle) && elapsed > 0) {
      log::info("route: tick {} approach ended: controls taken at {:.0f},{:.0f}", st.tick, st.px, st.pz);
      return true;
    }
    if (op == "walk") {
      if (args.size() < 3) return bad("walk <x> <z>");
      tx = std::strtof(args[1].c_str(), nullptr);
      tz = std::strtof(args[2].c_str(), nullptr);
      next = 3;
    } else {
      int ent = 0;
      if (args.size() < 2 || !to_int(args[1], ent) || !st.ent_xz || !st.ent_xz(ent, tx, tz)) return bad("walk_ent <ent>: bad entity");
    }
    float tol = 24.0f;
    if (args.size() > next) tol = std::strtof(args[next].c_str(), nullptr);
    if (!st.have_player) return timed_out(next + 1) ? bad("no controlled entity") : false;
    if (std::hypot(tx - st.px, tz - st.pz) <= tol) return true;
    // Walked through an exit / into an encounter: nothing left to walk to.
    if (st.room != cmd_room_ || st.battle) return true;
    // Plan over the walk mesh (again every 40 ticks: entity targets move); steer at the next waypoint.
    // Not moving for 25 ticks while steering: the straight legs hit a wall edge; fall back to centroid-to-centroid legs.
    if (st.tick - move_tick_ >= 25) {
      if (std::hypot(st.px - move_x_, st.pz - move_z_) < 2.0f && st.field_idle && phase_ == 1) {
        path_smooth_ = !path_smooth_;
        path_tick_ = 0;
      }
      move_tick_ = st.tick;
      move_x_ = st.px;
      move_z_ = st.pz;
    }
    if (st.path && ((path_.empty() && phase_ == 0) || st.tick - path_tick_ >= 40)) {
      path_ = st.path(st.px, st.pz, tx, tz, path_smooth_);
      if (phase_ == 0) {
        std::string path_text;
        for (const auto& point : path_) path_text += std::format(" ({:.0f},{:.0f})", point[0], point[1]);
        log::debug("route: tick {} path from {:.0f},{:.0f} to {:.0f},{:.0f}:{}", st.tick, st.px, st.pz, tx, tz, path_text.empty() ? " none" : path_text);
      }
      path_i_ = 0;
      path_tick_ = st.tick;
      phase_ = 1;
    }
    float wx = tx, wz = tz;
    while (path_i_ < path_.size()) {
      wx = path_[path_i_][0];
      wz = path_[path_i_][1];
      if (path_i_ + 1 < path_.size() && std::hypot(wx - st.px, wz - st.pz) < 14.0f) ++path_i_;
      else break;
    }
    if (elapsed % 30 == 0)
      log::debug("route: tick {} walking at {:.0f},{:.0f} -> waypoint {:.0f},{:.0f} (#{} of {})", st.tick, st.px, st.pz, wx, wz, path_i_, path_.size());
    const float dx = wx - st.px, dz = wz - st.pz;
    if (timed_out(next + 1)) {
      const std::string why = std::format("timed out walking to {:.0f},{:.0f} (at {:.0f},{:.0f})", tx, tz, st.px, st.pz);
      if (!lenient) return bad(why);
      log::info("route: tick {} approach ended: {}", st.tick, why);
      return true;
    }
    if (st.tick - stuck_tick_ >= (lenient ? 40u : 150u)) {
      if (std::hypot(st.px - stuck_x_, st.pz - stuck_z_) < 3.0f && st.field_idle) {
        const std::string why = std::format("blocked at {:.0f},{:.0f} walking to {:.0f},{:.0f}", st.px, st.pz, tx, tz);
        if (!lenient) return bad(why);
        log::info("route: tick {} approach ended: {}", st.tick, why);
        return true;
      }
      stuck_tick_ = st.tick;
      stuck_x_ = st.px;
      stuck_z_ = st.pz;
    }
    // Pad angle = world bearing - control yaw; the field reads atan2(y, -x) of the stick (y up) as the pad angle.
    const float bearing = std::atan2(dz, -dx) * kUnitsPerRad;
    const int pad = (static_cast<int>(std::lround(bearing)) - st.control_yaw) & 0xFFF;
    const float rad = static_cast<float>(pad) * 2.0f * kPi / 4096.0f;
    stick_on_ = true;
    stick_x_ = -std::cos(rad);
    // SDL stick y is down-positive.
    stick_y_ = -std::sin(rad);
    return false;
  }
  if (op == "skip") {
    if (st.dialogue) {
      quiet_ = 0;
      if (st.tick - aux_ >= 10) {
        hold(SDL_SCANCODE_RETURN, true);
        aux_ = st.tick;
      } else if (st.tick - aux_ >= 2) {
        hold(SDL_SCANCODE_RETURN, false);
      }
      return elapsed > timeout_arg(args, 1) ? bad("dialogue did not close") : false;
    }
    hold(SDL_SCANCODE_RETURN, false);
    return ++quiet_ >= 45;
  }
  // mash until flow <state> | room <name> | movie start|end | message <n> [timeout]: confirm every 12 ticks
  if (op == "mash") {
    if (args.size() < 3 || args[1] != "until") return bad("mash until flow|room|movie|idle <value> [timeout]");
    if (args[2] == "idle") {
      if (args.size() < 4) return bad("mash until idle <n> [timeout]");
    } else if (args.size() < 4) {
      return bad("mash until flow|room|movie <value> [timeout]");
    }
    bool done = false;
    if (args[2] == "flow") done = st.flow == args[3] && !st.movie;
    else if (args[2] == "room") done = st.room_valid && st.room == args[3];
    else if (args[2] == "movie") done = st.movie == (args[3] == "start");
    else if (args[2] == "idle") {
      // `idle <n>`: the controls free for n ticks in a row (n <= 1: at once). A room's own scene can leave them free for a moment
      // between its steps (an arrival scene between two walks), so a settled room is one whose controls stay free.
      int need = 1;
      to_int(args[3], need);
      quiet_ = st.field_idle && !st.settling && !st.battle ? quiet_ + 1 : 0;
      done = quiet_ >= std::max(1, need);
    }
    else if (args[2] == "shop") done = st.shop == (args[3] == "open");
    else if (args[2] == "menu") done = st.menu == (args[3] == "open");
    else if (args[2] == "message") done = st.dialogue && std::to_string(st.message) == args[3];
    else return bad("mash until what? " + args[2]);
    if (done) {
      hold(SDL_SCANCODE_RETURN, false);
      return true;
    }
    if (elapsed > timeout_arg(args, 4)) return bad("mash timed out waiting for " + args[2] + " " + args[3] + " (flow " + st.flow + ", room " + st.room + ")");
    const u64 phase = elapsed % 12;
    // While the controls stay free the button rests: a press there would talk to whoever stands by the party.
    hold(SDL_SCANCODE_RETURN, phase < 3 && !(args[2] == "idle" && quiet_ > 0));
    return false;
  }
  if (op == "choose") {
    int choice = 0;
    if (args.size() < 2 || !to_int(args[1], choice)) return bad("choose <n>");
    if (elapsed > timeout_arg(args, 2)) return bad("choose timed out");
    // Phase 0: wait for the choice; plain messages in front of it are confirmed (every 24 ticks).
    if (phase_ == 0) {
      if (st.dialogue_choice) {
        hold(SDL_SCANCODE_RETURN, false);
        phase_ = 1;
        aux_ = 0;
        quiet_ = 0;
        return false;
      }
      if (st.dialogue) {
        const u64 cycle_pos = elapsed % 24;
        hold(SDL_SCANCODE_RETURN, cycle_pos < 3);
      } else {
        hold(SDL_SCANCODE_RETURN, false);
      }
      return false;
    }
    // Phase 1: move the cursor.
    if (phase_ == 1) {
      if (quiet_ >= choice) {
        phase_ = 2;
        aux_ = st.tick;
        return false;
      }
      if (st.tick - aux_ >= 6) {
        hold(SDL_SCANCODE_DOWN, true);
        aux_ = st.tick;
        ++quiet_;
      } else if (st.tick - aux_ >= 2) {
        hold(SDL_SCANCODE_DOWN, false);
      }
      return false;
    }
    // Phase 2: confirm until the dialogue closes.
    hold(SDL_SCANCODE_DOWN, false);
    // The confirm key is released on the way out, so the next command's press is an edge again.
    if (!st.dialogue) {
      hold(SDL_SCANCODE_RETURN, false);
      return true;
    }
    if (st.tick - aux_ >= 12) {
      hold(SDL_SCANCODE_RETURN, true);
      aux_ = st.tick;
    } else if (st.tick - aux_ >= 2) {
      hold(SDL_SCANCODE_RETURN, false);
    }
    return false;
  }
  if (op == "fight") {
    // Phase 0: wait for the battle view.
    if (phase_ == 0) {
      if (st.battle) {
        phase_ = 1;
        aux_ = st.tick;
      } else if (timed_out(1)) {
        return bad("no battle started");
      }
      return false;
    }
    for (int sc : {SDL_SCANCODE_RETURN, SDL_SCANCODE_DOWN}) hold(sc, false);
    if (!st.battle || st.retry) return true;
    // The view rotates the PCs and chains Weak / Strong / Fierce itself.
    out.battle_auto = true;
    if (st.tick - aux_ > 3 * timeout_arg(args, 1)) return bad("battle did not finish");
    // Every attack is applied at once (Attack -> Weak -> target, then the menu returns while stamina remains) and the result panel
    // needs confirms too: tap confirm every 8 ticks (2 ticks held); presses during animations are ignored.
    if ((st.tick - aux_) % 8 < 2) hold(SDL_SCANCODE_RETURN, true);
    return false;
  }
  // cast <element> [caster] [target] [timeout] / attack <0|1|2> [unit] [timeout]: a battle harness action (BattleView::Debug), asked
  // for once the battle is up; the view begins it when idle. Finishes when the view has begun it.
  if (op == "cast" || op == "attack") {
    const bool cast = op == "cast";
    int what = 0, unit = -1, target = -1;
    const size_t units = cast ? 2 : 1;
    if (args.size() < 2 || !to_int(args[1], what) || (cast ? what <= 0 : what < 0 || what > 2) ||
        (args.size() > 2 && !to_int(args[2], unit)) || (cast && args.size() > 3 && !to_int(args[3], target)))
      return bad(cast ? "cast <element> [caster] [target] [timeout]" : "attack <0|1|2> [unit] [timeout]");
    if (phase_ == 0) {
      if (!st.battle) return timed_out(units + 2) ? bad("no battle to " + op + " in") : false;
      if (cast) out.battle_cast = what, out.battle_caster = unit, out.battle_target = target;
      else out.battle_weapon = what, out.battle_caster = unit;
      aux_ = static_cast<u64>(st.battle_actions);
      phase_ = 1;
      return false;
    }
    if (static_cast<u64>(st.battle_actions) > aux_) return true;
    if (!st.battle) return bad("the battle ended before the " + op + " began");
    return timed_out(units + 2) ? bad("the " + op + " did not begin") : false;
  }
  if (op == "autoshot") {
    if (args.size() < 4 || !to_int(args[1], as_every_) || !to_int(args[2], as_left_)) return bad("autoshot <every> <count> <prefix>");
    as_prefix_ = args[3];
    as_n_ = 0;
    as_next_ = st.tick;
    return true;
  }
  if (op == "screenshot") {
    if (args.size() < 2) return bad("screenshot <file>");
    out.screenshot = args[1];
    return true;
  }
  if (op == "sides") {
    int low = 0, high = 0;
    if (args.size() < 3 || !to_int(args[1], low) || !to_int(args[2], high)) return bad("sides <min%> <max%>");
    if (phase_ == 0) {
      out.measure_sides = true;
      aux_ = st.side_frames;
      phase_ = 1;
      return false;
    }
    if (st.side_frames == aux_) return elapsed > 60 ? bad("no frame was measured") : false;
    const float left = st.side_lit[0], right = st.side_lit[1];
    if (left < 0.0f) return bad("the window has no columns beside the 4:3 picture");
    const std::string seen = std::format("left {:.1f} % right {:.1f} % lit", left * 100.0f, right * 100.0f);
    auto within = [&](float share) { return share * 100.0f >= static_cast<float>(low) && share * 100.0f <= static_cast<float>(high); };
    if (!within(left) || !within(right)) return bad(std::format("sides {} {}: {}", low, high, seen));
    log::info("route: sides {} {}: {}", low, high, seen);
    return true;
  }
  // assert same [tol]: the `snap` state is unchanged
  if (op == "assert" && args.size() >= 2 && args[1] == "same") {
    int tol = 0;
    if (args.size() > 2) to_int(args[2], tol);
    const Snap& snap = snap_;
    if (st.room != snap.room) return bad("room changed: " + snap.room + " -> " + st.room);
    if (st.flow != snap.flow) return bad("flow changed: " + snap.flow + " -> " + st.flow);
    if (st.room_loads != snap.room_loads) return bad(std::format("the room was loaded {} time(s) since the snap", st.room_loads - snap.room_loads));
    if (st.battle_starts != snap.battle_starts) return bad("args battle was started since the snap");
    if (st.battle != snap.battle) return bad(std::string("battle is now ") + (st.battle ? "active" : "inactive"));
    if (st.title_plays != snap.title_plays || st.title_seq != snap.title_seq)
      return bad(std::format("title sequence restarted: {} -> {} ({} start(s))", snap.title_seq, st.title_seq, st.title_plays - snap.title_plays));
    const std::string bsig = st.battle_sig ? st.battle_sig() : std::string();
    if (bsig != snap.battle_sig) return bad("battle state changed: [" + snap.battle_sig + "] -> [" + bsig + "]");
    for (size_t ent_id = 0; ent_id < snap.ents.size(); ++ent_id) {
      Snap::EntState now;
      now.ok = st.ent_xz && st.ent_xz(static_cast<int>(ent_id), now.x, now.z);
      if (now.ok != snap.ents[ent_id].ok) return bad(std::format("entity {} appeared / vanished", ent_id));
      if (!now.ok) continue;
      now.facing = st.ent_facing ? st.ent_facing(static_cast<int>(ent_id)) : 0;
      now.yaw = st.ent_yaw ? st.ent_yaw(static_cast<int>(ent_id)) : 0;
      const float dist = std::hypot(now.x - snap.ents[ent_id].x, now.z - snap.ents[ent_id].z);
      if (dist > static_cast<float>(tol) || now.facing != snap.ents[ent_id].facing || now.yaw != snap.ents[ent_id].yaw)
        return bad(std::format("entity {} changed: {:.1f},{:.1f} f {:03X} yaw {:03X} -> {:.1f},{:.1f} f {:03X} yaw {:03X}", ent_id,
                               static_cast<double>(snap.ents[ent_id].x), static_cast<double>(snap.ents[ent_id].z), snap.ents[ent_id].facing, snap.ents[ent_id].yaw,
                               static_cast<double>(now.x), static_cast<double>(now.z), now.facing, now.yaw));
    }
    for (const auto& [id, expected] : snap.vars) {
      const int got = st.var ? st.var(id) : 0;
      if (got != expected) return bad(std::format("var {:X} changed: {} -> {}", id, expected, got));
    }
    log::info("route: state unchanged since the snap ({} entities, {} vars, room loads {}, art swaps {}, title {} x{}, battle [{}])",
              snap.ents.size(), snap.vars.size(), st.room_loads, st.art_swaps - snap.art_swaps, st.title_seq, st.title_plays, bsig);
    return true;
  }
  // assert frozen: the field simulation and the message typewriters stood still since the `snap`
  if (op == "assert" && args.size() == 2 && args[1] == "frozen") {
    if (st.field_ticks != snap_.field_ticks) return bad(std::format("{} field tick(s) ran since the snap", st.field_ticks - snap_.field_ticks));
    const std::vector<int> now = st.dialogue_progress ? st.dialogue_progress() : std::vector<int>();
    for (size_t i = 0; i < std::max(now.size(), snap_.dialogue.size()); ++i) {
      const int was = i < snap_.dialogue.size() ? snap_.dialogue[i] : -1;
      const int cur = i < now.size() ? now[i] : -1;
      if (was != cur) return bad(std::format("message window {} moved: {:X} -> {:X}", i, was, cur));
    }
    log::info("route: frozen since the snap (field tick {}, windows {})", st.field_ticks, now.size());
    return true;
  }
  if (op == "assert") {
    if (args.size() < 3) return bad("assert <what> <value>");
    if (args[1] == "room") {
      if (!st.room_valid || st.room != args[2]) return bad("expected room " + args[2] + ", in " + st.room);
    } else if (args[1] == "title_hold") {
      if (st.title_hold != (args[2] == "on")) return bad(std::format("the title scene is {}", st.title_hold ? "held" : "not held"));
    } else if (args[1] == "title_phase") {
      if (st.title_phase != args[2]) return bad(std::format("the title screen is in phase '{}'", st.title_phase));
    } else if (args[1] == "earned" || args[1] == "unearned") {
      const bool earned = st.earned_achievements && std::find(st.earned_achievements->begin(), st.earned_achievements->end(), args[2]) != st.earned_achievements->end();
      if (earned != (args[1] == "earned")) return bad(std::format("achievement {} is {}", args[2], earned ? "earned" : "not earned"));
    } else if (args[1] == "var") {
      int id = 0, want = 0;
      if (args.size() < 4 || !to_hex(args[2], id) || !to_int(args[3], want) || !st.var) return bad("assert var <hexid> <value>");
      const int got = st.var(id);
      if (got != want) return bad(std::format("var {:X} is {}, expected {}", id, got, want));
    } else if (args[1] == "item") {
      int id = 0, want = 0;
      if (args.size() < 4 || !to_hex(args[2], id) || !to_int(args[3], want) || !st.item_count) return bad("assert item <hexid> <count>");
      const int got = st.item_count(id);
      if (got != want) return bad(std::format("item {:X}: {} owned, expected {}", id, got, want));
    } else if (args[1] == "moved") {
      // assert moved <ent> <min_distance>: the entity is at least that far from its `mark ent` position
      int ent_id = 0, want = 0;
      float x = 0, z = 0;
      if (args.size() < 4 || !to_int(args[2], ent_id) || !to_int(args[3], want) || !st.ent_xz || !st.ent_xz(ent_id, x, z)) return bad("assert moved <ent> <min>");
      const float dist = std::hypot(x - ent_mark_x_, z - ent_mark_z_);
      log::info("route: entity {} moved {:.1f} since the mark", ent_id, static_cast<double>(dist));
      if (dist < static_cast<float>(want)) return bad(std::format("entity {} moved only {:.1f}, expected at least {}", ent_id, static_cast<double>(dist), want));
    } else if (args[1] == "ent") {
      // assert ent <n> model|body|char|shown|moving|paused|wet|pitch <value>: entity state
      int ent_id = 0, want = 0;
      float model = 0, bits_f = 0, pitch = 0, drawn = 0, body = 0, char_id = 0;
      if (args.size() < 5 || !to_int(args[2], ent_id) || !to_int(args[4], want) || !st.ent_xz || !st.ent_xz(-2000 - ent_id, model, bits_f) ||
          !st.ent_xz(-4000 - ent_id, pitch, drawn) || !st.ent_xz(-5000 - ent_id, body, char_id))
        return bad("assert ent <n> model|body|char|shown|moving|paused|wet|pitch <value>");
      const int bits = static_cast<int>(bits_f);
      int got = 0;
      if (args[3] == "model") got = static_cast<int>(model);
      else if (args[3] == "body") got = static_cast<int>(body);
      else if (args[3] == "char") got = static_cast<int>(char_id);
      else if (args[3] == "pitch") got = static_cast<int>(pitch);
      else if (args[3] == "shown") got = (bits & 2) ? 1 : 0;
      else if (args[3] == "moving") got = (bits & 4) ? 1 : 0;
      else if (args[3] == "paused") got = (bits & 8) ? 1 : 0;
      else if (args[3] == "wet") got = (bits & 16) ? 1 : 0;
      else return bad("assert ent: unknown key " + args[3]);
      log::info("route: entity {} {} = {} (want {})", ent_id, args[3], got, want);
      if (got != want) return bad(std::format("entity {} {} is {}, expected {}", ent_id, args[3], got, want));
    } else if (args[1] == "scroll") {
      // assert scroll <x> <y> [tol]: the field scroll
      int want_x = 0, want_y = 0, tol = 0;
      if (args.size() < 4 || !to_int(args[2], want_x) || !to_int(args[3], want_y) || (args.size() > 4 && !to_int(args[4], tol))) return bad("assert scroll <x> <y> [tol]");
      log::info("route: scroll {},{} (want {},{} tol {})", st.scroll_x, st.scroll_y, want_x, want_y, tol);
      if (std::abs(st.scroll_x - want_x) > tol || std::abs(st.scroll_y - want_y) > tol)
        return bad(std::format("scroll is {},{}, expected {},{} (tol {})", st.scroll_x, st.scroll_y, want_x, want_y, tol));
    } else if (args[1] == "fade") {
      // assert fade <min%> <max%>: the field screen fade in whole percent (0 = the picture, 100 = black or white)
      int lo = 0, hi = 0;
      if (args.size() < 4 || !to_int(args[2], lo) || !to_int(args[3], hi)) return bad("assert fade <min%> <max%>");
      const int got = static_cast<int>(std::lround(st.fade * 100.0f));
      log::info("route: screen fade {} % (want {}..{})", got, lo, hi);
      if (got < lo || got > hi) return bad(std::format("screen fade is {} %, expected {}..{}", got, lo, hi));
    } else if (args[1] == "elapsed") {
      // assert elapsed <min> <max>: driver ticks since `mark time`
      int lo = 0, hi = 0;
      if (args.size() < 4 || !to_int(args[2], lo) || !to_int(args[3], hi)) return bad("assert elapsed <min> <max>");
      const int got = static_cast<int>(st.tick - time_mark_);
      log::info("route: {} ticks since the time mark (want {}..{})", got, lo, hi);
      if (got < lo || got > hi) return bad(std::format("{} ticks since the time mark, expected {}..{}", got, lo, hi));
    } else if (args[1] == "height" || args[1] == "anim") {
      // assert height <p0..p2|n> <min> <max> (world y, down = +) | assert anim <who> <id|stair>
      int ent_id = -2;
      if (args.size() >= 3 && args[2].size() == 2 && args[2][0] == 'p' && args[2][1] >= '0' && args[2][1] <= '2' && st.party_ent) ent_id = st.party_ent(args[2][1] - '0');
      else if (args.size() >= 3) to_int(args[2], ent_id);
      float y = 0, anim_bits = 0;
      if (ent_id < 0 || !st.ent_xz || !st.ent_xz(-3000 - ent_id, y, anim_bits)) return bad("assert height|anim <p0..p2|ent>: no such entity");
      const int anim = static_cast<int>(anim_bits) & 0xFFFF;
      const bool stair = (static_cast<int>(anim_bits) & 0x10000) != 0;
      if (args[1] == "height") {
        int lo = 0, hi = 0;
        if (args.size() < 5 || !to_int(args[3], lo) || !to_int(args[4], hi)) return bad("assert height <who> <min> <max>");
        log::info("route: height of {} = {:.1f} (want {}..{})", args[2], static_cast<double>(y), lo, hi);
        if (y < static_cast<float>(lo) || y > static_cast<float>(hi)) return bad(std::format("height of {} is {:.1f}, expected {}..{}", args[2], static_cast<double>(y), lo, hi));
      } else {
        int want = 0;
        const bool is_stair = args.size() >= 4 && args[3] == "stair";
        if (args.size() < 4 || (!is_stair && !to_int(args[3], want))) return bad("assert anim <who> <id|stair>");
        log::info("route: {} anim {} on args {} tile", args[2], anim, stair ? "stair" : "plain");
        if (is_stair ? !stair : anim != want) return bad(std::format("{} anim {} ({} tile), expected {}", args[2], anim, stair ? "stair" : "plain", args[3]));
      }
    } else if (args[1] == "changes") {
      // assert changes <p0..p2> <max>: how often the member's submitted clip changed since `mark anim`
      int most = 0;
      if (args.size() < 4 || args[2].size() != 2 || args[2][0] != 'p' || args[2][1] < '0' || args[2][1] > '2' || !to_int(args[3], most) || !anim_mark_)
        return bad("assert changes <p0..p2> <max> (after mark anim)");
      const int changes = anim_changes_[static_cast<size_t>(args[2][1] - '0')];
      log::info("route: {} changed its clip {} times", args[2], changes);
      if (changes > most) return bad(std::format("{} changed its clip {} times, at most {} expected", args[2], changes, most));
    } else if (args[1] == "key") {
      // assert key <p0..p2|ent> <clip> <key4>: the playing clip and its keyframe in quarter keyframes
      int ent_id = -2, clip = 0, key4 = 0;
      if (args.size() >= 3 && args[2].size() == 2 && args[2][0] == 'p' && args[2][1] >= '0' && args[2][1] <= '2' && st.party_ent) ent_id = st.party_ent(args[2][1] - '0');
      else if (args.size() >= 3) to_int(args[2], ent_id);
      if (args.size() < 5 || !to_int(args[3], clip) || !to_int(args[4], key4)) return bad("assert key <p0..p2|ent> <clip> <key4>");
      const int clip_key = ent_id >= 0 && st.ent_clip ? st.ent_clip(ent_id, false) : -1;
      if (clip_key < 0) return bad("assert key: no such entity or no clip");
      log::info("route: {} plays clip {} at key4 {}", args[2], clip_key >> 12, clip_key & 0xFFF);
      if ((clip_key >> 12) != clip || (clip_key & 0xFFF) != key4)
        return bad(std::format("{} plays clip {} at key4 {}, expected {} at {}", args[2], clip_key >> 12, clip_key & 0xFFF, clip, key4));
    } else if (args[1] == "near") {
      // assert near <ent|player> <x> <z> <tol>: world position within tol
      int ent_id = -1, tol = 0;
      float x = 0, z = 0;
      if (args.size() < 6 || !to_int(args[5], tol) || !st.ent_xz) return bad("assert near <ent|player> <x> <z> <tol>");
      const float tx = std::strtof(args[3].c_str(), nullptr), tz = std::strtof(args[4].c_str(), nullptr);
      if (args[2] == "player") {
        if (!st.have_player) return bad("assert near: no player");
        x = st.px;
        z = st.pz;
      } else if (!to_int(args[2], ent_id) || !st.ent_xz(ent_id, x, z)) {
        return bad("assert near: no such entity");
      }
      const float dist = std::hypot(x - tx, z - tz);
      log::info("route: {} at {:.0f},{:.0f}, {:.1f} from {:.0f},{:.0f}", args[2], static_cast<double>(x), static_cast<double>(z), static_cast<double>(dist),
                static_cast<double>(tx), static_cast<double>(tz));
      if (dist > static_cast<float>(tol)) return bad(std::format("{} is {:.1f} from {:.0f},{:.0f} (tol {})", args[2], static_cast<double>(dist), static_cast<double>(tx), static_cast<double>(tz), tol));
    } else if (args[1] == "swaps") {
      // assert swaps <n>: in-place art swaps of the field room since `snap`
      int want = 0;
      if (!to_int(args[2], want)) return bad("assert swaps <n>");
      const u64 got = st.art_swaps - snap_.art_swaps;
      if (got != static_cast<u64>(want)) return bad(std::format("{} art swaps since the snap, expected {}", got, want));
    } else if (args[1] == "traceclip") {
      // assert traceclip <max_src_moves> <max_clip_changes>: the last `trace` (clip / keyframe per tick)
      int back = 0, chg = 0;
      if (args.size() < 4 || !to_int(args[2], back) || !to_int(args[3], chg)) return bad("assert traceclip <max_src_moves> <max_clip_changes>");
      log::info("route: traced clip: {} cross-fade source moves, {} clip changes", trace_back_jumps_, trace_clip_changes_);
      if (trace_back_jumps_ > back || trace_clip_changes_ > chg)
        return bad(std::format("traced clip: {} source moves / {} clip changes, allowed {} / {}", trace_back_jumps_, trace_clip_changes_, back, chg));
    } else if (args[1] == "traceheadturn") {
      // assert traceheadturn <ticks> <span>: the last `trace` saw the head turn (ax range in 4096/turn)
      int ticks = 0, span = 0;
      if (args.size() < 4 || !to_int(args[2], ticks) || !to_int(args[3], span)) return bad("assert traceheadturn <ticks> <span>");
      log::info("route: traced head turned on {} ticks, ax {}..{}", trace_head_ticks_, trace_head_min_, trace_head_max_);
      if (trace_head_ticks_ < ticks || trace_head_max_ - trace_head_min_ < span)
        return bad(std::format("traced head turned on {} ticks over ax {}..{}, expected >= {} ticks / span {}", trace_head_ticks_, trace_head_min_,
                               trace_head_max_, ticks, span));
    } else if (args[1] == "traceyaw") {
      // assert traceyaw <ticks> <octants>: the last `trace` saw the model yaw turn (scripted facing)
      int ticks = 0, oct = 0;
      if (args.size() < 4 || !to_int(args[2], ticks) || !to_int(args[3], oct)) return bad("assert traceyaw <ticks> <octants>");
      const int got_oct = std::popcount(static_cast<unsigned>(trace_yaw_octants_));
      log::info("route: traced yaw turned on {} ticks, {} octants", trace_yaw_moves_, got_oct);
      if (trace_yaw_moves_ < ticks || got_oct < oct)
        return bad(std::format("traced yaw turned on {} ticks / {} octants, expected >= {} / {}", trace_yaw_moves_, got_oct, ticks, oct));
    } else if (args[1] == "screen") {
      // assert screen right|left|up|down: the player moved that way on screen since `mark`
      float x = 0, y = 0;
      if (!st.ent_xz || !st.ent_xz(-1, x, y)) return bad("assert screen: no player");
      const float dx = x - mark_x_, dy = y - mark_y_;
      log::info("route: screen delta {:.1f},{:.1f}", dx, dy);
      const bool ok = args[2] == "right" ? dx > 8 && std::fabs(dx) > std::fabs(dy)
                    : args[2] == "left"  ? dx < -8 && std::fabs(dx) > std::fabs(dy)
                    : args[2] == "up"    ? dy < -1 : args[2] == "down" ? dy > 1 : false;
      if (!ok) return bad(std::format("player moved {:.1f},{:.1f} on screen, expected {}", dx, dy, args[2]));
    } else if (args[1] == "facing" || args[1] == "gap" || args[1] == "level") {
      auto who = [&](const std::string& token) {
        if (token == "player") return -1;
        if (token.size() == 2 && token[0] == 'p' && token[1] >= '0' && token[1] <= '2' && st.party_ent) {
          const int party_ent = st.party_ent(token[1] - '0');
          return party_ent < 0 ? -2 : party_ent;
        }
        int ent_id = -2;
        to_int(token, ent_id);
        return ent_id;
      };
      if (args[1] == "facing") {
        int want = 0, tol = 64;
        if (args.size() < 4 || !to_int(args[3], want) || !st.ent_facing) return bad("assert facing <who> <angle> [tol]");
        if (args.size() > 4) to_int(args[4], tol);
        const int ent_id = who(args[2]);
        const int got = st.ent_facing(ent_id);
        const int diff = ((got - want) & 0xFFF) > 0x800 ? 0x1000 - ((got - want) & 0xFFF) : ((got - want) & 0xFFF);
        log::info("route: facing of {} is {:03X} (want {:03X})", args[2], got, want & 0xFFF);
        if (diff > tol) return bad(std::format("facing of {} is {:03X}, expected {:03X} +-{}", args[2], got, want & 0xFFF, tol));
      } else if (args[1] == "level") {
        int tol = 0;
        float y0 = 0, y1 = 0, bits0 = 0, bits1 = 0;
        if (args.size() < 5 || !to_int(args[4], tol) || !st.ent_xz) return bad("assert level <a> <b> <tol>");
        const int ea = who(args[2]), eb = who(args[3]);
        if (ea < 0 || eb < 0 || !st.ent_xz(-3000 - ea, y0, bits0) || !st.ent_xz(-3000 - eb, y1, bits1)) return bad("assert level: no such entity");
        log::info("route: level {} - {} = {:.1f}", args[2], args[3], static_cast<double>(y1 - y0));
        if (std::fabs(y1 - y0) > static_cast<float>(tol)) return bad(std::format("heights {:.1f} and {:.1f} differ by more than {}", static_cast<double>(y0), static_cast<double>(y1), tol));
      } else {
        int lo = 0, hi = 0;
        float x0 = 0, z0 = 0, x1 = 0, z1 = 0;
        if (args.size() < 6 || !to_int(args[4], lo) || !to_int(args[5], hi) || !st.ent_xz) return bad("assert gap <args> <b> <min> <max>");
        const int ea = who(args[2]), eb = who(args[3]);
        auto pos = [&](int ent_id, float& x, float& z) { return ent_id == -1 ? (x = st.px, z = st.pz, st.have_player) : st.ent_xz(ent_id, x, z); };
        if (!pos(ea, x0, z0) || !pos(eb, x1, z1)) return bad("assert gap: no such entity");
        const float dist = std::hypot(x1 - x0, z1 - z0);
        log::info("route: gap {} - {} = {:.1f}", args[2], args[3], static_cast<double>(dist));
        if (dist < static_cast<float>(lo) || dist > static_cast<float>(hi)) return bad(std::format("gap {:.1f} outside {}..{}", static_cast<double>(dist), lo, hi));
      }
    } else if (args[1] == "offmesh") {
      // assert offmesh <p1|p2|ent N|npcs> <max>: ticks that entity stood off the walkable mesh
      int ent_id = -2, max_ticks = 0;
      float count = 0, unused = 0;
      // Worst of every placed model entity that is not a party member.
      if (args.size() >= 4 && args[2] == "npcs") {
        if (!to_int(args[3], max_ticks) || !st.ent_xz) return bad("assert offmesh npcs <max>");
        int worst = -1;
        for (int npc = 0; npc < 128 && st.ent_xz(-1000 - npc, count, unused); ++npc)
          if (count > static_cast<float>(worst)) worst = static_cast<int>(count), ent_id = npc;
        log::info("route: worst npc off-mesh ticks = {} (entity {})", worst, ent_id);
        if (worst > max_ticks) return bad(std::format("entity {} stood off the walk mesh for {} ticks (max {})", ent_id, worst, max_ticks));
      } else {
        const bool by_ent = args.size() >= 5 && args[2] == "ent";
        if (by_ent) {
          if (!to_int(args[3], ent_id) || !to_int(args[4], max_ticks) || !st.ent_xz) return bad("assert offmesh ent <n> <max>");
        } else {
          if (args.size() < 4 || !to_int(args[3], max_ticks) || !st.ent_xz || !st.party_ent || args[2].size() != 2 || args[2][0] != 'p') return bad("assert offmesh p1|p2|ent <n>|npcs <max>");
          ent_id = st.party_ent(args[2][1] - '0');
        }
        if (ent_id < 0 || !st.ent_xz(-1000 - ent_id, count, unused)) return bad("assert offmesh: no such member");
        log::info("route: {} off-mesh ticks = {}", args[2], static_cast<int>(count));
        if (static_cast<int>(count) > max_ticks) return bad(std::format("{} stood off the walk mesh for {} ticks (max {})", args[2], static_cast<int>(count), max_ticks));
      }
    } else if (args[1] == "rel") {
      // assert rel <who> <ref> <dx> <dy> <tol>: screen offset of who from ref (px, p0..p2 or entity) within tol
      auto ent_of = [&](const std::string& token) {
        int ent_id = -2;
        if (token.size() == 2 && token[0] == 'p' && token[1] >= '0' && token[1] <= '2' && st.party_ent) ent_id = st.party_ent(token[1] - '0');
        else to_int(token, ent_id);
        return ent_id;
      };
      int dx = 0, dy = 0, tol = 10;
      float x0 = 0, y0 = 0, x1 = 0, y1 = 0;
      const int ea = ent_of(args[2]), eb = ent_of(args.size() > 3 ? args[3] : "");
      if (args.size() < 7 || !to_int(args[4], dx) || !to_int(args[5], dy) || !to_int(args[6], tol) || !st.ent_xz || ea < 0 || eb < 0 ||
          !st.ent_xz(-100 - ea, x0, y0) || !st.ent_xz(-100 - eb, x1, y1))
        return bad("assert rel <who> <ref> <dx> <dy> <tol>");
      const float ox = x0 - x1, oy = y0 - y1;
      log::info("route: screen offset of {} from {} = {:.1f},{:.1f} (want {},{} +-{})", args[2], args[3], static_cast<double>(ox),
                static_cast<double>(oy), dx, dy, tol);
      if (std::fabs(ox - static_cast<float>(dx)) > static_cast<float>(tol) || std::fabs(oy - static_cast<float>(dy)) > static_cast<float>(tol))
        return bad(std::format("{} is at {:.1f},{:.1f} from {} on screen, expected {},{} +-{}", args[2], static_cast<double>(ox),
                               static_cast<double>(oy), args[3], dx, dy, tol));
    } else if (args[1] == "text") {
      // assert text <words...>: the open dialogue's message contains the words
      std::string want;
      for (size_t i = 2; i < args.size(); ++i) want += (i > 2 ? " " : "") + args[i];
      const std::string got = st.dialogue && st.dialogue_text ? st.dialogue_text() : std::string();
      if (!st.dialogue || got.find(want) == std::string::npos) return bad("dialogue text is '" + got + "', expected '" + want + "'");
    } else if (args[1] == "choiceline") {
      // assert choiceline <n>: the choice hand / highlight sits on message line n (translated numbering)
      int line_no = 0;
      if (args.size() < 3 || !to_int(args[2], line_no)) return bad("assert choiceline <n>");
      if (st.choice_line != line_no) return bad("choice hand is on line " + std::to_string(st.choice_line) + ", expected " + args[2]);
    } else if (args[1] == "notext") {
      // assert notext <words...>: a dialogue is open and its message does not contain the words
      std::string want;
      for (size_t i = 2; i < args.size(); ++i) want += (i > 2 ? " " : "") + args[i];
      const std::string got = st.dialogue && st.dialogue_text ? st.dialogue_text() : std::string();
      if (!st.dialogue || got.find(want) != std::string::npos) return bad("dialogue text is '" + got + "', must not contain '" + want + "'");
    } else if (args[1] == "dialogue") {
      if (st.dialogue != (args[2] == "open")) return bad("dialogue is " + std::string(st.dialogue ? "open" : "closed"));
    } else if (args[1] == "portrait") {
      if (!st.dialogue || st.portrait != args[2]) return bad("portrait is " + (st.dialogue ? st.portrait : std::string("closed")) + ", expected " + args[2]);
    } else if (args[1] == "battle" && args[2] == "events") {
      // assert battle events <w1|a|w2...>: the battle view's window / action order STARTS with exactly these tokens
      const std::vector<std::string> got = st.battle_events ? st.battle_events() : std::vector<std::string>();
      std::string want, have;
      for (size_t i = 3; i < args.size(); ++i) want += (i > 3 ? " " : "") + args[i];
      for (size_t i = 0; i < got.size(); ++i) have += (i ? " " : "") + got[i];
      if (args.size() < 4 || have.compare(0, want.size(), want) != 0 || (have.size() > want.size() && have[want.size()] != ' '))
        return bad("battle events are [" + have + "], expected to start with [" + want + "]");
    } else if (args[1] == "battle" && args[2] == "plate") {
      // assert battle plate [word]: the last versus battle ended on its outcome plate (with that word)
      std::string want;
      for (size_t i = 3; i < args.size(); ++i) want += (i > 3 ? " " : "") + args[i];
      const std::string got = st.battle_plate ? st.battle_plate() : std::string();
      if (got.empty() || (!want.empty() && got != want)) return bad("versus plate is '" + got + "', expected '" + (want.empty() ? "any" : want) + "'");
    } else if (args[1] == "battle" && args[2] == "camera") {
      std::string want;
      for (size_t i = 3; i < args.size(); ++i) want += (i > 3 ? " " : "") + args[i];
      const std::string got = st.battle_camera ? st.battle_camera() : std::string();
      if (got != want) return bad("battle camera is '" + got + "', expected '" + want + "'");
    } else if (args[1] == "battle" && args[2] == "menu") {
      // assert battle menu <slot|-> <guards>: the PC whose top menu is up and the guard digit of each party slot
      std::string want;
      for (size_t i = 3; i < args.size(); ++i) want += (i > 3 ? " " : "") + args[i];
      const std::string got = st.battle_menu ? st.battle_menu() : std::string();
      if (got != want) return bad("battle menu is '" + got + "', expected '" + want + "'");
    } else if (args[1] == "battle" && args[2] == "hitbox") {
      // assert battle hitbox <shown> <cursor> <waiting> <stamina>: the HIT% box of the menu PC
      std::string want;
      for (size_t i = 3; i < args.size(); ++i) want += (i > 3 ? " " : "") + args[i];
      const std::string got = st.battle_hit_box ? st.battle_hit_box() : std::string();
      if (got != want) return bad("battle hit box is '" + got + "', expected '" + want + "'");
    } else if (args[1] == "battle" && args[2] == "meter") {
      // assert battle meter <shown> <picks> <ended>: the HIT% pick meter, the recorded picks' strengths and how many of them ended
      std::string want;
      for (size_t i = 3; i < args.size(); ++i) want += (i > 3 ? " " : "") + args[i];
      const std::string got = st.battle_hit_meter ? st.battle_hit_meter() : std::string();
      if (got != want) return bad("battle meter is '" + got + "', expected '" + want + "'");
    } else if (args[1] == "battle" && args[2] == "facing") {
      // assert battle facing <yaw|-> x3: the yaw each party slot's model shows
      std::string want;
      for (size_t i = 3; i < args.size(); ++i) want += (i > 3 ? " " : "") + args[i];
      const std::string got = st.battle_facing ? st.battle_facing() : std::string();
      if (got != want) return bad("battle facing is '" + got + "', expected '" + want + "'");
    } else if (args[1] == "battle") {
      if (st.battle != (args[2] == "active")) return bad("battle is " + std::string(st.battle ? "active" : "inactive"));
    } else if (args[1] == "guide") {
      int page;
      if (!to_int(args[2], page)) return bad("assert guide <0|1|2>");
      if (st.guide_page != page) return bad("guide page is " + std::to_string(st.guide_page) + ", expected " + args[2]);
    } else if (args[1] == "icons") {
      int count;
      if (!to_int(args[2], count)) return bad("assert icons <n>");
      if (st.feature_icons != count) return bad("feature icons drawn: " + std::to_string(st.feature_icons) + ", expected " + args[2]);
    } else if (args[1] == "pause") {
      if (st.pause != (args[2] == "open")) return bad(std::string("the pause screen is ") + (st.pause ? "up" : "not up"));
    } else if (args[1] == "dialoguelog") {
      // open|closed, entries <min> [max] (the entries the open window lists), cursor <n> (its selected entry, 0 = the oldest)
      const bool open = st.dialogue_log >= 0;
      int low = 0, high = 0;
      if (args[2] == "open" || args[2] == "closed") {
        if (open != (args[2] == "open")) return bad(std::string("the dialogue log window is ") + (open ? "up" : "not up"));
      } else if (args[2] == "entries" && args.size() > 3 && to_int(args[3], low)) {
        high = args.size() > 4 && to_int(args[4], high) ? high : 1 << 30;
        if (st.dialogue_log < low || st.dialogue_log > high) return bad(std::format("the dialogue log window lists {} entries", st.dialogue_log));
        log::info("route: the dialogue log window lists {} entries, cursor on {}", st.dialogue_log, st.dialogue_log_cursor);
      } else if (args[2] == "cursor" && args.size() > 3 && to_int(args[3], low)) {
        if (!open || st.dialogue_log_cursor != low) return bad(std::format("the dialogue log cursor is on {}", st.dialogue_log_cursor));
      } else {
        return bad("assert dialoguelog open|closed | entries <min> [max] | cursor <n>");
      }
    } else if (args[1] == "retry") {
      if (st.retry != (args[2] == "open")) return bad(std::string("the retry choice is ") + (st.retry ? "up" : "not up"));
    } else if (args[1] == "flow") {
      if (st.flow != args[2]) return bad("flow is " + st.flow);
    } else if (args[1] == "menu" || args[1] == "shop" || args[1] == "movie") {
      const bool want = args[2] == "open" || args[2] == "playing";
      const bool cur = args[1] == "movie" ? st.movie : args[1] == "menu" ? st.menu : st.shop;
      if (cur != want) return bad(args[1] + (cur ? " is up" : " is not up"));
    } else if (args[1] == "name") {
      int id = 0;
      if (args.size() < 4 || !to_int(args[2], id) || !st.char_name) return bad("assert name <char> <text>");
      const std::string expected = args[3] == "-" ? std::string() : std::string(args[3]);
      if (st.char_name(id) != expected) return bad(std::format("name of {} is '{}', expected '{}'", id, st.char_name(id), args[3]));
    } else if (args[1] == "party") {
      if (!st.party || st.party() != args[2]) return bad("party is " + (st.party ? st.party() : std::string("?")) + ", expected " + args[2]);
    } else if (args[1] == "disc") {
      int want = 0;
      if (!to_int(args[2], want) || !st.disc || st.disc() != want) return bad(std::format("disc is {}", st.disc ? st.disc() : -1));
    } else if (args[1] == "location") {
      int want = 0;
      if (!to_int(args[2], want) || !st.location || st.location() != want) return bad(std::format("location is {}", st.location ? st.location() : -1));
    } else if (args[1] == "song") {
      int want = -1;
      if ((args[2] != "none" && !to_int(args[2], want)) || !st.song || st.song() != want) return bad(std::format("song is {}", st.song ? st.song() : -2));
    } else if (args[1] == "gold") {
      int want = 0;
      if (!to_int(args[2], want) || !st.gold || st.gold() != want) return bad(std::format("gold is {}", st.gold ? st.gold() : -1));
    } else if (args[1] == "option") {
      int mask = 0;
      if (args.size() < 4 || !to_hex(args[2], mask) || !st.options) return bad("assert option <hexmask> set|clear");
      const int got = st.options();
      if (((got & mask) == mask) != (args[3] == "set")) return bad(std::format("options word is {:#06x}, expected {:#x} {}", got, mask, args[3]));
    } else if (args[1] == "config") {
      if (args.size() < 5 || !st.config_value) return bad("assert config <section> <key> <value>");
      const std::string got = st.config_value(args[2], args[3]);
      if (got != args[4]) return bad(std::format("[{}] {} is '{}', expected '{}'", args[2], args[3], got, args[4]));
      log::info("route: [{}] {} is {}", args[2], args[3], got);
    } else if (args[1] == "result") {
      int want = 0;
      if (!to_int(args[2], want) || st.battle_result != want) return bad(std::format("BATTLE_RESULT is {}", st.battle_result));
    } else if (args[1] == "hp") {
      // assert hp <char> <min> <max>
      int id = 0, lo = 0, hi = 0;
      if (args.size() < 5 || !to_int(args[2], id) || !to_int(args[3], lo) || !to_int(args[4], hi) || !st.char_stat) return bad("assert hp <char> <min> <max>");
      const int got = st.char_stat(id, 0);
      log::info("route: char {} HP {} / {} (want {}..{})", id, got, st.char_stat(id, 1), lo, hi);
      if (got < lo || got > hi) return bad(std::format("char {} HP is {}, expected {}..{}", id, got, lo, hi));
    } else if (args[1] == "status") {
      // assert status <char> <hexmask> set|clear
      int id = 0, mask = 0;
      if (args.size() < 5 || !to_int(args[2], id) || !to_hex(args[3], mask) || !st.char_stat) return bad("assert status <char> <hexmask> set|clear");
      const int got = st.char_stat(id, 2);
      const bool want_set = args[4] == "set";
      log::info("route: char {} status {:#x}", id, got);
      if (got < 0 || ((got & mask) == mask) != want_set) return bad(std::format("char {} status is {:#x}, expected {:#x} {}", id, got, mask, args[4]));
    } else if (args[1] == "remote") {
      int want = 0;
      if (!to_int(args[2], want) || !st.remote_drawn) return bad("assert remote <n>");
      const int got = st.remote_drawn();
      log::info("route: {} remote parties drawn (want {})", got, want);
      if (got != want) return bad(std::format("{} remote parties drawn, expected {}", got, want));
    } else {
      return bad("unknown assert " + args[1]);
    }
    return true;
  }
  if (op == "load") {
    if (args.size() < 2) return bad("load <room> [param]");
    out.load_room = args[1];
    out.load_param = 0;
    if (args.size() > 2) to_int(args[2], out.load_param);
    return true;
  }
  // set model <char> <byte>: D9 + DA on a party member
  if (op == "set" && args.size() >= 4 && args[1] == "model") {
    int id = 0, value = 0;
    if (!to_int(args[2], id) || !to_int(args[3], value) || !st.set_char_stat) return bad("set model <char> <byte>");
    st.set_char_stat(id, 3, value);
    return true;
  }
  // set hp <char> <value> | set status <char> <hexbits>
  if (op == "set" && args.size() >= 4 && (args[1] == "hp" || args[1] == "status")) {
    int id = 0, value = 0;
    const bool hp = args[1] == "hp";
    if (!to_int(args[2], id) || !(hp ? to_int(args[3], value) : to_hex(args[3], value)) || !st.set_char_stat) return bad("set hp|status <char> <value>");
    st.set_char_stat(id, hp ? 0 : 2, value);
    return true;
  }
  // put beside <ent> [dist]: the party beside entity <ent> where it stands now, the leader facing it (the host picks the spot)
  if (op == "put" && args.size() > 1 && args[1] == "beside") {
    int ent = 0, dist = 0;
    if (args.size() < 3 || !to_int(args[2], ent) || ent < 0 || (args.size() > 3 && (!to_int(args[3], dist) || dist < 0)))
      return bad("put beside <ent> [dist]");
    out.put_beside = ent;
    out.put_dist = static_cast<float>(dist);
    return true;
  }
  // talk <ent>: put beside it and its talk started in the same tick (the host starts its talk script directly when it can't be talked to)
  if (op == "talk") {
    int ent = 0;
    if (args.size() < 2 || !to_int(args[1], ent) || ent <= 0) return bad("talk <ent>");
    out.put_beside = ent;
    out.put_dist = 0;
    out.talk = true;
    return true;
  }
  // put [ent <n> | v] <x> <z>
  if (op == "put") {
    int x = 0, z = 0, ent = -1;
    const bool in_v = args.size() > 1 && args[1] == "v";
    const size_t at = args.size() > 1 && args[1] == "ent" ? 3 : in_v ? 2 : 1;
    if (args.size() < at + 2 || (at == 3 && !to_int(args[2], ent)) || !to_int(args[at], x) || !to_int(args[at + 1], z))
      return bad("put [ent <n> | v] <x> <z>");
    out.put = true;
    out.put_v = in_v;
    out.put_ent = ent;
    out.put_x = static_cast<float>(x);
    out.put_z = static_cast<float>(z);
    return true;
  }
  if (op == "set" && args.size() >= 4 && args[1] == "invincible") {
    int party = 0, enemies = 0;
    if (!to_int(args[2], party) || !to_int(args[3], enemies)) return bad("set invincible <party 0|1> <enemies 0|1>");
    out.invincible_party = party != 0;
    out.invincible_enemies = enemies != 0;
    return true;
  }
  if (op == "set" && args.size() >= 5 && args[1] == "battle" && args[2] == "hp") {
    int unit = 0, value = 0;
    std::string v = args[4];
    const bool percent = !v.empty() && v.back() == '%';
    if (percent) v.pop_back();
    if (!to_int(args[3], unit) || unit < 0 || !to_int(v, value) || value < 0) return bad("set battle hp <unit> <n | n%>");
    out.hp_unit = unit;
    out.hp_value = value;
    out.hp_percent = percent;
    return true;
  }
  if (op == "set" && args.size() >= 3 && args[1] == "critical") {
    int on = 0;
    if (!to_int(args[2], on)) return bad("set critical <0|1>");
    out.critical = on != 0;
    return true;
  }
  if (op == "set" && args.size() >= 3 && args[1] == "hit") {
    int on = 0;
    if (!to_int(args[2], on)) return bad("set hit <0|1>");
    out.hit = on != 0;
    return true;
  }
  if (op == "set" && args.size() >= 4 && args[1] == "buttons") {
    int index = 0, value = 0;
    if (!to_int(args[2], index) || index < 0 || index > 3 || !to_hex(args[3], value)) return bad("set buttons <0..3> <hexword>");
    out.set_buttons = true;
    out.buttons_index = index;
    out.buttons_value = value;
    return true;
  }
  if (op == "set" && args.size() >= 4 && args[1] == "group") {
    int group = 0, value = 0;
    if (!to_int(args[2], group) || group < 0 || group > 31 || !to_int(args[3], value)) return bad("set group <0..31> <0|1>");
    out.set_group = true;
    out.group = group;
    out.group_on = value;
    return true;
  }
  if (op == "set" && args.size() >= 4 && args[1] == "option") {
    int mask = 0, value = 0;
    if (!to_hex(args[2], mask) || !to_int(args[3], value)) return bad("set option <hexmask> <0|1>");
    out.set_option = true;
    out.option_mask = mask;
    out.option_on = value;
    return true;
  }
  if (op == "set" && args.size() >= 3 && args[1] == "skin") {
    int skin = 0;
    if (!to_int(args[2], skin) || skin < 0 || skin > 255) return bad("set skin <0..255>");
    out.set_skin = true;
    out.skin = skin;
    return true;
  }
  if (op == "set") {
    int id = 0, value = 0;
    if (args.size() < 4 || args[1] != "var" || !to_hex(args[2], id) || !to_int(args[3], value)) return bad("set var <hexid> <value>");
    out.set_var = true;
    out.var_id = id;
    out.var_value = value;
    return true;
  }
  // mark ent <n>: remember an entity's world position for `assert moved`
  if (op == "mark" && args.size() >= 3 && args[1] == "ent") {
    int ent_id = 0;
    if (!to_int(args[2], ent_id) || !st.ent_xz || !st.ent_xz(ent_id, ent_mark_x_, ent_mark_z_)) return bad("mark ent <n>: no such entity");
    return true;
  }
  // mark anim: from now on count, per tick, the changes of each party member's submitted clip for `assert changes`
  if (op == "mark" && args.size() >= 2 && args[1] == "anim") {
    anim_mark_ = true;
    anim_last_.fill(-1);
    anim_changes_.fill(0);
    return true;
  }
  if (op == "mark" && args.size() >= 2 && args[1] == "time") {
    time_mark_ = st.tick;
    return true;
  }
  // mark: remember the player's screen position for `assert screen`
  if (op == "mark") {
    if (!st.ent_xz || !st.ent_xz(-1, mark_x_, mark_y_)) return bad("mark: no player on screen");
    return true;
  }
  if (op == "pos") {
    log::info("route: tick {} room {} player {:.0f},{:.0f} yaw {:03X}", st.tick, st.room, st.px, st.pz, st.control_yaw);
    return true;
  }
  // trace <ent> <ticks>: log the entity's position / facing every tick, then a speed / turn summary
  if (op == "trace") {
    int ent_id = 0, trace_ticks = 0;
    if (args.size() < 3 || !to_int(args[1], ent_id) || !to_int(args[2], trace_ticks)) return bad("trace <ent> <ticks>");
    float x = 0, z = 0;
    if (!st.ent_xz || !st.ent_xz(ent_id, x, z)) return bad("trace: no such entity");
    const int facing = st.ent_facing ? st.ent_facing(ent_id) : 0;
    const int yw = st.ent_yaw ? st.ent_yaw(ent_id) : facing;
    if (phase_ == 0) {
      phase_ = 1;
      aux_ = 0;
      trace_x_ = x;
      trace_z_ = z;
      trace_f_ = facing;
      trace_max_step_ = 0;
      trace_max_turn_ = 0;
      trace_moving_ = 0;
      trace_idle_runs_ = 0;
      trace_idle_ = 0;
      trace_y_ = yw;
      trace_yaw_moves_ = 0;
      trace_yaw_octants_ = 1 << (((yw + 0x100) & 0xFFF) >> 9);
      trace_clip_ = st.ent_clip ? st.ent_clip(ent_id, false) : -1;
      trace_src_ = -1;
      trace_back_jumps_ = trace_clip_changes_ = 0;
      trace_head_ticks_ = trace_head_min_ = trace_head_max_ = 0;
    } else {
      const int ck = st.ent_clip ? st.ent_clip(ent_id, false) : -1;
      const int sk = st.ent_clip ? st.ent_clip(ent_id, true) : -1;
      if (ck != trace_clip_ && ((ck >> 12) != (trace_clip_ >> 12) || ck < 0 || trace_clip_ < 0)) ++trace_clip_changes_;
      // a cross-fade source is frozen: its keyframe may not move, nor wrap back to the start
      if (sk >= 0 && trace_src_ >= 0 && (sk >> 12) == (trace_src_ >> 12) && sk != trace_src_) ++trace_back_jumps_;
      log::info("route: trace ent {} t {} clip {} key4 {} fade-source {} key4 {}", ent_id, aux_, ck >> 12, ck & 0xFFF, sk >> 12, sk & 0xFFF);
      int hax = 0, haz = 0;
      if (st.ent_head && st.ent_head(ent_id, hax, haz)) {
        if (trace_head_ticks_++ == 0) trace_head_min_ = trace_head_max_ = hax;
        trace_head_min_ = std::min(trace_head_min_, hax);
        trace_head_max_ = std::max(trace_head_max_, hax);
        log::info("route: trace ent {} t {} head ax {} az {}", ent_id, aux_, hax, haz);
      }
      trace_clip_ = ck;
      trace_src_ = sk;
      const float dist = std::hypot(x - trace_x_, z - trace_z_);
      int dt = (facing - trace_f_) & 0xFFF;
      if (dt > 0x800) dt -= 0x1000;
      trace_max_step_ = std::max(trace_max_step_, dist);
      trace_max_turn_ = std::max(trace_max_turn_, std::abs(dt));
      if (dist > 0.01f) {
        ++trace_moving_;
        if (trace_idle_ > 0) ++trace_idle_runs_;
        trace_idle_ = 0;
      } else {
        ++trace_idle_;
      }
      if (yw != trace_y_) ++trace_yaw_moves_;
      trace_yaw_octants_ |= 1 << (((yw + 0x100) & 0xFFF) >> 9);
      float y = 0, anim_bits = 0;
      st.ent_xz(-3000 - ent_id, y, anim_bits);
      float pitch = 0, drawn = 0;
      st.ent_xz(-4000 - ent_id, pitch, drawn);
      log::info("route: trace ent {} t {} x {:.1f} z {:.1f} y {:.1f} anim {} step {:.2f} facing {:03X} dturn {} yaw {:03X} pitch {} drawn {} fade {:.3f}",
                ent_id, aux_, static_cast<double>(x), static_cast<double>(z), static_cast<double>(y), static_cast<int>(anim_bits) & 0xFFFF,
                static_cast<double>(dist), facing, dt, yw, static_cast<int>(pitch), static_cast<int>(drawn), static_cast<double>(st.fade));
      trace_y_ = yw;
      trace_x_ = x;
      trace_z_ = z;
      trace_f_ = facing;
    }
    if (++aux_ > static_cast<u64>(trace_ticks)) {
      log::info("route: trace ent {} summary: ticks {} moving {} legs {} max step {:.2f} u/tick max facing change {} per tick, yaw turned on {} ticks, "
                "{} octants", ent_id, trace_ticks, trace_moving_, trace_idle_runs_, static_cast<double>(trace_max_step_), trace_max_turn_, trace_yaw_moves_,
                std::popcount(static_cast<unsigned>(trace_yaw_octants_)));
      return true;
    }
    return false;
  }
  // track <ticks> [keys] [ent...]: in the background, log every party member's position, height, submitted clip and facing each tick,
  // then the same for the listed entities; `keys` adds the playing clip and its keyframe to every group
  if (op == "track") {
    if (args.size() < 2 || !to_int(args[1], track_left_) || !st.ent_xz || !st.party_ent) return bad("track <ticks> [keys] [ent...]");
    track_n_ = 0;
    track_ents_.clear();
    track_keys_ = false;
    for (size_t i = 2; i < args.size(); ++i) {
      int ent_id = 0;
      if (args[i] == "keys") track_keys_ = true;
      else if (to_int(args[i], ent_id) && ent_id >= 0) track_ents_.push_back(ent_id);
      else return bad("track <ticks> [keys] [ent...]");
    }
    return true;
  }
  if (op == "dump") {
    out.dump = true;
    return true;
  }
  // art hd|original|modded|toggle: the host switches like F6 (toggle = HD-family <-> original)
  if (op == "art") {
    if (args.size() < 2 || (args[1] != "hd" && args[1] != "original" && args[1] != "modded" && args[1] != "toggle")) return bad("art hd|original|modded|toggle");
    out.art = args[1];
    return true;
  }
  // settings <tab>|close: open the settings window on a tab, or close it
  if (op == "settings") {
    if (args.size() < 2) return bad("settings <tab>|close");
    out.settings = args[1];
    return true;
  }
  // snap [hexvar...]: remember the state `assert same` compares
  if (op == "snap") {
    Snap snap;
    snap.room = st.room;
    snap.flow = st.flow;
    snap.room_loads = st.room_loads;
    snap.art_swaps = st.art_swaps;
    snap.battle_starts = st.battle_starts;
    snap.title_plays = st.title_plays;
    snap.title_seq = st.title_seq;
    snap.battle = st.battle;
    snap.battle_sig = st.battle_sig ? st.battle_sig() : std::string();
    snap.field_ticks = st.field_ticks;
    snap.dialogue = st.dialogue_progress ? st.dialogue_progress() : std::vector<int>();
    for (int ent_id = 0; ent_id < 128 && st.room_valid; ++ent_id) {
      Snap::EntState ent;
      ent.ok = st.ent_xz && st.ent_xz(ent_id, ent.x, ent.z);
      if (ent.ok) {
        ent.facing = st.ent_facing ? st.ent_facing(ent_id) : 0;
        ent.yaw = st.ent_yaw ? st.ent_yaw(ent_id) : 0;
      }
      snap.ents.push_back(ent);
    }
    while (!snap.ents.empty() && !snap.ents.back().ok) snap.ents.pop_back();
    for (size_t i = 1; i < args.size(); ++i) {
      int id = 0;
      if (!to_hex(args[i], id)) return bad("snap [hexvar...]");
      snap.vars.emplace_back(id, st.var ? st.var(id) : 0);
    }
    snap_ = std::move(snap);
    log::info("route: snap: room {} flow {} {} entities, room loads {}, title {} x{}, battle [{}]", snap_.room, snap_.flow, snap_.ents.size(),
              snap_.room_loads, snap_.title_seq, snap_.title_plays, snap_.battle_sig);
    return true;
  }
  // request: issued once; the screen it opens is handled by the following wait / tap lines
  if (op == "request") {
    if (args.size() < 2) return bad("request <kind> [arg] [arg2] [arg3]");
    if (phase_ == 0) {
      out.request = args[1];
      out.request_arg = out.request_arg2 = out.request_arg3 = 0;
      out.request_text = args.size() > 2 ? args[2] : std::string();
      if (args.size() > 2) to_int(args[2], out.request_arg);
      if (args.size() > 3) to_int(args[3], out.request_arg2);
      if (args.size() > 4) to_int(args[4], out.request_arg3);
      phase_ = 1;
      aux_ = st.tick;
      return false;
    }
    // Let the host take the request.
    return st.tick - aux_ >= 4;
  }
  // remote add|move|state|clear: a test remote party, handed to the host
  if (op == "remote") {
    const std::string kind = args.size() > 1 ? args[1] : std::string();
    net::RemoteParty& party = out.remote_party;
    net::LeaderPose& pose = party.pose;
    int state = 0;
    if (kind == "add") {
      if (args.size() < 11 ||!to_int(args[4], party.models[0]) || !to_int(args[5], party.models[1]) || !to_int(args[6], party.models[2]) ||
          !to_int(args[7], pose.x) || !to_int(args[8], pose.y) || !to_int(args[9], pose.z) || !to_int(args[10], pose.facing))
        return bad("remote add <pid> <name> <m0> <m1> <m2> <x> <y> <z> <facing>");
      party.name = args[3];
      pose.clip = 1;
    } else if (kind == "move") {
      int moving = 0;
      if (args.size() < 9 || !to_int(args[3], pose.x) || !to_int(args[4], pose.y) || !to_int(args[5], pose.z) || !to_int(args[6], pose.facing) ||
          !to_int(args[7], pose.clip) || !to_int(args[8], moving))
        return bad("remote move <pid> <x> <y> <z> <facing> <clip> <moving>");
      pose.moving = moving != 0;
    } else if (kind == "state") {
      if (args.size() < 4 || !to_int(args[3], state) || state < 0 || state > 3) return bad("remote state <pid> <0..3>");
      pose.state = static_cast<net::PresenceState>(state);
    } else if (kind != "clear") {
      return bad("remote add|move|state|clear");
    }
    if (kind != "clear") party.pid = args[2];
    out.remote = kind;
    return true;
  }
  if (op == "log") {
    std::string message;
    for (size_t i = 1; i < args.size(); ++i) message += (i > 1 ? " " : "") + args[i];
    log::info("route: {}", message);
    out.note = message;
    return true;
  }
  if (op == "read") {
    if (args.size() < 2 || !to_int(args[1], read_ticks_) || read_ticks_ < 0) return bad("read <ticks>");
    read_still_ = 0;
    read_prev_.clear();
    return true;
  }
  if (op == "quit") {
    out.done = true;
    return true;
  }
  return bad("unknown command " + op);
}

// ---- recorder / replayer --------------------------------------------------------------------------------------------
bool InputRecorder::open(const std::filesystem::path& file, const std::string& room, int entrance) {
  out_.open(file, std::ios::trunc);
  if (!out_) return false;
  out_ << "OCREPLAY 1 " << room << ' ' << entrance << '\n';
  return true;
}

void InputRecorder::write(double dt, int ticks, const platform::Input& in) {
  if (!out_.is_open()) return;
  auto list = [&](const std::array<bool, platform::Input::kKeys>& flags) {
    std::string text;
    for (size_t i = 0; i < flags.size(); ++i)
      if (flags[i]) text += (text.empty() ? "" : ",") + std::to_string(i);
    return text.empty() ? std::string("-") : text;
  };
  auto mask = [&](const std::array<bool, platform::Input::kButtons>& flags) {
    u32 bits = 0;
    for (size_t i = 0; i < flags.size(); ++i)
      if (flags[i]) bits |= 1u << i;
    return bits;
  };
  std::string axes;
  for (size_t i = 0; i < in.pad_axis.size(); ++i) axes += (i ? "," : "") + std::to_string(static_cast<int>(std::lround(in.pad_axis[i] * 1000.0f)));
  out_ << static_cast<long long>(std::llround(dt * 1e6)) << ' ' << ticks << ' ' << list(in.key_down) << ' ' << list(in.key_pressed) << ' '
       << (in.pad_connected ? 1 : 0) << ' ' << std::hex << mask(in.pad_down) << ' ' << mask(in.pad_pressed) << std::dec << ' ' << axes << '\n';
}

bool InputReplayer::load(const std::filesystem::path& file, std::string* err) {
  std::ifstream in(file);
  std::string head;
  if (!in || !std::getline(in, head)) {
    if (err) *err = "cannot read " + file.string();
    return false;
  }
  std::istringstream hs(head);
  std::string magic;
  int ver = 0;
  if (!(hs >> magic >> ver >> room_ >> entrance_) || magic != "OCREPLAY" || ver != 1) {
    if (err) *err = "not an OCREPLAY 1 file";
    return false;
  }
  std::string line;
  while (std::getline(in, line))
    if (!line.empty()) lines_.push_back(line);
  return true;
}

bool InputReplayer::next(ReplayFrame& frame) {
  if (pos_ >= lines_.size()) return false;
  std::istringstream ss(lines_[pos_++]);
  long long us = 0;
  std::string down, pressed, axes;
  int connected = 0;
  u32 pdown = 0, ppressed = 0;
  ss >> us >> frame.ticks >> down >> pressed >> connected >> std::hex >> pdown >> ppressed >> std::dec >> axes;
  frame.dt = static_cast<double>(us) * 1e-6;
  frame.in = platform::Input{};
  auto fill = [](const std::string& text, std::array<bool, platform::Input::kKeys>& flags) {
    if (text == "-") return;
    std::istringstream ks(text);
    std::string token;
    while (std::getline(ks, token, ',')) {
      const int i = std::atoi(token.c_str());
      if (i >= 0 && i < platform::Input::kKeys) flags[static_cast<size_t>(i)] = true;
    }
  };
  fill(down, frame.in.key_down);
  fill(pressed, frame.in.key_pressed);
  frame.in.pad_connected = connected != 0;
  for (size_t i = 0; i < frame.in.pad_down.size(); ++i) {
    frame.in.pad_down[i] = (pdown >> i) & 1;
    frame.in.pad_pressed[i] = (ppressed >> i) & 1;
  }
  {
    std::istringstream as(axes);
    std::string token;
    size_t i = 0;
    while (std::getline(as, token, ',') && i < frame.in.pad_axis.size()) frame.in.pad_axis[i++] = static_cast<float>(std::atoi(token.c_str())) / 1000.0f;
  }
  return true;
}

}  // namespace oc::game
