#include "ui/description_text.h"

#include "game/battle/status_plates.h"

namespace oc::ui {

namespace {

bool rolls_record_statuses(const data::ElemRec& record) {
  switch (record.mode()) {
    case 0: return true;
    case 1: return (record.rd16(0xE) & 1) == 0;
    case 2:
    case 7:
    case 14:
    case 15:
    case 32:
    case 33:
    case 40: return true;
    default: return false;
  }
}

// A percentage as each language writes it: a space before the sign in French and German, full-width digits and sign in Japanese (as the
// game's own text writes one), the sign right after the number elsewhere.
std::u32string percent(int value, import::Lang lang) {
  std::u32string digits = import::utf8_to_u32(std::to_string(value));
  switch (lang) {
    case import::Lang::Fr:
    case import::Lang::De: return digits + U" %";
    case import::Lang::Jp:
      for (char32_t& ch : digits) ch += U'０' - U'0';
      return digits + U"％";
    default: return digits + U"%";
  }
}

}  // namespace

std::u32string status_chance_line(const data::ElemRec& record, import::LangTables& tables, import::Lang lang) {
  if (record.status_pct() == 0 || !rolls_record_statuses(record)) return {};
  const import::TextTable* names = tables.table("cmnmes");
  std::u32string statuses;
  for (const game::bstat::Plate& plate : game::bstat::kPlates) {
    if (!(record.status_lo() & plate.bit)) continue;
    std::u32string name;
    if (const std::string* row = names ? names->get(std::string_view(plate.jp), lang) : nullptr; row && !row->empty())
      name = import::utf8_to_u32(*row);
    else
      name = lang == import::Lang::Jp ? import::utf8_to_u32(plate.jp) : std::u32string(plate.en);
    statuses += (statuses.empty() ? U"" : U" / ") + name;
  }
  if (statuses.empty()) return {};
  return percent(record.status_pct(), lang) + U" " + statuses;
}

std::u32string consum_icon_target(std::u32string target, std::u32string_view name) {
  if (name.empty() || (name[0] != U'α' && name[0] != U'γ') || target.empty() || target.back() != U')') return target;
  const size_t open = target.rfind(U'(');
  if (open == std::u32string::npos || open == 0) return target;
  target.resize(open);
  while (!target.empty() && target.back() == U' ') target.pop_back();
  target += U' ';
  target += name[0];
  return target;
}

}  // namespace oc::ui
