#pragma once
// Pure rules of the battle HUD that BattleView applies: where a left / right press moves the target cursor, how the stamina bar of a
// party panel is filled, the enemy and party HP bars and the bars' change flash.
#include <algorithm>
#include <cmath>
#include <cstdlib>
#include <vector>

namespace oc::game::bhud {

// One unit of the target ring: its view-space x under the current camera (larger = further right on screen) and its home position on the
// battlefield floor.
struct RingUnit {
  int unit;
  float view_x;
  float home_x, home_z;
};

// The unit the cursor moves to from `current` for a press of `dir` (+1 right, -1 left); `ring` is in unit order. Up and down do not move it.
//  * NORMAL camera: the nearest unit strictly right (left) of the current one in view-space x; none there = the cursor stays (no wrap). On
//    equal distance the later unit wins.
//  * DYNAMIC camera: the ring ordered by the angle atan2(z, x) of the home positions, ascending (equal angles keep unit order); left steps
//    to the next unit, right to the previous one, both wrapping.
inline int target_step(const std::vector<RingUnit>& ring, int current, int dir, bool dynamic) {
  const auto at = std::find_if(ring.begin(), ring.end(), [&](const RingUnit& entry) { return entry.unit == current; });
  if (dir == 0 || at == ring.end()) return current;
  if (dynamic) {
    std::vector<RingUnit> order = ring;
    std::stable_sort(order.begin(), order.end(),
                     [](const RingUnit& lhs, const RingUnit& rhs) { return std::atan2(lhs.home_z, lhs.home_x) < std::atan2(rhs.home_z, rhs.home_x); });
    const int count = static_cast<int>(order.size());
    const int pos = static_cast<int>(std::find_if(order.begin(), order.end(), [&](const RingUnit& entry) { return entry.unit == current; }) - order.begin());
    return order[static_cast<size_t>(((pos - dir) % count + count) % count)].unit;
  }
  int pick = current;
  float best = 0;
  for (const RingUnit& entry : ring) {
    if (entry.unit == current) continue;
    const float delta = (entry.view_x - at->view_x) * static_cast<float>(dir);
    if (delta <= 0) continue;
    if (pick == current || delta <= best) pick = entry.unit, best = delta;
  }
  return pick;
}

// The stamina bar's fill: |stamina| (tenths) capped at 70, width |stamina| * 100 / 140 PS1 px of the 50 px track but never below 1 (an empty
// fill still lights the track's first column). Colour: red below 1.0, yellow to 3.9, cyan from 4.0; every negative value is red.
enum class BarColour { Red, Yellow, Cyan };
struct StaminaFill {
  int width;
  BarColour colour;
};
inline StaminaFill stamina_fill(int stamina) {
  const int magnitude = std::min(std::abs(stamina), 70);
  const BarColour colour = stamina < 0 || magnitude < 10 ? BarColour::Red : magnitude < 40 ? BarColour::Yellow : BarColour::Cyan;
  return {std::max(magnitude * 100 / 140, 1), colour};
}

// The enemy HP bars ([Cheats] EnemyHpBars): `mode` 0 off, 1 only for a kind already defeated, 2 always. Only an enemy of the player's own
// battle gets one; `defeated` is whether the collection holds its kind.
inline bool enemy_hp_shown(int mode, bool enemy, bool versus, bool defeated) { return enemy && !versus && (mode == 2 || (mode == 1 && defeated)); }

// The fill width, in pixels of a `width` px track, of an enemy HP bar: proportional, rounded up, never empty while the unit lives.
inline int enemy_hp_fill(int hp, int max_hp, int width) {
  if (hp <= 0 || max_hp <= 0) return 0;
  return std::clamp(static_cast<int>((static_cast<long long>(hp) * width + max_hp - 1) / max_hp), 1, width);
}

// The fill colour class of an HP bar (enemy and party): 0 green above half the maximum, 1 yellow above a quarter, 2 orange above an eighth,
// 3 red at an eighth or less (the last two thresholds are the party HP digits').
inline int hp_bar_tone(int hp, int max_hp) { return hp * 8 <= max_hp ? 3 : hp * 4 <= max_hp ? 2 : hp * 2 <= max_hp ? 1 : 0; }

// The change flash of a bar ([Game] BarChangeFlash), on the value the bar shows (HP, or a stamina fill width): a new value starts a change
// from the edge drawn at that moment. The moving edge holds for kFlashHold seconds, then eases out to the new value over kFlashMove.
inline constexpr float kFlashHold = 0.5f, kFlashMove = 0.25f;
struct BarFlash {
  float from = 0, to = 0, start = 0;
  bool primed = false;
  float edge(float now) const {
    const float progress = std::clamp((now - start - kFlashHold) / kFlashMove, 0.0f, 1.0f);
    return from + (to - from) * (1.0f - (1.0f - progress) * (1.0f - progress));
  }
  // The first value after a reset is taken as it is, without a change.
  void follow(float value, float now) {
    if (!primed) {
      from = to = value, start = now, primed = true;
      return;
    }
    if (value == to) return;
    from = edge(now);
    to = value;
    start = now;
  }
};

// One frame of a flashing bar, in pixels of its track: the fill in the bar's own colour, then [mark_from, mark_to) in the flash colour, red for
// a loss (`gain` false: the part lost, from the new fill to the moving edge) or green for a gain (the part gained, from the moving edge to
// the new fill). `fill` is the bar's settled fill; `edge_offset` is how far the moving edge is from it, in pixels (negative below it).
struct FlashSpan {
  float fill = 0, mark_from = 0, mark_to = 0;
  bool gain = false;
};
inline FlashSpan flash_span(float fill, float edge_offset, float track) {
  const float edge = std::clamp(fill + edge_offset, 0.0f, track);
  if (edge >= fill) return {fill, fill, edge, false};
  return {edge, edge, fill, true};
}

}  // namespace oc::game::bhud
