#include "ui/scroll_text.h"

#include <SDL3/SDL_gamepad.h>

#include <algorithm>

#include "import/text.h"
#include "platform/keymap.h"

namespace oc::ui {

void ScrollKeys::poll(const platform::Input& in) {
  const float stick = in.pad_connected ? in.pad_axis[SDL_GAMEPAD_AXIS_RIGHTY] : 0.0f;
  const bool down[2] = {stick <= -0.5f || platform::action_down(in, platform::Action::ScrollUp),
                        stick >= 0.5f || platform::action_down(in, platform::Action::ScrollDown)};
  bool fire[2]{};
  repeat_.poll(down, fire);
  step = fire[0] ? -1 : fire[1] ? 1 : 0;
}

namespace {

// Kana, kanji and the full-width forms: Japanese has no spaces, so a line may break next to any of these.
bool cjk(char32_t ch) { return ch >= 0x3000 && ch <= 0xFFEF; }

// No line starts with closing punctuation, a percent sign, a small kana or the long vowel mark, none ends with an opening bracket, and a
// full-width number stays whole.
bool breaks_between(char32_t before, char32_t after) {
  constexpr std::u32string_view kNoStart = U"、。，．・：；？！％ー～…‥」』）】〉》ぁぃぅぇぉっゃゅょゎァィゥェォッャュョヮヵヶ";
  constexpr std::u32string_view kNoEnd = U"「『（【〈《";
  const auto digit = [](char32_t ch) { return ch >= U'０' && ch <= U'９'; };
  if (digit(before) && digit(after)) return false;
  return (cjk(before) || cjk(after)) && kNoStart.find(after) == std::u32string_view::npos && kNoEnd.find(before) == std::u32string_view::npos;
}

}  // namespace

std::vector<TextLine> wrap_spans(const std::vector<TextSpan>& paragraph, float width, const std::function<float(std::u32string_view)>& measure) {
  struct Word {
    std::u32string text;
    u32 colour = 0;
    bool space = false;
  };
  std::vector<Word> words;
  bool space = false;
  for (const TextSpan& span : paragraph) {
    std::u32string word;
    for (const char32_t ch : span.text) {
      if (ch != U' ') {
        // A percent sign stays with the number before it, across the space French and German write between them.
        if (ch == U'%' && word.empty() && space && !words.empty() && words.back().colour == span.colour) {
          word = std::move(words.back().text) + U" ";
          space = words.back().space;
          words.pop_back();
        }
        if (!word.empty() && breaks_between(word.back(), ch)) words.push_back({std::move(word), span.colour, space}), word.clear(), space = false;
        word += ch;
        continue;
      }
      if (!word.empty()) words.push_back({std::move(word), span.colour, space}), word.clear();
      space = true;
    }
    if (!word.empty()) words.push_back({std::move(word), span.colour, space}), space = false;
  }
  std::vector<TextLine> lines(1);
  std::u32string plain;
  for (const Word& word : words) {
    const bool gap = word.space && !plain.empty();
    if (!plain.empty() && measure(plain + (gap ? U" " : U"") + word.text) > width) {
      lines.emplace_back();
      plain.clear();
    }
    const std::u32string piece = (word.space && !plain.empty() ? U" " : U"") + word.text;
    TextLine& line = lines.back();
    if (!line.empty() && line.back().colour == word.colour) line.back().text += piece;
    else line.push_back({piece, word.colour});
    plain += piece;
  }
  return lines;
}

std::u32string join_rows(const std::vector<std::string>& rows) {
  std::u32string out;
  for (const std::string& row : rows) {
    for (size_t start = 0; start <= row.size();) {
      const size_t end = std::min(row.find('\n', start), row.size());
      std::u32string part = import::utf8_to_u32(row.substr(start, end - start));
      std::erase(part, U'\r');
      const size_t first = part.find_first_not_of(U' '), last = part.find_last_not_of(U' ');
      if (first != std::u32string::npos) {
        part = part.substr(first, last - first + 1);
        if (!out.empty() && out.back() != U'-' && !cjk(out.back()) && !cjk(part.front())) out += U' ';
        out += part;
      }
      start = end + 1;
    }
  }
  return out;
}

// top_ is the position the player scrolled to; a shorter text shows from min(top_, its last top) and leaves top_ as it is, so a long
// text after it opens where the player left off.
void ScrollText::show(std::vector<TextLine> lines, int rows) {
  lines_ = std::move(lines);
  count_ = static_cast<int>(lines_.size());
  rows_ = std::max(rows, 1);
}

int ScrollText::top() const { return std::clamp(top_, 0, std::max(0, count_ - rows_)); }

void ScrollText::move(int step) {
  if (step != 0) top_ = std::clamp(top() + step, 0, std::max(0, count_ - rows_));
}

}  // namespace oc::ui
