#pragma once
// Wrapped text for a fixed box that scrolls by line: paragraphs of coloured spans are broken into lines at spaces, or next to Japanese
// characters, to fit a width, and a ScrollText keeps the first shown line of the box. Drawing stays with the screen (each screen has
// its own text call); this only lays out the lines and moves through them.
#include <functional>
#include <string>
#include <string_view>
#include <vector>

#include "core/types.h"
#include "platform/window.h"
#include "ui/menu/menu_common.h"

namespace oc::ui {

struct TextSpan {
  std::u32string text;
  // 0 = the box's own text colour.
  u32 colour = 0;
};
using TextLine = std::vector<TextSpan>;

// Breaks `paragraph` into lines no wider than `width` by `measure` (the width of a run of text); a word wider than a line gets a line of
// its own. An empty paragraph gives one empty line.
std::vector<TextLine> wrap_spans(const std::vector<TextSpan>& paragraph, float width, const std::function<float(std::u32string_view)>& measure);

// The scroll keys of a text box this update: the right stick up / down or the keyboard's ScrollUp / ScrollDown keys (platform/keymap.h)
// move a line, auto-repeated while held.
class ScrollKeys {
 public:
  void poll(const platform::Input& in);
  int step = 0;

 private:
  menudraw::DirectionRepeat<2> repeat_;
};

// A description's text rows as one paragraph: the rows (and the hard line breaks inside them, which the game's texts use to fit their
// original boxes) joined with a space, or with nothing after a hyphen ("high-" + "pressure") or next to Japanese text; empty rows dropped,
// '\r' ignored.
std::u32string join_rows(const std::vector<std::string>& rows);

// The scroll position of a box of `rows` lines. The position stays when the box shows another text (moving through a list keeps the
// part of the descriptions being read), clamped to the new text's lines.
class ScrollText {
 public:
  void show(std::vector<TextLine> lines, int rows);
  // Moves `step` lines, clamped at both ends.
  void move(int step);
  // The first line shown.
  int top() const;
  int rows() const { return rows_; }
  const std::vector<TextLine>& lines() const { return lines_; }
  bool more_above() const { return top() > 0; }
  bool more_below() const { return top() + rows_ < count_; }

 private:
  std::vector<TextLine> lines_;
  int top_ = 0, rows_ = 1, count_ = 0;
};

}  // namespace oc::ui
