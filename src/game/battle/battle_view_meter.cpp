// BattleView's HIT% pick meter: the column of bars left of the command box, one per strength pick recorded since the last menu re-entry,
// stacked upward from the bottom, red while the pick's hit is waiting or running and grey once it has ended, their left edge pulsing.
// The record, its trim and its clears; the saved target an interrupted visit leaves (the next top menu attacks it again by itself, or
// clears the record once a HIT% leave key has dropped it); the draw in PS1 coordinates, the same gouraud quads in every art mode.
#include "game/battle/battle_view.h"
#include "game/battle/battle_view_op.h"
#include "game/battle/battle_view_util.h"

#include <format>

namespace oc::game {

using namespace bv;

namespace {

constexpr float kRowScale = kCanvasH / 216.0f;
// The bars' left column, their right edge 8 columns on, and the bottom row of the lowest bar's right edge.
constexpr int kMeterX = 12, kMeterW = 8, kMeterBase = 196;
// A bar is 8 rows a stamina step (strength + 1), its top and bottom edges falling 8 rows over its width; 4 rows between two bars.
constexpr int kStepRows = 8, kGapRows = 4;
// The pulse runs from kPulseLow to kPulseHigh and back, kPulseStep a tick; the left edge's level is the pulse + 0x7F, the right edge 0x3F.
constexpr int kPulseLow = -0x20, kPulseHigh = 0x80, kPulseStep = 4, kPulseBias = 0x7F, kRightLevel = 0x3F;

}  // namespace

bool BattleView::hit_meter_shown() const { return battle::is_pc_slot(active_pc_) && (hit_box_shown() || meter_tail_); }

void BattleView::hit_meter_pick(int strength) {
  int steps = 0;
  for (int pick : meter_picks_) steps += pick + 1;
  if (steps > kMeterSteps) hit_meter_clear();
  meter_picks_.push_back(strength);
}

void BattleView::hit_meter_clear() {
  meter_picks_.clear();
  meter_done_ = 0;
  meter_tail_ = false;
}

void BattleView::hit_meter_reenter() {
  hit_meter_clear();
  saved_pc_ = -1;
}

// Another unit's action takes over while the PC stands at its target or runs up to it. A target no longer on the field leaves saved_ok_
// as it was.
void BattleView::save_interrupted_target() {
  saved_pc_ = active_pc_;
  saved_target_ = engaged_target_;
  if (engaged_target_ >= 0 && bunit(engaged_target_).present && bunit(engaged_target_).standing()) saved_ok_ = true;
}

// The saved PC's top menu: Attack and the saved target are confirmed at once, without the confirm sounds, and the PC runs up again.
bool BattleView::resume_saved_attack() {
  const int pc = active_pc_, target = saved_target_;
  if (target < 0 || !bunit(target).present || !bunit(target).standing() || untargetable(target)) {
    saved_pc_ = -1;
    return false;
  }
  open_menu_now();
  hit_budget_ = hit_budget(pc);
  pending_cmd_ = {};
  pending_cmd_.actor = pc;
  pending_cmd_.kind = battle::Command::Kind::Attack;
  pending_cmd_.target = target;
  chain_.clear();
  vis_[static_cast<size_t>(pc)].turn.on = false;
  face_toward(pc, target);
  tgt_mem_[pc] = target;
  begin_engage(pc, target);
  return true;
}

// An action aimed at the saved PC, a saved PC without stamina or a forced miss ends the saving.
void BattleView::saved_target_action_start() {
  if (saved_pc_ < 0 || act_.ev.empty()) return;
  const battle::ActionEvent& e0 = act_.ev.front();
  bool end = bunit(saved_pc_).stamina == 0 || e0.fx_eid >= 0;
  if (e0.kind == battle::ActionEvent::Kind::Element && e0.element > 0 && static_cast<size_t>(e0.element) < tables_->elements.size())
    end = end || tables_->elements[static_cast<size_t>(e0.element)].mode() == 50;
  for (const battle::ActionEvent& event : act_.ev) end = end || event.target == saved_pc_;
  if (end) saved_pc_ = -1;
}

// An enemy's kill script has ended: with no living enemy whose turn is due, the saving ends.
void BattleView::saved_target_kill_end(int unit) {
  if (unit < battle::kPcSlots) return;
  for (int i = battle::kPcSlots; i < battle::kUnits; ++i)
    if (i != unit && bunit(i).present && bunit(i).alive() && bunit(i).countdown == 0) return;
  saved_pc_ = -1;
  saved_ok_ = false;
}

void BattleView::hit_meter_action_end(int actor) {
  if (battle::is_pc_slot(actor)) ++meter_done_;
}

// The visit ends with picks still waiting: they leave the record, the ended hits stay.
void BattleView::hit_meter_drop_waiting() {
  if (meter_done_ >= 0 && static_cast<size_t>(meter_done_) < meter_picks_.size()) meter_picks_.resize(static_cast<size_t>(meter_done_));
}

// The pulse steps on every tick the meter is up, whether or not it has a bar; it keeps its place in between.
void BattleView::tick_hit_meter() {
  if (!hit_meter_shown()) return;
  if (meter_pulse_up_) {
    meter_pulse_ += kPulseStep;
    if (meter_pulse_ >= kPulseHigh) {
      meter_pulse_ = kPulseHigh;
      meter_pulse_up_ = false;
    }
  } else {
    meter_pulse_ -= kPulseStep;
    if (meter_pulse_ <= kPulseLow) meter_pulse_up_ = true;
  }
}

// Bar k stands on row kMeterBase - (the rows of the bars below it, each 8 per step plus the gap); its corners (x 12 and 20): top-left
// 8 x (steps + 1) rows above that row, top-right 8 x steps above, bottom-left 8 above, bottom-right on it.
void BattleView::build_hit_meter() {
  if (!hit_meter_shown() || meter_picks_.empty()) return;
  const size_t from = op_count();
  const u8 left = static_cast<u8>(meter_pulse_ + kPulseBias);
  int base = kMeterBase;
  for (size_t k = 0; k < meter_picks_.size(); ++k) {
    const int rows = kStepRows * (meter_picks_[k] + 1);
    const bool ended = static_cast<int>(k) < meter_done_;
    const u32 bright = ended ? render::pack_rgba(left, left, left) : render::pack_rgba(left, 0, 0);
    const u32 dark = ended ? render::pack_rgba(kRightLevel, kRightLevel, kRightLevel) : render::pack_rgba(kRightLevel, 0, 0);
    const float x0 = kMeterX * kPs1Px, x1 = (kMeterX + kMeterW) * kPs1Px;
    Op op;
    op.kind = Op::Shade;
    op.quad = {x0, static_cast<float>(base - rows - kStepRows) * kRowScale, x1, static_cast<float>(base - rows) * kRowScale,
               x0, static_cast<float>(base - kStepRows) * kRowScale, x1, static_cast<float>(base) * kRowScale};
    op.corners = {bright, dark, bright, dark};
    ops_.push_back(std::move(op));
    base -= rows + kGapRows;
  }
  set_group(from, -1, -21 * kPs1Px);
}

std::string BattleView::route_hit_meter() const {
  std::string picks;
  for (int pick : meter_picks_) picks += static_cast<char>('0' + pick);
  return std::format("{} {} {}", hit_meter_shown() ? 1 : 0, picks.empty() ? std::string("-") : picks, meter_done_);
}

}  // namespace oc::game
