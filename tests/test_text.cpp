// Checks for the text importer: PS1 control-code tokenisation, markup parsing, spritefont header parsing on a synthetic
// blob, lang.dat lookup on tiny synthetic tables, the dialogue typewriter, the JP overlay string scan, and the text of a disc session
// read from a synthetic disc's files (executable string tables, a room's message block, a battle script, the battle and key item
// files) for the USA and the Japanese build.
#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <initializer_list>
#include <map>
#include <memory>
#include <optional>
#include <string>
#include <vector>

#include "data/char_name.h"
#include "import/ps1_text.h"
#include "import/spritefont.h"
#include "import/text.h"
#include "ui/dialogue_box.h"
#include "ui/typewriter.h"
#include "vfs/backend.h"
#include "vfs/disc_names.h"
#include "vfs/vfs.h"

using namespace oc;
using import::TokKind;

namespace {
int failures = 0;
#define CHECK(x)                                              \
  do {                                                        \
    if (!(x)) {                                               \
      std::printf("FAIL %s:%d %s\n", __FILE__, __LINE__, #x); \
      ++failures;                                             \
    }                                                         \
  } while (0)

std::string text_of(const import::Message& message) {
  std::string text;
  for (const auto& token : message.tokens)
    if (token.kind == TokKind::Text) text += import::u32_to_utf8(token.text);
  return text;
}

// PS1 control codes: the glyph table (0x28 = '0', 0x32 = 'A', F8 2E = katakana NA), then the stream
// 05 FF | "01" | NL | PAGE NL | WAIT | DELAY 20 | COLOR 5 | "A" | NAME 0 | NA | AUTOCLOSE 120 | NL tokenised in order;
// END stops parsing, an unknown FF byte is a placeholder glyph, a truncated argument stops cleanly; a message block of two
// records with the text area at 16.
void test_ps1_tokens() {
  import::JpGlyphs jp;
  CHECK(jp.known_codes() > 1500);
  CHECK(jp.to_unicode(0x28, 0) == U'0');
  CHECK(jp.to_unicode(0x32, 0) == U'A');
  CHECK(jp.to_unicode(0xF8, 0x2E) == 0x30CA);
  CHECK(import::JpGlyphs::bitmap_index(0x28, 0) == 8);
  CHECK(import::JpGlyphs::bitmap_index(0xF8, 0x2E) == 256 + 14);
  CHECK(import::JpGlyphs::advance(8) == 8 && import::JpGlyphs::advance(0x76 - 0x20) == 12);

  const u8 stream[] = {0x05, 0xFF, 0x28, 0x29, 0x01, 0x02, 0x01, 0x03, 0x04, 0x14, 0x0E, 0x05, 0x32,
                       0x08, 0x00, 0xF8, 0x2E, 0x06, 0x78, 0x01};
  import::Message message = import::parse_ps1(stream, jp);
  using Kind = TokKind;
  const Kind want[] = {Kind::Speed, Kind::Text, Kind::Newline, Kind::Page, Kind::Wait, Kind::Delay, Kind::Color, Kind::Text,
                       Kind::Name,  Kind::Text, Kind::AutoClose};
  CHECK(message.tokens.size() == sizeof want / sizeof want[0]);
  for (size_t i = 0; i < message.tokens.size() && i < sizeof want / sizeof want[0]; ++i) CHECK(message.tokens[i].kind == want[i]);
  CHECK(message.tokens[0].arg == 255);
  CHECK(import::u32_to_utf8(message.tokens[1].text) == "01");
  CHECK(message.tokens[5].arg == 20 && message.tokens[6].arg == 5);
  CHECK(message.tokens[10].arg == 120);
  CHECK(import::u32_to_utf8(message.tokens[9].text) == "\xE3\x83\x8A");
  CHECK(message.source.find("{wend(120)}") != std::string::npos && message.source.find("{bpage}") != std::string::npos);

  const u8 end_stream[] = {0x28, 0x00, 0x29, 0xFF, 0xFF};
  import::Message end_message = import::parse_ps1(end_stream, jp);
  CHECK(end_message.tokens.size() == 2 && end_message.tokens[1].kind == Kind::End && text_of(end_message) == "0");
  const u8 unknown_stream[] = {0xFF, 0xFF, 0x00};
  CHECK(text_of(import::parse_ps1(unknown_stream, jp)) == "\xEF\xBC\x83\xEF\xBC\x83");

  const u8 truncated_stream[] = {0x28, 0x04};
  CHECK(text_of(import::parse_ps1(truncated_stream, jp)) == "0");

  const u8 block[] = {16, 0, 3, 0, 1, 0, 36, 0,
                      19, 0, 1, 0, 1, 0, 12, 0,
                      0x28, 0x29, 0x00,
                      0x32, 0x00};
  auto blk = import::parse_dialogue_block(block);
  CHECK(blk && blk->records.size() == 2);
  if (blk && blk->records.size() == 2) {
    CHECK(blk->records[0].bytes.size() == 3 && blk->records[1].bytes.size() == 2);
    CHECK(blk->records[0].width_px == 36);
  }
}

// Markup: SERGE% is name id 0, {66} / {99} are curly quotes, an unknown tag stays as text, {key(up)} is button 0x10; the
// JP form with a literal backslash-n (as lang.dat stores it), {SERGE%1}, {PARTY2%}, GRAY and {playwork}; the diamond
// marker and doubled apostrophes are dropped; flatten() resolves names and {Cap} / {-y} case.
void test_markup() {
  import::Message message = import::parse_markup(
      "By the way, SERGE%...\nYou'll{bpage}\nNext{wait(20)}{speed(255)}{color(2)}x{66}y{99}{weird}{HIDE}{key(up)}{mend}",
      import::Lang::En);
  using Kind = TokKind;
  const Kind want[] = {Kind::Text,  Kind::Name, Kind::Text,     Kind::Newline, Kind::Text, Kind::Page, Kind::Text, Kind::Delay, Kind::Speed,
                       Kind::Color, Kind::Text, Kind::HideName, Kind::Button,  Kind::End};
  CHECK(message.tokens.size() == sizeof want / sizeof want[0]);
  for (size_t i = 0; i < message.tokens.size() && i < sizeof want / sizeof want[0]; ++i) CHECK(message.tokens[i].kind == want[i]);
  CHECK(message.tokens.size() > 13 && message.tokens[1].arg == 0);
  CHECK(message.tokens[7].arg == 20 && message.tokens[8].arg == 255 && message.tokens[9].arg == 2);
  CHECK(message.tokens[4].text == U"You'll");
  CHECK(import::u32_to_utf8(message.tokens[10].text) == "x\xE2\x80\x9Cy\xE2\x80\x9D{weird}");
  CHECK(message.tokens[12].arg == 0x10);

  import::Message jp_message = import::parse_markup("{SERGE%}\\n{SERGE%1}{PARTY2%}{color(GRAY)}{playwork(3)}", import::Lang::Jp);
  CHECK(jp_message.tokens.size() == 6);
  CHECK(jp_message.tokens[0].kind == TokKind::Name && jp_message.tokens[1].kind == TokKind::Newline);
  CHECK(jp_message.tokens[2].kind == TokKind::Name && jp_message.tokens[2].arg2 == 1);
  CHECK(jp_message.tokens[3].kind == TokKind::PartyName && jp_message.tokens[3].arg == 2);
  CHECK(jp_message.tokens[4].kind == TokKind::Color && jp_message.tokens[4].arg == 5);
  CHECK(jp_message.tokens[5].kind == TokKind::PlayWork && jp_message.tokens[5].arg == 3);
  CHECK(text_of(import::parse_markup("a\xE2\x97\x86" "b''c", import::Lang::En)) == "ab'c");

  import::TextContext ctx;
  ctx.speaker_name = [](int id) { return id == 0 ? std::u32string(U"Serge") : std::u32string(U"?"); };
  import::Message flat = import::flatten(import::parse_markup("{Cap}hello SERGE%{-y}!{mend}", import::Lang::En), ctx);
  CHECK(text_of(flat) == "Hello Serge!");
  CHECK(flat.tokens.back().kind == TokKind::End);
}

// The USA discs' rules: {-y} / {-i} cut the next name to six glyphs and append the letter (nothing after a final y), {CAP} lasts and
// reaches names, {CapL} acts only for Leah, Zoah speaks in capitals.
void test_usa_rules() {
  import::TextContext ctx;
  ctx.usa_rules = true;
  ctx.speaker_name = [](int id) {
    return std::u32string(id == 0 ? U"Serge" : id == 1 ? U"Kidkidkid" : id == 13 ? U"Razzly" : U"GUILE");
  };
  const auto flat = [&](const char* markup) { return text_of(import::flatten(import::parse_markup(markup, import::Lang::En), ctx)); };
  CHECK(flat("{-y}SERGE%, {-i}KID%, {-y}RAZZLY%, {-i}GUILE%. {CAP}hi SERGE% ok{mend}") == "Sergey, Kidkidi, Razzly, GUILEI. HI SERGE OK");
  CHECK(flat("{CapL}hi{mend}") == "hi");
  ctx.speaker = 35;
  CHECK(flat("{CapL}hi{mend}") == "Hi");
  ctx.speaker = 8;
  CHECK(flat("Hello SERGE% \xC3\xA4\xC3\xA9{mend}") == "HELLO SERGE \xC3\x84\xC3\xA9");
}

// RDE's own text: {-y} / {-i} always append a small letter to the next character name, uncut; {CAP} makes one glyph or a whole
// character name upper case, {Cap} one glyph past apostrophes and no name; a newline takes the case code. {HIDE} drops a party name
// as well. Party names and items take no case or suffix code, which waits for the next glyph or name. {RAZ%} is Razzly's first three
// glyphs, Skelly's "Mister S_%" the first of Serge's, {SERGE} his name, {♪♪} one beamed pair of notes. A {bpage} that ends the text
// ends the message. Face 8, or a {playwork(0)} naming character 8 at the start of a line of the first page, draws in capitals.
void test_rde_rules() {
  import::TextContext ctx;
  ctx.speaker_name = [](int id) {
    return std::u32string(id == 0 ? U"Serge" : id == 1 ? U"Kidkidkid" : id == 8 ? U"Zoah" : id == 13 ? U"Razzly" : U"GUILE");
  };
  ctx.party_name = [](int slot) { return std::u32string(slot == 1 ? U"leena" : U"Guile"); };
  ctx.script_item = [](int) { return std::u32string(U"ether"); };
  int played = 0;
  ctx.script_number = [&](int) { return played; };
  ctx.script_name = [&](int) { return std::u32string(played == 8 ? U"Zoah" : U"Kid"); };
  const auto flat = [&](const char* markup) { return text_of(import::flatten(import::parse_markup(markup, import::Lang::En), ctx)); };
  CHECK(flat("{-y}SERGE%, {-i}KID%, {-y}RAZZLY%, {-i}GUILE%. {CAP}hi SERGE% ok{mend}") == "Sergey, Kidkidkidi, Razzlyy, GUILEi. Hi Serge ok");
  CHECK(flat("Oh, hi {-i}SERGE%poo.{mend}") == "Oh, hi Sergeipoo.");
  CHECK(flat("YOU'RE {CAP}{SERGE%}!? {Cap}{KID%} {Cap}'s {CAP}\nx{mend}") == "YOU'RE SERGE!? Kidkidkid 'S x");
  CHECK(flat("{CapL}hi{mend}") == "hi");
  CHECK(flat("{HIDE}{PARTY1%}Vedendolo, {PARTY1%}.{mend}") == "Vedendolo, leena.");
  CHECK(flat("{Cap}{-y}{PARTY1%} {itemwork(0)}{num(0)} SERGE%{mend}") == "leena ether0 Sergey");
  CHECK(flat("{Cap}{PARTY1%}{itemwork(0)}x{mend}") == "leenaetherX");
  CHECK(flat("{RAZ%}-Flower, Mister S_%, Sir SERGE%, The-SERGE%{mend}") == "Raz-Flower, Mister S, Sir Serge, The-Serge");
  CHECK(flat("{SERGE}! Na {\xE2\x99\xAA\xE2\x99\xAA}{mend}") == "Serge! Na \xE2\x99\xAB");
  CHECK(flat("XSERGE%\xE4\xBA\x9Cs{mend}") == "XSerge\xE2\x80\x99s");
  CHECK(import::flatten(import::parse_markup("a{bpage}", import::Lang::En), ctx).tokens.back().kind == TokKind::End);
  CHECK(import::flatten(import::parse_markup("a{bpage}b", import::Lang::En), ctx).tokens[1].kind == TokKind::Page);
  played = 8;
  CHECK(flat("{playwork(0)}:\nhi \xC3\xA9{mend}") == "ZOAH:HI \xC3\x89");
  CHECK(flat("hi {playwork(0)}{mend}") == "hi Zoah");
  played = 0;
  ctx.face = 8;
  CHECK(flat("hi SERGE%{mend}") == "HI SERGE");
}

// A field line's speaker: the first leading tag that names one - a character's name tag other than Serge's, {PARTYn%} (the
// character in party slot n) or {playwork(0)} (the character in variable 0x1A) - else the script's speaker, 0 reading as 1. The
// speaker picks the Ex_ variant and the mesgen forms.
void test_line_speaker() {
  import::LangTables tables;
  tables.set_field_csv(import::Lang::En, "1\t0\t{PARTY1%}:\\nHi {SERGE}.{mend}\n1\t1\t{playwork(0)}:\\nHi {SERGE}.{mend}\n1\t2\t{SERGE%} {KID%}:\\nHi {SERGE}.{mend}\n1\t3\tHi {SERGE}.{mend}\n");
  std::string mesgen = "{SERGE}";
  for (int i = 0; i < 50; ++i) mesgen += ",S" + std::to_string(i);
  tables.set_mesgen(import::Lang::En, mesgen + "\n");
  import::SpeakerSource source;
  source.party_char = [](int slot) { return slot == 1 ? 12 : 0; };
  source.script_char = [] { return 23; };
  const auto said = [&](int msg, const import::SpeakerSource* from) { return tables.lookup_field(1, msg, import::Lang::En, 0, nullptr, from).value_or(""); };
  CHECK(said(0, &source) == "{PARTY1%}:\nHi S12.{mend}");
  CHECK(said(1, &source) == "{playwork(0)}:\nHi S23.{mend}");
  CHECK(said(2, &source) == "{SERGE%} {KID%}:\nHi S1.{mend}");
  CHECK(said(3, &source) == "Hi S1.{mend}");
  CHECK(said(0, nullptr) == "{PARTY1%}:\nHi S1.{mend}");
}
void put32(Bytes& out, u32 value) {
  for (int i = 0; i < 4; ++i) out.push_back(static_cast<u8>(value >> (8 * i)));
}
void putf(Bytes& out, float value) {
  u32 bits;
  std::memcpy(&bits, &value, 4);
  put32(out, bits);
}

// Spritefont header: three glyphs written unsorted (C, A, B) come out sorted, find / find_or_default, line spacing 111.5,
// a 4 x 2 B4G4R4A4 texture (stride 8) whose texel (0, 0) is A=F R=0 G=F B=F = 0xF0FF and (0, 1) is 0x1234; trailing
// bytes (as in the ch_100 files) are ignored; a bad magic, a truncated glyph table and truncated pixels are refused.
void test_spritefont() {
  Bytes font_bytes;
  const char magic[] = "DXTKfont";
  font_bytes.insert(font_bytes.end(), magic, magic + 8);
  put32(font_bytes, 3);
  auto glyph = [&](u32 ch, int left, int top, int right, int bottom, float x_offset, float y_offset, float x_advance) {
    put32(font_bytes, ch);
    put32(font_bytes, static_cast<u32>(left));
    put32(font_bytes, static_cast<u32>(top));
    put32(font_bytes, static_cast<u32>(right));
    put32(font_bytes, static_cast<u32>(bottom));
    putf(font_bytes, x_offset);
    putf(font_bytes, y_offset);
    putf(font_bytes, x_advance);
  };
  glyph('C', 2, 0, 4, 2, 1, 2, 3);
  glyph('A', 0, 0, 2, 2, 11, 13, -24);
  glyph('B', 2, 0, 3, 2, 0, 0, 1);
  putf(font_bytes, 111.5f);
  put32(font_bytes, 'B');
  put32(font_bytes, 4);
  put32(font_bytes, 2);
  put32(font_bytes, 115);
  put32(font_bytes, 8);
  put32(font_bytes, 2);
  const u16 texels[8] = {0xF0FF, 0, 0, 0, 0x1234, 0, 0, 0};
  for (u16 texel : texels) {
    font_bytes.push_back(static_cast<u8>(texel & 0xFF));
    font_bytes.push_back(static_cast<u8>(texel >> 8));
  }
  font_bytes.insert(font_bytes.end(), {1, 2, 3, 4, 5});

  std::string err;
  auto font = import::parse_spritefont(Bytes(font_bytes), &err);
  CHECK(font.has_value());
  if (font) {
    CHECK(font->glyphs.size() == 3 && font->glyphs[0].ch == 'A' && font->glyphs[2].ch == 'C');
    const import::SfGlyph* glyph_a = font->find('A');
    CHECK(glyph_a && glyph_a->width() == 2 && glyph_a->x_offset == 11.0f && glyph_a->x_advance == -24.0f);
    CHECK(font->find('Z') == nullptr);
    CHECK(font->find_or_default('Z') == font->find('B'));
    CHECK(font->line_spacing == 111.5f && font->tex_width == 4 && font->format == 115 && font->stride == 8);
    u8 rgba[4];
    CHECK(font->texel(0, 0, rgba) && rgba[0] == 0 && rgba[1] == 255 && rgba[2] == 255 && rgba[3] == 255);
    CHECK(font->texel(0, 1, rgba) && rgba[3] == 0x1 * 17 && rgba[0] == 0x2 * 17 && rgba[1] == 0x3 * 17 && rgba[2] == 0x4 * 17);
    CHECK(!font->texel(4, 0, rgba));
  }
  Bytes bad_magic = font_bytes;
  bad_magic[0] = 'X';
  CHECK(!import::parse_spritefont(std::move(bad_magic), &err).has_value());
  Bytes cut_glyphs(font_bytes.begin(), font_bytes.begin() + 40);
  CHECK(!import::parse_spritefont(std::move(cut_glyphs), &err).has_value());
  Bytes cut_pixels(font_bytes.begin(), font_bytes.end() - 5 - 4);
  CHECK(!import::parse_spritefont(std::move(cut_pixels), &err).has_value());
}

// lang.dat lookup: the wend patch replaces the timed close, the mesgen column is picked by the detected speaker, a smaller
// room after a larger one is not loaded, there is no cross-language fallback; the Ex_ variants (FR) take their speaker
// from the first tag of the first variant; the language-column table decodes UTF-16 and TSV quoting.
void test_lang() {
  import::LangTables tables;
  tables.set_field_csv(import::Lang::En,
                       "\xEF\xBB\xBF" "27\t15\tHello {SERGE%}\\nline{wend(5)}\n"
                       "27\t16\t{GUILE%}Hi {WHO}\n"
                       "40\t0\tlate\n"
                       "30\t0\tskipped: smaller room after a larger one\n"
                       "40\t1\tkept\n");
  tables.set_mesgen(import::Lang::En, "{SERGE%},SERGE%\n{WHO},a,b,c\n");
  tables.set_wend_csv("# patch\n27\t15\t{wend(120)}\n");
  auto hello = tables.lookup_field(27, 15, import::Lang::En);
  CHECK(hello && *hello == "Hello SERGE%\nline{wend(120)}");
  import::LookupInfo info;
  auto guile = tables.lookup_field(27, 16, import::Lang::En, 0, &info);
  CHECK(guile && *guile == "{GUILE%}Hi c" && info.speaker == 2);
  CHECK(tables.lookup_field(40, 0, import::Lang::En).has_value());
  CHECK(!tables.lookup_field(30, 0, import::Lang::En).has_value());
  CHECK(tables.lookup_field(40, 1, import::Lang::En).has_value());
  CHECK(!tables.lookup_field(99, 0, import::Lang::En).has_value());
  CHECK(!tables.lookup_field(27, 15, import::Lang::Jp).has_value());

  tables.set_field_csv(import::Lang::Fr, "22\t1\t{PARTY2%}base\n");
  tables.set_ex_csv(import::Lang::Fr, "22\t1\t{GUILE%}a\t{GUILE%}b\t{GUILE%}c\n");
  import::LookupInfo fr_info;
  auto fr = tables.lookup_field(22, 1, import::Lang::Fr, 0, &fr_info);
  CHECK(fr && *fr == "{GUILE%}b" && fr_info.variant && fr_info.speaker == 2);

  import::TextTable tab;
  tab.parse("# \tText\tJP\tEN\tFR\r\n0x000001\t\xCE\xB4\t\xCE\xB4\tBone\t\"Os \"\"x\"\"\"\r\n0x801F2760\ta\tb\tYes\tOui\\nX\r\n");
  CHECK(tab.rows() == 2);
  const std::string* bone = tab.get(u64{1}, import::Lang::En);
  CHECK(bone && *bone == "Bone");
  const std::string* oui = tab.get(u64{0x801F2760}, import::Lang::Fr);
  CHECK(oui && *oui == "Oui\nX");
  const std::string* quoted = tab.get(std::string_view("0x000001"), import::Lang::Fr);
  CHECK(quoted && *quoted == "Os \"x\"");
  CHECK(tab.get(u64{7}, import::Lang::En) == nullptr);
  const u8 utf16[] = {0xFF, 0xFE, 'a', 0, 0x42, 0x30};
  CHECK(import::decode_text_member(utf16) == "a\xE3\x81\x82");
}

// The typewriter: {wait} without parentheses is plain text ({bwait} is the confirm wait); pages, events and glyph
// positions of a two-page message; the reveal at 30 Hz with a 30-frame pause, the page / confirm / close states;
// instant speed with a timed close; a confirm while revealing fast-forwards to the next wait / page end; word wrap
// breaks at spaces; choice mode: a line opened by three spaces lays its indent out with the choice space widths (63,
// then 18, 18) and is never wrapped, so the option text starts at 99 while plain lines keep the font advance; {fset(n)}
// / {fwait(n)} write and poll the field event register, and neither time nor a confirm passes an unanswered {fwait}.
// The naming rule: only character 0 in Lynx's body reads as Lynx; battle and menus ignore global flag 16, field text honours it; the typed
// name wins over the language's name otherwise, and a kana record is unset outside JP.
void test_char_names() {
  using data::NameContext;
  CHECK(data::shows_lynx(0, 0x31, NameContext::Menu, false));
  CHECK(data::shows_lynx(0, 0x31, NameContext::Menu, true));
  CHECK(data::shows_lynx(0, 0x31, NameContext::Field, false));
  CHECK(!data::shows_lynx(0, 0x31, NameContext::Field, true));
  CHECK(!data::shows_lynx(0, 0, NameContext::Menu, false));
  CHECK(!data::shows_lynx(1, 0x31, NameContext::Menu, false));
  CHECK(!data::shows_lynx(1, 0x31, NameContext::Field, false));
  CHECK(!data::shows_lynx(43, 0x2F, NameContext::Menu, false));

  const auto var = [](int id) { return id == 0x172 ? 0x1131 : 0x05; };
  CHECK(data::character_body(0x31, var) == 0x31);
  CHECK(data::character_body(0x131, var) == 0x31);
  CHECK(data::character_body(0x3D, var) == 0x31);
  CHECK(data::character_body(0x3C, var) == 0x05);
  CHECK(data::character_body(0x3F, var) == 0x3F);

  import::LangTables tables;
  tables.set_table("sysmes",
                   "key\ten\tde\tjp\n"
                   "0x010000\tSerge\tSerge-de\t\xE3\x82\xBB\xE3\x83\xAB\xE3\x82\xB8\xE3\x83\xA5\n"
                   "0x010001\tKid\tKid-de\tKid-jp\n"
                   "0x010005\tViper\tViper-de\tViper-jp\n"
                   "0x010031\tLynx\tLynx-de\tLynx-jp\n");
  const std::map<int, std::u32string> custom{{0, U"Hero"}, {1, U"\u30AD\u30C3\u30C9"}};
  data::CharNames names{&custom, &tables, import::Lang::En};
  CHECK(data::character_name(0, 0x31, NameContext::Menu, false, names) == U"Lynx");
  CHECK(data::character_name(0, 0x31, NameContext::Menu, true, names) == U"Lynx");
  CHECK(data::character_name(0, 0x31, NameContext::Field, false, names) == U"Lynx");
  CHECK(data::character_name(0, 0x31, NameContext::Field, true, names) == U"Hero");
  CHECK(data::character_name(0, 0, NameContext::Menu, false, names) == U"Hero");
  CHECK(data::own_name(0, names) == U"Hero");
  CHECK(data::character_name(1, 0x31, NameContext::Menu, false, names) == U"Kid");
  names.lang = import::Lang::De;
  CHECK(data::character_name(0, 0x31, NameContext::Menu, false, names) == U"Lynx-de");
  CHECK(data::character_name(5, 5, NameContext::Menu, false, names) == U"Viper-de");
  names.custom = nullptr;
  CHECK(data::character_name(0, 0, NameContext::Menu, false, names) == U"Serge-de");
  names.custom = &custom;
  names.lang = import::Lang::Jp;
  CHECK(data::character_name(1, 1, NameContext::Menu, false, names) == U"\u30AD\u30C3\u30C9");
  CHECK(data::character_name(5, 5, NameContext::Menu, false, names) == U"Viper-jp\u5927\u4F50");
  CHECK(data::character_name(5, 5, NameContext::Field, false, names, false) == U"Viper-jp");

  CHECK(data::usable_name(U"Hero", import::Lang::En));
  CHECK(!data::usable_name(U"\u30BB\u30EB", import::Lang::En));
  CHECK(data::usable_name(U"\u30BB\u30EB", import::Lang::Jp));
  CHECK(!data::usable_name(U"\u3000 ", import::Lang::Jp));
  CHECK(!data::usable_name(U"a\uFFFD", import::Lang::Jp));

  names.lang = import::Lang::De;
  CHECK(data::is_default_name(0, U"Serge-de", names) && !data::is_default_name(0, U"Serge", names) && !data::is_default_name(0, U"Hero", names));

  tables.set_table("cmnmes", "key\ten\tfr\tde\tjp\nハッピーダン\tMojoy\tMojoie\tFrohjo\tハッピーダン\n");
  names.custom = &custom;
  CHECK(data::learned_tech_name(names) == U"Frohjo");
  names.lang = import::Lang::Fr;
  CHECK(data::learned_tech_name(names) == U"Mojoie");
  names.lang = import::Lang::Jp;
  CHECK(data::learned_tech_name(names) == U"ハッピーダン");
  const std::map<int, std::u32string> typed{{data::kMojo, U"Bob"}};
  names.custom = &typed;
  CHECK(data::learned_tech_name(names).empty());
  names.custom = nullptr;
  names.lang = import::Lang::En;
  CHECK(data::learned_tech_name(names) == U"Mojoy");

  const std::string glyph = "\xCE\xB2";
  data::set_razzly_prefix(U"Razzly", import::Lang::En);
  CHECK(data::tech_label(199, "Star") == glyph + "Raz-Star");
  CHECK(data::tech_label(201, "Flower") == glyph + "Raz-Flower");
  CHECK(data::tech_label(200, "{RAZ%}-Heart") == glyph + "Raz-Heart");
  CHECK(data::tech_label(199, glyph + "Raz-Star") == glyph + "Raz-Star");
  CHECK(data::tech_label(198, "Star") == "Star");
  data::set_razzly_prefix(U"ラズリー", import::Lang::Jp);
  CHECK(data::tech_label(199, "リンスター") == glyph + "ラズリンスター");
  CHECK(data::tech_label(200, "リンハート") == glyph + "ラズリンハート");
  data::set_razzly_prefix(U"Roselia", import::Lang::Fr);
  CHECK(data::tech_label(199, glyph + "Étoile de fée") == glyph + "Étoile de fée");
  data::set_razzly_prefix(U"Razzly", import::Lang::It);
  CHECK(data::tech_label(199, glyph + "Stella stellina") == glyph + "Stella stellina");
  data::set_razzly_prefix(U"Lazuli", import::Lang::Es);
  CHECK(data::tech_label(199, glyph + "Estrella feérica") == glyph + "Estrella feérica");
  data::set_razzly_prefix(U"Razzly", import::Lang::De);
  CHECK(data::tech_label(199, "Stern") == glyph + "Raz-Stern");
  data::set_razzly_prefix(U"", import::Lang::En);

  CHECK(data::line_speaker(0, true) == 0x31);
  CHECK(data::line_speaker(0, false) == 0);
  CHECK(data::line_speaker(7, true) == 7);
  tables.set_field_csv(import::Lang::En, "27\t1\t{SUFFIX}\n");
  std::string columns = "{SUFFIX}";
  for (int column = 0; column < 50; ++column) columns += "," + std::to_string(column);
  tables.set_mesgen(import::Lang::En, columns + "\n");
  CHECK(tables.lookup_field(27, 1, import::Lang::En, data::line_speaker(0, true)) == "49");

  // A key is replaced however often it occurs (a long Guile line carries 32 word-space keys).
  std::string spaced = "27\t2\t", expected;
  for (int word = 0; word < 40; ++word) {
    spaced += "w{-}";
    expected += "w ";
  }
  tables.set_field_csv(import::Lang::En, spaced + "\n");
  tables.set_mesgen(import::Lang::En, "{-}, \n");
  CHECK(tables.lookup_field(27, 2, import::Lang::En) == expected);
}

void test_menu_forms() {
  CHECK(data::menu_form(0, 0x31) == 0x31);
  CHECK(data::menu_form(0, 0x33) == 0);
  CHECK(data::menu_form(0, 0x32) == 0);
  CHECK(data::menu_form(0, 0x32, 0x32) == 0x32);
  CHECK(data::menu_form(0, 0) == 0);
  CHECK(data::menu_form(43, 0x2D) == 0x2D);
  CHECK(data::menu_form(1, 1) == 1);
  const auto read_var = [](int var) { return var == 0x172 ? 0x31 : 0; };
  CHECK(data::menu_form(0, data::character_body(0x3D, read_var)) == 0x31);
  CHECK(data::menu_form(0, data::character_body(0x3C, read_var)) == 0);
}

void test_word_wrap() {
  using namespace ui;
  LayoutMetrics lm;
  lm.advance = [](char32_t) { return 10.0f; };
  lm.line_height = 20;
  lm.wrap = true;
  const auto layout = [&](const char* markup, float limit) {
    lm.max_width = limit;
    return layout_pages(import::flatten(import::parse_markup(markup, import::Lang::En), {}), lm);
  };
  // The width is checked before each glyph: the last glyph of a page may overhang the limit.
  CHECK(layout("abcde fghij{mend}", 105)[0].lines == 1);
  const auto broken = layout("abcde fghijk{mend}", 105);
  CHECK(broken[0].lines == 2 && broken[0].glyphs.size() == 11 && broken[0].glyphs[5].ch == U'f' && broken[0].glyphs[5].x == 0);
  // A space that crosses the limit breaks before the word in front of it.
  CHECK(layout("ab cdefgh ij{mend}", 85)[0].lines == 2);
  // The limit is at least the widest word, and a word is never cut.
  CHECK(layout("a abcdefghij b{mend}", 45)[0].lines == 3);
  CHECK(layout("abcdefghij{mend}", 45)[0].lines == 1);
  // No limit, no wrap.
  CHECK(layout("abcde fghij klmno{mend}", 0)[0].lines == 1);
  // Events stay on their glyphs when a space leaves the page.
  const auto waiting = layout("abcd efgh{bwait}ij{mend}", 65);
  CHECK(waiting[0].lines == 2 && waiting[0].glyphs.size() == 10 && waiting[0].events.size() == 1 && waiting[0].events[0].at == 8);
  // The wrap counts the measured widths, not the pen advances.
  CHECK(wrap_glyph_width(64.0f, false) == 0.45f * 54.0f);
  CHECK(wrap_glyph_width(0.0f, false) == 18.0f);
  lm.glyph_width = [](char32_t, bool) { return 20.0f; };
  CHECK(layout("abcde fghij{mend}", 105)[0].lines == 2);
  CHECK(layout("abcde fghij{mend}", 105)[0].glyphs[5].x == 0);
  lm.glyph_width = nullptr;
  // A choice line is never wrapped.
  lm.choice_space_first = 63;
  lm.choice_space = 18;
  CHECK(layout("Q?\n   abcde fghij klmno pqrst{mend}", 105)[0].lines == 2);
}

// On a pen grid the pen advances by each glyph's layout width and drops the fraction of a grid step at every glyph, while the line's width
// sums the widths. "{key(0)} to jump." with the gn_70 widths (the button 36 before a space, the space 18, a letter 0.45 (measure - 10))
// sits at 0 36 54 70 94 112 124 146 180 204 and makes a 225-unit line.
void test_pen_grid() {
  using namespace ui;
  LayoutMetrics lm;
  lm.advance = [](char32_t) { return 10.0f; };
  lm.line_height = 20;
  lm.wrap = true;
  lm.button_advance_spaced = 36;
  lm.button_advance = 49.5f;
  lm.pen_grid = 2;
  const std::u32string word = U" to jump.";
  const float widths[] = {18.0f, 17.55f, 25.2f, 18.0f, 13.05f, 22.95f, 34.2f, 24.75f, 15.3f};
  lm.glyph_width = [&](char32_t ch, bool) {
    for (size_t i = 0; i < word.size(); ++i)
      if (word[i] == ch) return widths[i];
    return 0.0f;
  };
  const auto pages = layout_pages(import::flatten(import::parse_markup("{key(0)} to jump.{mend}", import::Lang::En), {}), lm);
  const float rde_x[] = {0, 36, 54, 70, 94, 112, 124, 146, 180, 204};
  CHECK(pages.size() == 1 && pages[0].glyphs.size() == 10);
  for (size_t i = 0; i < pages[0].glyphs.size() && i < 10; ++i) CHECK(pages[0].glyphs[i].x == rde_x[i]);
  CHECK(std::fabs(pages[0].width - 225.0f) < 0.01f);
  // Without a grid the pen sums the advances.
  lm.pen_grid = 0;
  lm.glyph_width = nullptr;
  const auto plain = layout_pages(import::flatten(import::parse_markup("ab{mend}", import::Lang::En), {}), lm);
  CHECK(plain[0].glyphs[1].x == 10.0f && plain[0].width == 20.0f);
  // JP: a Latin letter counts 0.45 of its measure, a half-width digit 28, any other glyph 49 (48 apart on the grid); names are not set
  // apart. RDE lays "コ1３枚" out at 952, 1000, 1028, 1076.
  CHECK(jp_glyph_width(U'P', 86.0f) == 0.45f * 86.0f);
  CHECK(jp_glyph_width(U'ジ', 0.0f) == 49.0f);
  CHECK(jp_glyph_width(U'3', 60.0f) == 28.0f);
  CHECK(jp_glyph_width(0xFF13, 60.0f) == 49.0f);
  lm.pen_grid = 2;
  lm.glyph_width = [](char32_t ch, bool) { return jp_glyph_width(ch, 0.0f); };
  const auto jp = layout_pages(import::flatten(import::parse_markup("コ1３枚{mend}", import::Lang::Jp), {}), lm);
  const float jp_x[] = {0, 48, 76, 124};
  CHECK(jp.size() == 1 && jp[0].glyphs.size() == 4);
  for (size_t i = 0; i < jp[0].glyphs.size() && i < 4; ++i) CHECK(jp[0].glyphs[i].x == jp_x[i]);
}

void test_wrap_limit() {
  using import::Lang;
  using ui::wrap_limit;
  const auto chars = [](const char* markup) { return ui::disc_line_chars(import::parse_markup(markup, Lang::Jp)); };
  CHECK(chars("ab{SERGE%}c\nabcd{mend}") == 9);
  CHECK(chars("abcd{bwait}ef\nabc{mend}") == 4);
  CHECK(chars("ab{bpage}abc{wait(10)}d{mend}") == 4);
  CHECK(ui::disc_line_chars({}) == 0);

  CHECK(wrap_limit(74, 34, Lang::De, 11) == 682.0f);
  CHECK(wrap_limit(74, 34, Lang::De, 15) == 925.0f);
  CHECK(wrap_limit(74, 34, Lang::De, 0) == 1000.0f);
  CHECK(wrap_limit(74, 34, Lang::Jp, 11) == 0.0f);
  // The messages shown as authored are per language.
  CHECK(wrap_limit(387, 6, Lang::En, 5) == 0.0f);
  CHECK(wrap_limit(387, 6, Lang::Fr, 5) == 310.0f);
  CHECK(wrap_limit(387, 8, Lang::Fr, 10) == 0.0f);
  CHECK(wrap_limit(414, 19, Lang::En, 26) == 0.0f);
  CHECK(wrap_limit(414, 19, Lang::De, 26) == 925.0f);
  CHECK(wrap_limit(1490, 1, Lang::En, 9) == 925.0f);
}

// Auto-advance: the reading pause grows with the glyphs read since the last confirm (spaces not counted), the slider scales it, and the
// typewriter counts the time it has waited for confirm; a wait of the script's own ({wend}) is not an input wait.
void test_auto_advance() {
  using namespace ui;
  CHECK(std::fabs(auto_advance_seconds(0, false, 1.0f) - 1.0f) < 1e-5f);
  CHECK(std::fabs(auto_advance_seconds(50, false, 1.0f) - 3.0f) < 1e-5f);
  CHECK(std::fabs(auto_advance_seconds(24, true, 1.0f) - 3.0f) < 1e-5f);
  CHECK(std::fabs(auto_advance_seconds(50, false, 0.5f) - 1.5f) < 1e-5f);
  LayoutMetrics lm;
  lm.advance = [](char32_t) { return 10.0f; };
  lm.line_height = 20;
  const auto flat = import::flatten(import::parse_markup("{speed(255)}ab cd{bwait}efg{bpage}hi{mend}", import::Lang::En), {});
  Typewriter tw;
  tw.start(layout_pages(flat, lm));
  tw.update(0.02f);
  CHECK(tw.state() == Typewriter::State::WaitConfirm && tw.read_glyphs() == 4 && tw.wait_seconds() < 0.02f);
  tw.update(0.5f);
  CHECK(std::fabs(tw.wait_seconds() - 0.5f) < 0.02f);
  tw.confirm();
  tw.update(0.02f);
  CHECK(tw.state() == Typewriter::State::WaitPage && tw.read_glyphs() == 3 && tw.wait_seconds() < 0.02f);
  tw.confirm();
  tw.update(0.02f);
  CHECK(tw.state() == Typewriter::State::WaitClose && tw.read_glyphs() == 2);
  const auto timed = import::flatten(import::parse_markup("{speed(255)}hello{wend(60)}{mend}", import::Lang::En), {});
  Typewriter closing;
  closing.start(layout_pages(timed, lm));
  closing.update(0.5f);
  CHECK(closing.state() == Typewriter::State::Closing && !closing.waiting_for_input() && closing.wait_seconds() == 0.0f);
}

void test_typewriter() {
  using namespace ui;
  import::Message message = import::parse_markup("ab{wait(30)}c{bpage}d{wait}{mend}", import::Lang::En);
  import::Message flat = import::flatten(message, {});
  CHECK(text_of(flat).find("{wait}") != std::string::npos);
  flat = import::flatten(import::parse_markup("ab{wait(30)}c{bpage}d{bwait}e{mend}", import::Lang::En), {});
  LayoutMetrics lm;
  lm.advance = [](char32_t) { return 10.0f; };
  lm.line_height = 20;
  auto pages = layout_pages(flat, lm);
  CHECK(pages.size() == 2);
  if (pages.size() != 2) return;
  CHECK(pages[0].glyphs.size() == 3 && !pages[0].ends_message && pages[0].width == 30.0f);
  CHECK(pages[1].glyphs.size() == 2 && pages[1].ends_message);
  CHECK(pages[0].events.size() == 1 && pages[0].events[0].at == 2 && pages[0].events[0].arg == 30);

  Typewriter tw;
  tw.start(pages);
  tw.update(0.1f);
  CHECK(tw.visible() == 2 && tw.state() == Typewriter::State::Revealing);
  tw.update(0.5f);
  CHECK(tw.visible() == 2);
  tw.update(0.7f);
  CHECK(tw.visible() == 3 && tw.state() == Typewriter::State::WaitPage);
  tw.confirm();
  CHECK(tw.page_index() == 1 && tw.visible() == 0);
  tw.update(0.1f);
  CHECK(tw.visible() == 1 && tw.state() == Typewriter::State::WaitConfirm);
  tw.confirm();
  tw.update(0.1f);
  CHECK(tw.state() == Typewriter::State::WaitClose && tw.visible() == 2);
  tw.confirm();
  CHECK(tw.closed());

  flat = import::flatten(import::parse_markup("{speed(255)}hello{wend(30)}{mend}", import::Lang::En), {});
  Typewriter instant;
  instant.start(layout_pages(flat, lm));
  instant.update(0.02f);
  CHECK(instant.visible() == 5 && instant.state() == Typewriter::State::Closing);
  instant.update(1.1f);
  CHECK(instant.closed());

  // A malformed auto-close ends the text: nothing after it is shown and its digits still time the close.
  for (const char* broken : {"{speed(255)}hello{wend(30})", "{speed(255)}hello{wend(30}Z\\nQ"}) {
    flat = import::flatten(import::parse_markup(broken, import::Lang::En), {});
    std::u32string shown;
    for (const auto& token : flat.tokens) {
      if (token.kind == import::TokKind::Text) shown += token.text;
      CHECK(token.kind != import::TokKind::Newline);
    }
    CHECK(shown == U"hello");
    Typewriter cut;
    cut.start(layout_pages(flat, lm));
    cut.update(0.02f);
    CHECK(cut.visible() == 5 && cut.state() == Typewriter::State::Closing);
    cut.update(1.1f);
    CHECK(cut.closed());
  }

  flat = import::flatten(import::parse_markup("{speed(8)}abcdef{wait(90)}g{mend}", import::Lang::En), {});
  Typewriter fast_forward;
  fast_forward.start(layout_pages(flat, lm));
  fast_forward.update(0.05f);
  fast_forward.confirm();
  fast_forward.update(0.05f);
  CHECK(fast_forward.visible() == 7 && fast_forward.state() == Typewriter::State::WaitClose);

  lm.wrap = true;
  lm.max_width = 45;
  auto wrapped = layout_pages(import::flatten(import::parse_markup("abc def ghi{mend}", import::Lang::En), {}), lm);
  CHECK(wrapped.size() == 1 && wrapped[0].lines == 3);

  lm.wrap = false;
  lm.choice_space_first = 63;
  lm.choice_space = 18;
  auto choice_pages = layout_pages(import::flatten(import::parse_markup("Q?\n   Ab\n   No{mend}", import::Lang::En), {}), lm);
  CHECK(choice_pages.size() == 1);
  if (choice_pages.size() == 1) {
    const auto& glyphs = choice_pages[0].glyphs;
    CHECK(glyphs.size() == 12);
    if (glyphs.size() == 12) {
      CHECK(glyphs[1].x == 10.0f);
      CHECK(glyphs[2].x == 0.0f && glyphs[3].x == 63.0f && glyphs[4].x == 81.0f);
      CHECK(glyphs[5].x == 99.0f && glyphs[5].ch == U'A');
      CHECK(glyphs[10].x == 99.0f && glyphs[10].ch == U'N');
    }
  }
  lm.choice_space_first = lm.choice_space = 0;

  lm.wrap = false;
  int event_register = 0;
  Typewriter event_tw;
  event_tw.event_get = [&] { return event_register; };
  event_tw.event_set = [&](int value) { event_register = value; };
  event_tw.start(layout_pages(import::flatten(import::parse_markup("{speed(255)}ab{fset(3)}{fwait(1)}c{mend}", import::Lang::En), {}), lm));
  event_tw.update(0.1f);
  CHECK(event_register == 3 && event_tw.visible() == 2 && event_tw.state() == Typewriter::State::Revealing);
  event_tw.confirm();
  event_tw.update(0.1f);
  CHECK(event_tw.visible() == 2);
  event_register = 1;
  event_tw.update(0.05f);
  CHECK(event_tw.visible() == 3 && event_tw.state() == Typewriter::State::WaitClose);

  // Fast mode's text pace: 2.25 glyphs per tick and the {wait(30)} (1 s) cut to 1/8 s; slow mode: a glyph every second tick.
  const TextPace fast{2.25f, 0.125f}, slow{0.5f, 2.0f};
  Typewriter paced;
  paced.start(pages);
  paced.update(1.5f / 60.0f, fast);
  CHECK(paced.visible() == 2 && paced.state() == Typewriter::State::Revealing);
  paced.update(0.1f, fast);
  CHECK(paced.visible() == 2);
  paced.update(0.1f, fast);
  CHECK(paced.visible() == 3 && paced.state() == Typewriter::State::WaitPage);
  Typewriter slowed;
  slowed.start(pages);
  slowed.update(1.5f / 60.0f, slow);
  CHECK(slowed.visible() == 0);
  slowed.update(1.0f / 60.0f, slow);
  CHECK(slowed.visible() == 1);
}

// Choice lines: the script's choice rows are guest (PS1) line numbers of the Japanese text, whose last page here has two
// question lines and the options at rows 2 and 3 (three U+3000 indent); the translated text lays its lines out
// differently (one question line), so row 2 maps to the first option and row 3 to the second; no marked line leaves the
// row unchanged and the result is never negative; the cursor rect exists for the option lines only.
void test_choice_lines() {
  using ui::DialogueBox;
  import::Message guest = import::parse_markup("a{bpage}\nQ1\nQ2\n　　　yes \n　　　no{mend}", import::Lang::Jp);
  const std::vector<int> guest_lines = DialogueBox::guest_choice_lines(guest);
  CHECK(guest_lines.size() == 2 && guest_lines[0] == -1 && guest_lines[1] == 2);
  import::Message en = import::parse_markup("Do you get my drift?\n   Understood\n   I don't understand{mend}", import::Lang::En);
  ui::LayoutMetrics lm;
  lm.advance = [](char32_t) { return 10.0f; };
  lm.line_height = 50;
  const auto pages = ui::layout_pages(import::flatten(en, {}), lm);
  CHECK(pages.size() == 1 && pages[0].lines == 3);
  const int first_line = DialogueBox::first_choice_line(pages[0], lm.line_height);
  CHECK(first_line == 1);
  CHECK(DialogueBox::map_choice_line(first_line, guest_lines[1], 2) == 1);
  CHECK(DialogueBox::map_choice_line(first_line, guest_lines[1], 3) == 2);
  CHECK(DialogueBox::map_choice_line(-1, guest_lines[1], 3) == 3);
  CHECK(DialogueBox::map_choice_line(0, 5, 2) == 0);
  for (int line = 1; line <= 2; ++line) {
    const auto cursor = DialogueBox::choice_cursor(pages[0], lm.line_height, line, false, 3);
    CHECK(cursor.valid && cursor.w > 0 && cursor.h > 0 && cursor.y >= static_cast<float>(line) * lm.line_height - 6.0f);
  }
  CHECK(!DialogueBox::choice_cursor(pages[0], lm.line_height, 3, false, 3).valid);
}

// Frame rows come from the text (rows = lines + 1) with no 3-line minimum: a one-line "!" is a wide 2-row window under
// 300 canvas units, each extra line adds one row of 61.75 units, and skin 8 sits its bottom corner lower.
void test_frame_rows() {
  using ui::DialogueBox;
  ui::LayoutMetrics lm;
  lm.advance = [](char32_t) { return 20.0f; };
  lm.line_height = 57.78f;
  auto frame_of = [&](const char* markup, int skin) {
    const auto pages = ui::layout_pages(import::flatten(import::parse_markup(markup, import::Lang::En), {}), lm);
    int lines = 1;
    float width = 0;
    for (const auto& page : pages) {
      lines = std::max(lines, page.lines);
      width = std::max(width, page.width);
    }
    return std::make_pair(lines, DialogueBox::frame_size(skin, width, lines));
  };
  const auto bang = frame_of("!{wend(60)}", 3);
  CHECK(bang.first == 1 && bang.second.rows == 2);
  CHECK(bang.second.w > bang.second.h);
  CHECK(bang.second.h < 300.0f);
  const auto three = frame_of("a\nb\nc{mend}", 3);
  CHECK(three.first == 3 && three.second.rows == 4);
  CHECK(std::fabs((three.second.h - bang.second.h) - 2 * 61.75f) < 0.01f);
  const auto skin8_one_line = frame_of("!{mend}", 8);
  CHECK(skin8_one_line.second.rows == 2 && skin8_one_line.second.h > bang.second.h);
  const auto skin8_two_lines = frame_of("a\nb{mend}", 8);
  CHECK(skin8_two_lines.second.rows == 3);
  // The right corner starts 36 past the widest line: the frame is W + 321.29 wide with skin 3.
  CHECK(std::fabs(DialogueBox::frame_size(3, 225.0f, 1).w - (225.0f + 321.29f)) < 0.01f);
  // A window over a box (the box = its fill): the window it draws is its own fixed point, and a box of n fill rows gets the frame of an
  // n - 1 line message (every skin); the bottom snaps to whole fill rows; a box too small takes the smallest window.
  for (int skin = 0; skin < 16; ++skin)
    for (int lines = 1; lines <= 6; ++lines) {
      const DialogueBox::FrameSize size = DialogueBox::frame_size(skin, 400.0f, lines);
      const DialogueBox::FrameBox box = DialogueBox::frame_box(skin, 100.0f, 50.0f, 700.0f, 50.0f + 61.75f * static_cast<float>(lines + 1));
      CHECK(box.rows == size.rows && std::fabs(box.outer_h - size.h) < 0.01f);
      CHECK(box.left == 100.0f && box.top == 50.0f && std::fabs(box.right - 700.0f) < 0.01f);
      const DialogueBox::FrameBox again = DialogueBox::frame_box(skin, box.left, box.top, box.right, box.bottom);
      CHECK(again.rows == box.rows && std::fabs(again.bottom - box.bottom) < 0.01f && std::fabs(again.outer_w - box.outer_w) < 0.01f);
    }
  const DialogueBox::FrameBox four = DialogueBox::frame_box(3, 0.0f, 0.0f, 600.0f, 4 * 61.75f);
  const DialogueBox::FrameBox taller = DialogueBox::frame_box(3, 0.0f, 0.0f, 600.0f, four.bottom + 20.0f);
  CHECK(four.rows == 4 && taller.rows == 4 && std::fabs(taller.bottom - four.bottom) < 0.01f);
  const DialogueBox::FrameBox next_row = DialogueBox::frame_box(3, 0.0f, 0.0f, 600.0f, four.bottom + 45.0f);
  CHECK(next_row.rows == 5 && std::fabs(next_row.bottom - (four.bottom + 61.75f)) < 0.01f);
  const DialogueBox::FrameBox tiny = DialogueBox::frame_box(3, 10.0f, 10.0f, 20.0f, 20.0f);
  CHECK(tiny.rows == 2 && tiny.right > 20.0f && tiny.outer_w > 300.0f);
}

// Number entry: {input(n)} survives flatten and marks the next n glyphs (the placeholder digits) as digits 0..n-1; the text after them
// stays ordinary.
void test_digit_entry() {
  ui::LayoutMetrics lm;
  lm.advance = [](char32_t) { return 10.0f; };
  lm.line_height = 50;
  const auto pages =
      ui::layout_pages(import::flatten(import::parse_markup("Price?\n{speed(255)}   {input(2)}00G{mend}", import::Lang::En), {}), lm);
  CHECK(pages.size() == 1);
  if (pages.size() != 1) return;
  const auto& glyphs = pages[0].glyphs;
  CHECK(glyphs.size() == 12);
  if (glyphs.size() != 12) return;
  CHECK(glyphs[8].digit == -1 && glyphs[9].digit == 0 && glyphs[10].digit == 1 && glyphs[11].digit == -1);
  CHECK(glyphs[9].ch == U'0' && glyphs[11].ch == U'G' && glyphs[10].x == 40.0f);
}

// Window opening, one update per 60 Hz tick after the open tick: no text time for the 15 ticks that complete the 16-tick grow, the
// text from the 16th; drawn from the 17th tick (alpha 1/3, 2/3, 1). Without the grow the text starts on the first tick.
void test_window_opening() {
  const float tick = 1.0f / 60.0f;
  ui::WindowOpening opening;
  opening.start(true);
  float text_time = 0;
  for (int k = 1; k <= 15; ++k) text_time += opening.update(tick);
  CHECK(text_time < 1e-3f && !opening.growing() && opening.alpha() == 0.0f);
  CHECK(std::fabs(opening.update(tick) - tick) < 1e-4f);
  CHECK(opening.alpha() < 1.0f / 255.0f);
  opening.update(tick);
  CHECK(std::fabs(opening.alpha() - 1.0f / 3.0f) < 0.01f);
  opening.update(tick);
  CHECK(std::fabs(opening.alpha() - 2.0f / 3.0f) < 0.01f);
  opening.update(tick);
  CHECK(opening.alpha() == 1.0f);

  ui::WindowOpening grow_in_steps;
  grow_in_steps.start(true);
  CHECK(grow_in_steps.growing());
  CHECK(grow_in_steps.update(14 * tick) == 0.0f && grow_in_steps.growing());
  CHECK(std::fabs(grow_in_steps.update(2 * tick) - tick) < 1e-4f);

  ui::WindowOpening full_at_once;
  full_at_once.start(false);
  CHECK(!full_at_once.growing() && std::fabs(full_at_once.update(tick) - tick) < 1e-6f);

  // A label window changing its text: opaque at once.
  ui::WindowOpening changed;
  changed.start(true);
  changed.finish();
  CHECK(!changed.growing() && changed.alpha() == 1.0f);
}

// The JP overlay string scan: a Shift-JIS string right behind a pointer table (no NUL between them) keeps its own address, and the
// strings around it decode as before: 個数 at +0, two pointers, 鍛冶屋 at +0x10, 所持数 at +0x18.
void test_overlay_strings() {
  const u8 image[] = {0x8C, 0xC2, 0x90, 0x94, 0x00, 0x00, 0x00, 0x00, 0xB8, 0x97, 0x1D, 0x80, 0xD4, 0x97, 0x1D, 0x80,
                      0x92, 0x62, 0x96, 0xE8, 0x89, 0xAE, 0x00, 0x00, 0x8F, 0x8A, 0x8E, 0x9D, 0x90, 0x94, 0x00, 0x00};
  const auto strings = import::overlay_sjis_strings(ByteSpan(image, sizeof image), 0x801D2800);
  auto at = [&](u32 address) {
    const auto found = strings.find(address);
    return found == strings.end() ? std::string("<none>") : found->second;
  };
  CHECK(at(0x801D2800) == "\xE5\x80\x8B\xE6\x95\xB0");
  CHECK(at(0x801D2810) == "\xE9\x8D\x9B\xE5\x86\xB6\xE5\xB1\x8B");
  CHECK(at(0x801D2818) == "\xE6\x89\x80\xE6\x8C\x81\xE6\x95\xB0");
}

// ---- The text of a disc session (no lang.dat): every lookup read from the PS1 files of a synthetic disc.

// The "cdrom" archive alone, its members held in memory.
class MemoryCdrom final : public vfs::Backend {
 public:
  explicit MemoryCdrom(std::map<std::string, Bytes> members) : members_(std::move(members)) {}
  bool has_archive(std::string_view archive) const override { return archive == "cdrom"; }
  bool contains(std::string_view archive, const std::string& member, int) const override {
    return archive == "cdrom" && members_.contains(member);
  }
  std::optional<Bytes> read(std::string_view archive, const std::string& member, int) const override {
    const auto found = archive == "cdrom" ? members_.find(member) : members_.end();
    return found == members_.end() ? std::nullopt : std::optional<Bytes>(found->second);
  }
  std::vector<std::string> list(std::string_view archive) const override {
    std::vector<std::string> names;
    if (archive == "cdrom")
      for (const auto& [name, bytes] : members_) names.push_back(name);
    return names;
  }

 private:
  std::map<std::string, Bytes> members_;
};

void set16(Bytes& out, size_t at, u32 value) {
  out[at] = static_cast<u8>(value);
  out[at + 1] = static_cast<u8>(value >> 8);
}
void set32(Bytes& out, size_t at, u32 value) {
  set16(out, at, value);
  set16(out, at + 2, value >> 16);
}

// ASCII letters, digits and spaces in the USA glyph codes.
Bytes usa_text(std::string_view text) {
  Bytes out;
  for (const char ch : text) {
    if (ch >= 'A' && ch <= 'Z') out.push_back(static_cast<u8>(0x32 + (ch - 'A')));
    else if (ch >= 'a' && ch <= 'z') out.push_back(static_cast<u8>(0x4C + (ch - 'a')));
    else if (ch >= '0' && ch <= '9') out.push_back(static_cast<u8>(0x28 + (ch - '0')));
    else out.push_back(0x20);
  }
  return out;
}

// A u16 offset table (the first offset is twice the entry count) of `strings`, each ended by 0x00, plus the entry that marks the end.
Bytes offset_table(const std::vector<Bytes>& strings) {
  Bytes out(2 * (strings.size() + 1), 0);
  for (size_t i = 0; i <= strings.size(); ++i) {
    set16(out, 2 * i, static_cast<u32>(out.size()));
    if (i == strings.size()) break;
    out.insert(out.end(), strings[i].begin(), strings[i].end());
    out.push_back(0);
  }
  out.push_back(0);
  return out;
}

// An executable whose string tables sit at `base`: `count` tables, those not in `tables` empty.
Bytes exe_with_strings(u32 base, u32 count, const std::map<u32, std::vector<Bytes>>& tables) {
  Bytes exe(base + 4 + 4 * count, 0);
  set32(exe, base, count);
  for (u32 table = 0; table < count; ++table) {
    set32(exe, base + 4 + 4 * table, static_cast<u32>(exe.size() - base));
    const auto found = tables.find(table);
    const Bytes body = offset_table(found == tables.end() ? std::vector<Bytes>{} : found->second);
    exe.insert(exe.end(), body.begin(), body.end());
  }
  return exe;
}

// A message block: the 8-byte record headers, then each record's bytes.
Bytes dialogue_block(const std::vector<Bytes>& records) {
  Bytes out(8 * records.size(), 0);
  for (size_t i = 0; i < records.size(); ++i) {
    set16(out, 8 * i, static_cast<u32>(out.size()));
    out.insert(out.end(), records[i].begin(), records[i].end());
  }
  return out;
}

// sszl coding of `data` as literals only.
Bytes lzss_literals(const Bytes& data) {
  Bytes out = {'s', 's', 'z', 'l', 0, 0, 0, 0, 0, 0, 0, 0};
  set32(out, 4, static_cast<u32>(data.size()));
  u32 bits = 0;
  int pending = 0;
  const auto put_bits = [&](u32 value, int count) {
    for (int i = count - 1; i >= 0; --i) {
      bits = bits << 1 | ((value >> i) & 1u);
      if (++pending == 8) {
        out.push_back(static_cast<u8>(bits));
        bits = 0;
        pending = 0;
      }
    }
  };
  for (const u8 byte : data) put_bits(0x100u | byte, 9);
  if (pending) out.push_back(static_cast<u8>(bits << (8 - pending)));
  return out;
}

// A room file: a cpt of nine entries whose entry 8 is the LZSS-coded message block.
Bytes room_file(const Bytes& block) {
  const Bytes coded = lzss_literals(block);
  constexpr u32 kEntries = 9;
  Bytes out(4 + 4 * kEntries, 0);
  set32(out, 0, kEntries);
  for (u32 i = 0; i < kEntries; ++i) set32(out, 4 + 4 * i, static_cast<u32>(out.size()));
  out.insert(out.end(), coded.begin(), coded.end());
  return out;
}

Bytes concat(std::initializer_list<Bytes> parts) {
  Bytes out;
  for (const Bytes& part : parts) out.insert(out.end(), part.begin(), part.end());
  return out;
}

// The USA build: names and items from the executable's tables, a room message with a line break, a grammar form by speaker, a battle
// event from the scene's script, the battle messages and the key item descriptions; the text is English whatever language is asked.
// The Japanese build is told apart by its table header; an executable of neither build gives no disc text.
void test_disc_text() {
  using import::Lang;
  const Bytes kNewlineCode = {0x01};
  const Bytes usa_exe = exe_with_strings(0x4803C, 55,
                                         {{0, {usa_text("Potion"), usa_text("Ether")}},
                                          {1, {usa_text("Serge"), usa_text("Kid")}},
                                          {7, {usa_text("pal"), usa_text("mate"), usa_text("sir")}}});
  const Bytes room =
      room_file(dialogue_block({concat({usa_text("Hi"), kNewlineCode, usa_text("there"), Bytes{0}}), concat({usa_text("Bye"), Bytes{0}})}));
  const std::string battle_member = vfs::disc_record_member(vfs::builtin_disc_records(1)[2679 + 3]);
  CHECK(battle_member.starts_with("battle/event/"));
  const Bytes event_block = dialogue_block({concat({usa_text("Wait"), Bytes{0}})});
  Bytes pac(16, 0);
  set32(pac, 8, 16);
  set32(pac, 12, static_cast<u32>(16 + event_block.size()));
  pac.insert(pac.end(), event_block.begin(), event_block.end());
  std::map<std::string, Bytes> members = {
      {"prog/slps_023.64", usa_exe},
      {"map/mapbin/alu_a01f.bin", room},
      {battle_member, pac},
      {"battle/data/btmes.dat", dialogue_block({concat({usa_text("  Stolen"), kNewlineCode, Bytes{0}})})},
      {"menu/keyitem.dat", offset_table({usa_text("Key"), usa_text("opens"), Bytes{}, usa_text("Map"), Bytes{}, Bytes{}})},
  };
  vfs::Vfs files;
  files.open(std::make_unique<MemoryCdrom>(members), ".");
  import::LangTables tables;
  tables.init(&files);
  CHECK(tables.from_disc());
  CHECK(tables.default_name(0, Lang::En) == U"Serge" && tables.default_name(1, Lang::Jp) == U"Kid");
  CHECK(tables.item_name(1, Lang::En) == U"Ether");
  const auto hello = tables.lookup_field(27, 0, Lang::En);
  CHECK(hello && hello->starts_with("Hi\nthere"));
  const auto bye = tables.lookup_field(27, 1, Lang::Fr);
  CHECK(bye && bye->starts_with("Bye"));
  CHECK(!tables.lookup_field(27, 2, Lang::En) && !tables.lookup_field(28, 0, Lang::En));
  const std::string* wait = tables.battle_event(3, 0, Lang::En);
  CHECK(wait && wait->starts_with("Wait"));
  CHECK(!tables.battle_event(4, 0, Lang::En));
  const std::string* stolen = tables.battle_message(0, Lang::En);
  CHECK(stolen && *stolen == "Stolen");
  const import::TextTable* keyitem = tables.table("keyitem");
  const std::string* key = keyitem ? keyitem->get(std::string_view("0"), Lang::En) : nullptr;
  const std::string* map = keyitem ? keyitem->get(std::string_view("3"), Lang::En) : nullptr;
  CHECK(key && *key == "Key\nopens" && map && *map == "Map");
  CHECK(!tables.table("cmnmes"));
  import::Ps1Text text;
  CHECK(text.open(files) && std::string(text.build().name) == "usa");
  if (text.open(files)) CHECK(text.resolve_grammar("x{gram(1)}y", 2) == "xsiry");

  // The Japanese build: digits and capitals share the USA codes' places in its glyph table.
  std::map<std::string, Bytes> jp_members = {{"prog/slps_023.64", exe_with_strings(0x508E0, 28, {{1, {Bytes{0x32, 0x28, 0x29}}}})}};
  vfs::Vfs jp_files;
  jp_files.open(std::make_unique<MemoryCdrom>(jp_members), ".");
  import::LangTables jp;
  jp.init(&jp_files);
  CHECK(jp.from_disc());
  CHECK(jp.default_name(0, Lang::Jp) == U"A01");
  import::Ps1Text jp_text;
  CHECK(jp_text.open(jp_files) && std::string(jp_text.build().name) == "jp");

  std::map<std::string, Bytes> other_members = {{"prog/slps_023.64", exe_with_strings(0x1000, 28, {})}};
  vfs::Vfs other_files;
  other_files.open(std::make_unique<MemoryCdrom>(other_members), ".");
  import::LangTables other;
  other.init(&other_files);
  CHECK(!other.from_disc());
}

// Dialogue debug-log page cleaning: strips speaker headers ("Name\n「", "Name:\n", "Name：\n") and unclosed opening "「",
// collapses line breaks and fullwidth/NBSP spaces to single ASCII spaces, keeps inline closed quotations and narrator lines,
// and resolves character speaker names back to speaker ids.
void test_dialogue_page_clean() {
  std::string speaker;
  const auto known = [](std::string_view) { return true; };
  CHECK(import::clean_dialogue_page("イレーネス\n「どうしたのです、\n　セルジュ、\n　ぼぉっとして？", &speaker) ==
        "どうしたのです、 セルジュ、 ぼぉっとして？");
  CHECK(speaker == "イレーネス");
  CHECK(import::clean_dialogue_page("　これからが本番です。\n　死にたくないなら、\n　気をぬくんじゃないですよ。", &speaker) ==
        "これからが本番です。 死にたくないなら、 気をぬくんじゃないですよ。");
  CHECK(speaker.empty());
  CHECK(import::clean_dialogue_page("かつてこのエルニドの島々は、\n偉大なる６匹の龍たちに\n統べられていたという……。", &speaker) ==
        "かつてこのエルニドの島々は、 偉大なる６匹の龍たちに 統べられていたという……。");
  CHECK(speaker.empty());
  CHECK(import::clean_dialogue_page("眠れる龍と人と運命との、\n最後の戦いがはじまる……。\nセルジュよ、その時おまえは\nどの側に立っておる？", &speaker) ==
        "眠れる龍と人と運命との、 最後の戦いがはじまる……。 セルジュよ、その時おまえは どの側に立っておる？");
  CHECK(speaker.empty());
  CHECK(import::clean_dialogue_page("Miki:\nWhat is it,\nSerge?\nYou look troubled.", &speaker, known) ==
        "What is it, Serge? You look troubled.");
  CHECK(speaker == "Miki");
  CHECK(import::clean_dialogue_page("Leena\xC2\xA0:\nQu'est-ce qui se passe, Serge\xC2\xA0?", &speaker, known) ==
        "Qu'est-ce qui se passe, Serge ?");
  CHECK(speaker == "Leena");
  CHECK(import::clean_dialogue_page("ラディウス\n「まずは「攻撃」を選んで敵をなぐるのが基本じゃ。", &speaker) ==
        "まずは「攻撃」を選んで敵をなぐるのが基本じゃ。");
  CHECK(speaker == "ラディウス");
  CHECK(import::clean_dialogue_page("\n「一発当たる毎に、次の攻撃の命中\n　率が、それぞれ高くなるはずじゃ。", &speaker) ==
        "一発当たる毎に、次の攻撃の命中 率が、それぞれ高くなるはずじゃ。");
  CHECK(speaker.empty());
  CHECK(import::clean_dialogue_page("「エントリナンバー１番、", &speaker) == "エントリナンバー１番、");
  CHECK(speaker.empty());
  CHECK(import::clean_dialogue_page("こいつ、\n「凍てついた炎」を", &speaker) == "こいつ、 「凍てついた炎」を");
  CHECK(speaker.empty());
  CHECK(import::clean_dialogue_page(" \n　\t ", &speaker).empty());

  // A colon line is a header only when its name is a speaker: item lines and narrative colons stay, and the JP "Name\n「" header strips without a lookup.
  CHECK(import::clean_dialogue_page("Serge findet:\nHeiltrank!", &speaker) == "Serge findet: Heiltrank!");
  CHECK(speaker.empty());
  CHECK(import::clean_dialogue_page("Oh, you mean my lesser half:\nmy husband.", &speaker) ==
        "Oh, you mean my lesser half: my husband.");
  CHECK(speaker.empty());
  CHECK(import::clean_dialogue_page("Miki:\nHi.", &speaker, [](std::string_view name) { return name == "Serge"; }) == "Miki: Hi.");
  CHECK(speaker.empty());
  CHECK(import::clean_dialogue_page("ジンジルクス\n「なんじら、", &speaker) == "なんじら、");
  CHECK(speaker == "ジンジルクス");

  // Exclamations, em-dashes, and unclosed guillemets are sentences rather than speaker headers; closed-quote speaker names still strip.
  CHECK(import::clean_dialogue_page("¡Lo siento! Sin stock de:\nPoción.", &speaker) == "¡Lo siento! Sin stock de: Poción.");
  CHECK(speaker.empty());
  CHECK(import::clean_dialogue_page("«Próximamente:\n¡Los Magical Dreamers!»", &speaker) == "«Próximamente: ¡Los Magical Dreamers!»");
  CHECK(speaker.empty());
  CHECK(import::clean_dialogue_page("—Serge se pregunta qué es mejor:\nAyudar.", &speaker) == "—Serge se pregunta qué es mejor: Ayudar.");
  CHECK(speaker.empty());
  CHECK(import::clean_dialogue_page("«\xC2\xA0Teddy\xC2\xA0» (Yutaka Sano)\xC2\xA0:\nSalut\xC2\xA0!", &speaker, known) == "Salut !");
  CHECK(speaker == "«\xC2\xA0Teddy\xC2\xA0» (Yutaka Sano)");

  import::LangTables tables;
  tables.set_table("sysmes", "#\tText\tJP\tEN\n0x010008\t\tゾア\tZoah\n0x010010\t\tラディウス\tRadius\n0x010021\t\tイレーネス\tIrenes\n");
  CHECK(tables.speaker_id_for_name("ラディウス", import::Lang::Jp) == 16);
  CHECK(tables.speaker_id_for_name("イレーネス", import::Lang::Jp) == 33);
  CHECK(tables.speaker_id_for_name("Radius", import::Lang::En) == 16);
  CHECK(tables.speaker_id_for_name("ZOAH", import::Lang::En) == 8);
  CHECK(tables.speaker_id_for_name("Solt", import::Lang::En) == -1);
  CHECK(tables.speaker_id_for_name("", import::Lang::En) == -1);

  // Per-page extraction from unflattened + flattened room messages.
  import::LangTables room_tables;
  room_tables.set_table("sysmes",
                        "#\tText\tJP\tEN\tDE\n"
                        "0x000001\t\tポーション\tPotion\tHeiltrank\n"
                        "0x010000\t\tセルジュ\tSerge\tSerge\n"
                        "0x01000A\t\tコルチャ\tKorcha\tKorcha\n"
                        "0x010011\t\tファルガ\tFargo\tFargo\n");
  import::SpeakerSource sp_src;
  sp_src.party_char = [](int slot) { return slot == 0 ? 0 : -1; };
  auto run_extract = [&](std::string_view markup, import::Lang lang, int show_speaker = 0) {
    import::Message raw = import::parse_markup(markup, lang);
    import::TextContext ctx = room_tables.make_context(lang);
    ctx.script_item = [&](int) { return room_tables.item_name(1, lang); };
    import::Message flat = import::flatten(raw, ctx);
    return import::extract_dialogue_pages(raw, flat, room_tables, lang, show_speaker, show_speaker, &sp_src);
  };
  {
    const auto pages = run_extract("{PARTY0%} findet:\\n{color(2)}{itemwork(0)}{color(0)}!{mend}", import::Lang::De);
    CHECK(pages.size() == 1 && pages[0].text == "Serge findet: Heiltrank!" && pages[0].speaker == -1);
  }
  {
    const auto pages = run_extract("{PARTY0%} found\\n{color(2)}{itemwork(0)}{color(0)}!{mend}", import::Lang::En);
    CHECK(pages.size() == 1 && pages[0].text == "Serge found Potion!" && pages[0].speaker == -1);
  }
  {
    const auto pages = run_extract("{KORCHA%}'s Ma:\\nOh my, who are you?{mend}", import::Lang::En);
    CHECK(pages.size() == 1 && pages[0].text == "Korcha's Ma: Oh my, who are you?" && pages[0].speaker == -1);
  }
  {
    const auto pages = run_extract("Sound of a gong{bpage}\\n{FARGO%}:\\nArr!{bpage}\\nWell, who cares?{mend}", import::Lang::En);
    CHECK(pages.size() == 3);
    CHECK(pages[0].text == "Sound of a gong" && pages[0].speaker == -1);
    CHECK(pages[1].text == "Arr!" && pages[1].speaker == 17);
    CHECK(pages[2].text == "Well, who cares?" && pages[2].speaker == 17);
  }
  {
    const auto pages = run_extract("Hello.{bpage}\\nOh, you mean my lesser half:\\nmy husband.{mend}", import::Lang::En);
    CHECK(pages.size() == 2 && pages[1].text == "Oh, you mean my lesser half: my husband.");
  }
  {
    const auto pages = run_extract("{KORCHA%}\\n（こんなこともあるだろうから{mend}", import::Lang::Jp);
    CHECK(pages.size() == 1 && pages[0].text == "（こんなこともあるだろうから" && pages[0].speaker == 10);
  }
}

}  // namespace

int main() {
  test_ps1_tokens();
  test_markup();
  test_usa_rules();
  test_rde_rules();
  test_line_speaker();
  test_spritefont();
  test_lang();
  test_char_names();
  test_typewriter();
  test_auto_advance();
  test_choice_lines();
  test_menu_forms();
  test_word_wrap();
  test_pen_grid();
  test_wrap_limit();
  test_frame_rows();
  test_digit_entry();
  test_window_opening();
  test_overlay_strings();
  test_disc_text();
  test_dialogue_page_clean();
  if (failures) {
    std::printf("%d failure(s)\n", failures);
    return 1;
  }
  std::printf("test_text: ok\n");
  return 0;
}
