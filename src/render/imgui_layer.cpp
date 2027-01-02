#include "render/imgui_layer.h"

#include <SDL3/SDL.h>

#include <algorithm>
#include <cctype>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <initializer_list>
#include <iterator>
#include <string>
#include <system_error>

#if defined(_MSC_VER)
#pragma warning(push, 0)
#endif
#include <imgui.h>
#include <imgui_impl_sdl3.h>
#include <imgui_impl_sdlgpu3.h>
#if defined(_MSC_VER)
#pragma warning(pop)
#endif

#include "core/log.h"
#include "platform/paths.h"
#include "platform/window.h"
#include "render/imgui_nav.h"

namespace oc::render {

namespace {

// The UI font is rasterised once at this size and drawn at kFontPx * scale (FontGlobalScale), so it stays sharp when scaled down.
constexpr float kFontRaster = 32.0f;
constexpr float kFontPx = 17.0f;
// The chat font's raster size: smaller than the UI font's, since it carries a few thousand Japanese glyphs; drawn at the UI font's size.
constexpr float kChatRaster = 24.0f;
// Settings window size at scale 1 (the window is resizable by the user; this is the first-open size).
constexpr float kWindowW = 640.0f, kWindowH = 560.0f;
// Width of the label column of the label / control tables, at scale 1.
constexpr float kLabelW = 210.0f;

ImVec4 rgb(int r, int g, int b, float a = 1.0f) {
  return ImVec4(static_cast<float>(r) / 255.0f, static_cast<float>(g) / 255.0f, static_cast<float>(b) / 255.0f, a);
}

// Dark, low-contrast theme: near-black blue-grey panels, one muted teal accent.
void build_style(ImGuiStyle& style) {
  style = ImGuiStyle();
  ImGui::StyleColorsDark(&style);
  style.WindowPadding = ImVec2(16, 14);
  style.FramePadding = ImVec2(10, 5);
  style.ItemSpacing = ImVec2(10, 8);
  style.ItemInnerSpacing = ImVec2(8, 6);
  style.CellPadding = ImVec2(8, 5);
  style.IndentSpacing = 18;
  style.ScrollbarSize = 12;
  style.GrabMinSize = 10;
  style.WindowRounding = 6;
  style.ChildRounding = 4;
  style.FrameRounding = 4;
  style.PopupRounding = 4;
  style.ScrollbarRounding = 6;
  style.GrabRounding = 3;
  style.TabRounding = 4;
  style.WindowBorderSize = 1;
  style.FrameBorderSize = 0;
  style.TabBorderSize = 0;
  style.WindowTitleAlign = ImVec2(0.5f, 0.5f);
  style.SeparatorTextBorderSize = 1;
  style.SeparatorTextPadding = ImVec2(0, 4);

  const ImVec4 bg = rgb(20, 22, 27, 0.97f), panel = rgb(28, 31, 38), frame = rgb(38, 42, 51), frame_hi = rgb(48, 53, 64),
               frame_act = rgb(56, 62, 75), accent = rgb(86, 156, 160), accent_hi = rgb(104, 180, 184), text = rgb(218, 222, 230),
               dim = rgb(128, 134, 146), border = rgb(52, 57, 68);
  ImVec4* colors = style.Colors;
  colors[ImGuiCol_Text] = text;
  colors[ImGuiCol_TextDisabled] = dim;
  colors[ImGuiCol_WindowBg] = bg;
  colors[ImGuiCol_ChildBg] = ImVec4(0, 0, 0, 0);
  colors[ImGuiCol_PopupBg] = rgb(24, 27, 33, 0.98f);
  colors[ImGuiCol_Border] = border;
  colors[ImGuiCol_BorderShadow] = ImVec4(0, 0, 0, 0);
  colors[ImGuiCol_FrameBg] = frame;
  colors[ImGuiCol_FrameBgHovered] = frame_hi;
  colors[ImGuiCol_FrameBgActive] = frame_act;
  colors[ImGuiCol_TitleBg] = panel;
  colors[ImGuiCol_TitleBgActive] = panel;
  colors[ImGuiCol_TitleBgCollapsed] = panel;
  colors[ImGuiCol_MenuBarBg] = panel;
  colors[ImGuiCol_ScrollbarBg] = ImVec4(0, 0, 0, 0);
  colors[ImGuiCol_ScrollbarGrab] = frame_hi;
  colors[ImGuiCol_ScrollbarGrabHovered] = frame_act;
  colors[ImGuiCol_ScrollbarGrabActive] = accent;
  colors[ImGuiCol_CheckMark] = accent_hi;
  colors[ImGuiCol_SliderGrab] = accent;
  colors[ImGuiCol_SliderGrabActive] = accent_hi;
  colors[ImGuiCol_Button] = frame;
  colors[ImGuiCol_ButtonHovered] = frame_hi;
  colors[ImGuiCol_ButtonActive] = frame_act;
  colors[ImGuiCol_Header] = rgb(46, 66, 70);
  colors[ImGuiCol_HeaderHovered] = rgb(56, 82, 86);
  colors[ImGuiCol_HeaderActive] = rgb(64, 96, 100);
  colors[ImGuiCol_Separator] = border;
  colors[ImGuiCol_SeparatorHovered] = accent;
  colors[ImGuiCol_SeparatorActive] = accent_hi;
  colors[ImGuiCol_ResizeGrip] = ImVec4(0, 0, 0, 0);
  colors[ImGuiCol_ResizeGripHovered] = accent;
  colors[ImGuiCol_ResizeGripActive] = accent_hi;
  colors[ImGuiCol_Tab] = panel;
  colors[ImGuiCol_TabHovered] = frame_hi;
  colors[ImGuiCol_TabSelected] = frame;
  colors[ImGuiCol_TabSelectedOverline] = accent;
  colors[ImGuiCol_TabDimmed] = panel;
  colors[ImGuiCol_TabDimmedSelected] = frame;
  colors[ImGuiCol_TabDimmedSelectedOverline] = border;
  colors[ImGuiCol_TableHeaderBg] = panel;
  colors[ImGuiCol_TableBorderStrong] = border;
  colors[ImGuiCol_TableBorderLight] = rgb(40, 44, 53);
  colors[ImGuiCol_TableRowBg] = ImVec4(0, 0, 0, 0);
  colors[ImGuiCol_TableRowBgAlt] = rgb(255, 255, 255, 0.025f);
  colors[ImGuiCol_NavCursor] = accent;
  colors[ImGuiCol_ModalWindowDimBg] = rgb(0, 0, 0, 0.5f);
}

// A combo over a list of labels; returns true when the selection changed.
bool combo(const char* id, int& index, const std::vector<std::string>& items) {
  bool changed = false;
  const char* preview = index >= 0 && static_cast<size_t>(index) < items.size() ? items[static_cast<size_t>(index)].c_str() : "-";
  ImGui::SetNextItemWidth(-FLT_MIN);
  if (ImGui::BeginCombo(id, preview)) {
    for (size_t i = 0; i < items.size(); ++i) {
      const bool sel = static_cast<int>(i) == index;
      if (ImGui::Selectable(items[i].c_str(), sel)) {
        changed = static_cast<int>(i) != index;
        index = static_cast<int>(i);
      }
      if (sel) ImGui::SetItemDefaultFocus();
    }
    ImGui::EndCombo();
  }
  return changed;
}

std::string driver_label(const std::string& driver) {
  if (driver == "vulkan") return "Vulkan";
  if (driver == "direct3d12") return "Direct3D 12";
  if (driver == "metal") return "Metal";
  return driver;
}

// Art modes offered in the Graphics tab (label, mode). A new art mode is one line here.
struct ArtModeEntry {
  const char* label;
  platform::ArtMode mode;
};
constexpr ArtModeEntry kArtModes[] = {
    {"HD (Radical Dreamers Edition)", platform::ArtMode::Hd},
    {"Original (PS1 / SD)", platform::ArtMode::Original},
    {"Modded (HD + mods)", platform::ArtMode::Modded},
};

bool filter_row(const char* label, platform::TexFilter& filter,
                const char* help = "Sampling of 3D model textures: nearest keeps texels square, bilinear smooths them.") {
  ImGuiLayer::row(label, help);
  int selected = filter == platform::TexFilter::Bilinear ? 1 : 0;
  ImGui::PushID(label);
  bool changed = false;
  if (ImGui::RadioButton("Nearest", &selected, 0)) changed = true;
  ImGui::SameLine(0, 24);
  if (ImGui::RadioButton("Bilinear", &selected, 1)) changed = true;
  ImGui::PopID();
  if (changed) filter = selected == 1 ? platform::TexFilter::Bilinear : platform::TexFilter::Nearest;
  return changed;
}

// Two side-by-side columns when the tab body is wide enough, else the two stacked. Each column is a callable that draws sections.
// Side by side, Up / Down stay in a column (nav columns). kTwoColumnW is in pixels at UI scale 1 (ImGuiLayer::two_column_width).
constexpr float kTwoColumnW = 820.0f;
template <class L, class R>
void two_columns(L&& left, R&& right) {
  const ImGuiID group = ImGui::GetID("cols");
  if (ImGui::GetContentRegionAvail().x >= ImGuiLayer::two_column_width() &&
      ImGui::BeginTable("cols", 2, ImGuiTableFlags_SizingStretchSame | ImGuiTableFlags_NoSavedSettings)) {
    ImGui::TableNextRow();
    ImGui::TableNextColumn();
    ImGui::PushID("L");
    begin_nav_column(group, 0);
    left();
    end_nav_column();
    ImGui::PopID();
    ImGui::TableNextColumn();
    ImGui::PushID("R");
    begin_nav_column(group, 1);
    right();
    end_nav_column();
    ImGui::PopID();
    ImGui::EndTable();
  } else {
    left();
    right();
  }
}

}  // namespace

bool ImGuiLayer::init(GpuContext& ctx, SDL_Window* window) {
  active_driver_ = ctx.driver();
  ImGui::CreateContext();
  ImGuiIO& io = ImGui::GetIO();
  io.IniFilename = nullptr;
  io.ConfigFlags |= ImGuiConfigFlags_NavEnableKeyboard | ImGuiConfigFlags_NavEnableGamepad;

  // A readable UI font: Segoe UI from Windows when present (ImGui's built-in 13 px bitmap font otherwise).
  if (const char* windir = std::getenv("WINDIR")) {
    const std::filesystem::path font = std::filesystem::path(windir) / "Fonts" / "segoeui.ttf";
    std::error_code ec;
    // Latin with its extensions, punctuation (dashes, typographic quotes, bullets, ellipsis), currency, letter-like symbols and arrows:
    // text written by people (guides, mod names) uses them.
    static const ImWchar kUiRanges[] = {0x0020, 0x024F, 0x2000, 0x206F, 0x20A0, 0x20CF, 0x2100, 0x214F, 0x2190, 0x21FF, 0};
    if (std::filesystem::exists(font, ec))
      custom_font_ = io.Fonts->AddFontFromFileTTF(font.string().c_str(), kFontRaster, nullptr, kUiRanges) != nullptr;
    // The few symbols the UI shows as text (the Mods tab's cog, warning sign, drag grip, reset arrow and info sign), from Segoe UI Symbol as
    // the chat font does.
    const std::filesystem::path symbols = std::filesystem::path(windir) / "Fonts" / "seguisym.ttf";
    if (custom_font_ && std::filesystem::exists(symbols, ec)) {
      static const ImWchar kUiSymbols[] = {0x21BA, 0x21BA, 0x24D8, 0x24D8, 0x2699, 0x2699, 0x26A0, 0x26A0, 0x283F, 0x283F, 0};
      ImFontConfig merge;
      merge.MergeMode = true;
      io.Fonts->AddFontFromFileTTF(symbols.string().c_str(), kFontRaster, &merge, kUiSymbols);
    }
  }
  if (!custom_font_) io.Fonts->AddFontDefault();

  if (!ImGui_ImplSDL3_InitForSDLGPU(window)) {
    log::error("ImGui_ImplSDL3_InitForSDLGPU failed");
    return false;
  }

  ImGui_ImplSDLGPU3_InitInfo info{};
  info.Device = ctx.device();
  info.ColorTargetFormat = ctx.color_format();
  info.MSAASamples = SDL_GPU_SAMPLECOUNT_1;
  if (!ImGui_ImplSDLGPU3_Init(&info)) {
    log::error("ImGui_ImplSDLGPU3_Init failed");
    return false;
  }
  initialised_ = true;
  apply_style();
  return true;
}

void ImGuiLayer::shutdown() {
  if (!initialised_) return;
  ImGui_ImplSDLGPU3_Shutdown();
  ImGui_ImplSDL3_Shutdown();
  ImGui::DestroyContext();
  initialised_ = false;
}

void ImGuiLayer::event_hook(const SDL_Event& event, void* user) {
  if (static_cast<ImGuiLayer*>(user)->initialised_) ImGui_ImplSDL3_ProcessEvent(&event);
}

// Style and font size follow the window height (1.0 at 900 px and below, in 0.25 steps up to 2.5).
void ImGuiLayer::apply_style() {
  ImGuiIO& io = ImGui::GetIO();
  const float h = io.DisplaySize.y > 0 ? io.DisplaySize.y : 900.0f;
  const float scale = std::clamp(std::round(h / 900.0f * 4.0f) / 4.0f, 1.0f, 2.5f);
  if (scale == ui_scale_) return;
  ui_scale_ = scale;
  ImGuiStyle& style = ImGui::GetStyle();
  build_style(style);
  style.ScaleAllSizes(scale);
  io.FontGlobalScale = custom_font_ ? kFontPx * scale / kFontRaster : scale;
}

void ImGuiLayer::set_pointer_hidden(bool hidden) {
  ImGuiIO& io = ImGui::GetIO();
  if (hidden) {
    io.ConfigFlags |= ImGuiConfigFlags_NoMouseCursorChange;
    SDL_HideCursor();
  } else {
    io.ConfigFlags &= ~ImGuiConfigFlags_NoMouseCursorChange;
  }
}

// Adds the chat font to the atlas, rebuilds it and drops the GPU texture. A missing font file leaves that part out.
void ImGuiLayer::build_chat_font() {
  chat_font_built_ = true;
  const char* windir = std::getenv("WINDIR");
  if (!windir) return;
  const std::filesystem::path folder = std::filesystem::path(windir) / "Fonts";
  auto first_present = [&](std::initializer_list<const char*> names) {
    std::error_code ec;
    for (const char* name : names)
      if (std::filesystem::exists(folder / name, ec)) return (folder / name).string();
    return std::string();
  };
  const std::string base = first_present({"segoeui.ttf"});
  if (base.empty()) return;
  static const ImWchar kBaseRanges[] = {0x0020, 0x024F, 0x0370, 0x03FF, 0x0400, 0x052F, 0x1E00, 0x1EFF, 0x2000, 0x206F, 0x20A0, 0x20CF, 0x2100, 0x214F, 0};
  static const ImWchar kSymbolRanges[] = {0x2190, 0x21FF, 0x2300, 0x23FF, 0x2460, 0x27BF, 0};
  ImGuiIO& io = ImGui::GetIO();
  ImFont* font = io.Fonts->AddFontFromFileTTF(base.c_str(), kChatRaster, nullptr, kBaseRanges);
  if (!font) return;
  ImFontConfig merge;
  merge.MergeMode = true;
  merge.OversampleH = 1;
  const std::string japanese = first_present({"meiryo.ttc", "YuGothM.ttc", "msgothic.ttc"});
  if (!japanese.empty()) io.Fonts->AddFontFromFileTTF(japanese.c_str(), kChatRaster, &merge, io.Fonts->GetGlyphRangesJapanese());
  const std::string symbols = first_present({"seguisym.ttf"});
  if (!symbols.empty()) io.Fonts->AddFontFromFileTTF(symbols.c_str(), kChatRaster, &merge, kSymbolRanges);
  if (!io.Fonts->Build()) {
    log::warn("imgui: the chat font could not be built");
    return;
  }
  font->Scale = kFontRaster / kChatRaster;
  // The backend's new frame uploads the rebuilt atlas when it has no texture.
  ImGui_ImplSDLGPU3_DestroyFontsTexture();
  chat_font_ = font;
  log::info("imgui: chat font built ({} x {} atlas)", io.Fonts->TexWidth, io.Fonts->TexHeight);
}

ImFont* ImGuiLayer::chat_font() const { return chat_font_ ? chat_font_ : ImGui::GetIO().Fonts->Fonts[0]; }

void ImGuiLayer::build_mono_font() {
  mono_font_built_ = true;
  const char* windir = std::getenv("WINDIR");
  if (!windir) return;
  const std::filesystem::path file = std::filesystem::path(windir) / "Fonts" / "consola.ttf";
  std::error_code ec;
  if (!std::filesystem::exists(file, ec)) return;
  static const ImWchar kMonoRanges[] = {0x0020, 0x024F, 0x2000, 0x206F, 0x2190, 0x21FF, 0x2500, 0x25FF, 0x2600, 0x266F, 0};
  ImGuiIO& io = ImGui::GetIO();
  ImFontConfig config;
  config.OversampleH = 1;
  ImFont* font = io.Fonts->AddFontFromFileTTF(file.string().c_str(), kChatRaster, &config, kMonoRanges);
  if (!font || !io.Fonts->Build()) {
    log::warn("imgui: the guide font could not be built");
    return;
  }
  font->Scale = kFontRaster / kChatRaster;
  ImGui_ImplSDLGPU3_DestroyFontsTexture();
  mono_font_ = font;
}

bool ImGuiLayer::text_input() { return ImGui::GetCurrentContext() && ImGui::GetIO().WantTextInput; }

ImFont* ImGuiLayer::mono_font() const { return mono_font_ ? mono_font_ : ImGui::GetIO().Fonts->Fonts[0]; }

void ImGuiLayer::new_frame() {
  if (chat_font_wanted_ && !chat_font_built_ && initialised_) build_chat_font();
  if (mono_font_wanted_ && !mono_font_built_ && initialised_) build_mono_font();
  ImGui_ImplSDLGPU3_NewFrame();
  ImGui_ImplSDL3_NewFrame();
  apply_style();
  ImGui::NewFrame();
}

void ImGuiLayer::add_tab(std::string name, std::function<void()> draw, int order, std::function<bool()> highlight) {
  for (SettingsTab& tab : tabs_) {
    if (tab.name == name) {
      tab.draw = std::move(draw);
      tab.order = order;
      tab.highlight = std::move(highlight);
      return;
    }
  }
  tabs_.push_back({std::move(name), std::move(draw), order, std::move(highlight)});
}

void ImGuiLayer::open(std::string_view tab) {
  options_open = true;
  if (!tab.empty()) select_tab_ = std::string(tab);
}

void ImGuiLayer::toggle(std::string_view tab) {
  if (options_open && (tab.empty() || current_tab_ == tab)) {
    options_open = false;
    return;
  }
  open(tab);
}

void ImGuiLayer::section(const char* title) {
  ImGui::Dummy(ImVec2(0, ImGui::GetStyle().ItemSpacing.y * 0.5f));
  ImGui::PushStyleColor(ImGuiCol_Text, ImGui::GetStyle().Colors[ImGuiCol_SliderGrabActive]);
  ImGui::SeparatorText(title);
  ImGui::PopStyleColor();
}

float ImGuiLayer::two_column_width() { return kTwoColumnW * ImGui::GetStyle().FramePadding.y / 5.0f; }

namespace {
// The pane tables being drawn, innermost last: the group id of their nav columns and whether a pane's nav column is open.
struct PaneTable {
  ImGuiID group = 0;
  bool column_open = false;
};
std::vector<PaneTable> pane_tables;
}  // namespace

bool ImGuiLayer::begin_panes(const char* id) {
  const float scale = ImGui::GetStyle().FramePadding.y / 5.0f;
  // Narrow: the panes stack into one column.
  const int cols = ImGui::GetContentRegionAvail().x >= 560.0f * scale ? 2 : 1;
  const ImGuiID group = ImGui::GetID(id);
  if (!ImGui::BeginTable(id, cols, ImGuiTableFlags_SizingStretchSame | ImGuiTableFlags_NoSavedSettings)) return false;
  pane_tables.push_back({group, false});
  return true;
}

void ImGuiLayer::next_pane() {
  PaneTable& table = pane_tables.back();
  if (table.column_open) end_nav_column();
  ImGui::TableNextColumn();
  table.column_open = ImGui::TableGetColumnCount() > 1;
  if (table.column_open) begin_nav_column(table.group, ImGui::TableGetColumnIndex());
}

void ImGuiLayer::end_panes() {
  if (pane_tables.back().column_open) end_nav_column();
  pane_tables.pop_back();
  ImGui::EndTable();
}

bool ImGuiLayer::begin_rows(const char* id) {
  if (!ImGui::BeginTable(id, 2, ImGuiTableFlags_SizingFixedFit | ImGuiTableFlags_NoSavedSettings)) return false;
  // The style scale (FramePadding.y is 5 at scale 1).
  const float scale = ImGui::GetStyle().FramePadding.y / 5.0f;
  ImGui::TableSetupColumn("label", ImGuiTableColumnFlags_WidthFixed, kLabelW * scale);
  ImGui::TableSetupColumn("control", ImGuiTableColumnFlags_WidthStretch);
  return true;
}

void ImGuiLayer::end_rows() { ImGui::EndTable(); }

void ImGuiLayer::row(const char* label, const char* help) {
  ImGui::TableNextRow();
  ImGui::TableNextColumn();
  ImGui::AlignTextToFramePadding();
  ImGui::TextUnformatted(label);
  if (help && ImGui::IsItemHovered(ImGuiHoveredFlags_DelayShort)) tooltip(help);
  ImGui::TableNextColumn();
}

void ImGuiLayer::tooltip(const char* text) {
  if (!text || !*text || !ImGui::BeginTooltip()) return;
  // Wrap long descriptions instead of one line across the screen.
  ImGui::PushTextWrapPos(ImGui::GetFontSize() * 36.0f);
  ImGui::TextUnformatted(text);
  ImGui::PopTextWrapPos();
  ImGui::EndTooltip();
}

OptionsChange ImGuiLayer::general_tab(platform::Config& cfg) {
  OptionsChange change;
  auto sec_game = [&] {
  section("Game");
  if (begin_rows("game")) {
    row("Language", "Dialogue and menu text language. Playing from the PS1 discs: the discs' own language.");
    static const char* const kLangs[] = {"en", "fr", "it", "de", "es", "jp"};
    static const std::vector<std::string> kLangNames = {"English", "Francais", "Italiano", "Deutsch", "Espanol", "Japanese"};
    int li = 0;
    for (int i = 0; i < 6; ++i)
      if (cfg.language == kLangs[i]) li = i;
    ImGui::BeginDisabled(platform::disc_mode());
    if (combo("##lang", li, kLangNames)) {
      cfg.language = kLangs[li];
      change.language = true;
    }
    ImGui::EndDisabled();
    row("Auto-save", "RDE's auto-save (card 1, slot 0) on every location change.");
    if (ImGui::Checkbox("##autosave", &cfg.auto_save)) change.other = true;
    row("Steam Connection", "Connects to Steam as the Radical Dreamers Edition, so Steam shows you playing it and its achievements unlock. Needs Steam running. "
                 "Turning it off stops achievements at once; Steam keeps showing you playing until OpenCross closes.");
    if (ImGui::Checkbox("##steam", &cfg.steam)) change.other = true;
    row("Session", "Restart goes back to the start of the game without closing OpenCross. Quit closes OpenCross. Either way, progress since your "
                   "last save is lost.");
    if (ImGui::Button("Restart##session")) change.restart_game = true;
    ImGui::SameLine();
    if (ImGui::Button("Quit##session")) change.quit = true;
    end_rows();
  }

  };
  auto sec_audio = [&] {
  section("Audio");
  if (begin_rows("audio")) {
    auto volume = [&](const char* label, float& value, const char* help) {
      row(label, help);
      ImGui::PushID(label);
      ImGui::SetNextItemWidth(-FLT_MIN);
      int pct = static_cast<int>(std::lround(value * 100.0f));
      if (ImGui::SliderInt("##v", &pct, 0, 100, "%d%%")) {
        value = static_cast<float>(pct) / 100.0f;
        change.audio = true;
      }
      ImGui::PopID();
    };
    volume("Master volume", cfg.master, "Overall loudness of everything: music, sound effects and voices.");
    volume("Music volume", cfg.music, "Loudness of the music only.");
    volume("Sound effects volume", cfg.sfx, "Loudness of the sound effects only (footsteps, menus, battle).");
    row("Voices", "Plays the voice lines of the voice packs in your mods folders (CrossFix layout: mods/<pack>/voices/<scene>/<dialog>-<page>-<name>.mp3). "
                  "Battle lines: voices/battle/<battle>/<msg>-<page>-<unit>.mp3.");
    if (ImGui::Checkbox("##voices", &cfg.voices)) change.audio = true;
    row("Voice volume", "Loudness of the voice lines, on top of the master volume.");
    ImGui::SetNextItemWidth(-FLT_MIN);
    if (ImGui::SliderInt("##voicevol", &cfg.voice_volume, 0, 100, "%d%%")) change.audio = true;
    row("Music source", "Remastered: RDE's arranged soundtrack. Original: the PS1 sequences played by the built-in synthesiser (always, "
                        "playing from the PS1 discs).");
    static const std::vector<std::string> kBgm = {"Remastered", "Original (PS1)"};
    int bgm = cfg.bgm_source == "original" ? 1 : 0;
    ImGui::BeginDisabled(platform::disc_mode());
    if (combo("##bgm", bgm, kBgm)) {
      cfg.bgm_source = bgm == 1 ? "original" : "remastered";
      change.bgm_source = true;
    }
    ImGui::EndDisabled();
    row("Resume music", "When the game goes back to a song it cut off less than 5 minutes ago (for a battle, a fanfare or a scene's own "
                        "song), the song continues where it stopped instead of starting over. Off: as the original game.");
    if (ImGui::Checkbox("##musicresume", &cfg.music_resume)) change.other = true;
    end_rows();
  }

  };
  auto sec_controls = [&] {
  section("Controls");
  if (ImGui::IsItemHovered(ImGuiHoveredFlags_DelayShort))
    tooltip("The keyboard shortcuts the game itself listens to (pad buttons follow the RDE layout). Esc (or holding the pad's Start) opens "
            "this window; the others work in the field and in battle.");
  // One key per row.
  if (begin_rows("controls")) {
    row("Pad shortcuts", "RDE's controller shortcuts: LT Slow mode, RT Fast mode, clicking the left stick No encounters, the right stick "
                         "Battle boost, both sticks together Auto battle. Off: the triggers and stick clicks switch none of them; the "
                         "F-keys still do, and LT + L3 still opens this window.");
    if (ImGui::Checkbox("##padshortcuts", &cfg.pad_shortcuts)) change.other = true;
    const char* keys[][2] = {{"Esc", "Settings (pad: hold Start; LB / RB switch its tabs)"},
                             {"Space", "Start: pause (pad: Start)"},
                             {"K", "Select: change the lead character; held in battle, hide the overlays (pad: Back / View)"},
                             {"F1 / F2", "Slow / Fast mode (pad: LT / RT)"},
                             {"F3", "No encounters (pad: L3)"},  {"F4", "Battle boost (pad: R3)"},
                             {"F5", "Auto battle (pad: L3 + R3)"}, {"F6", "Art mode"},
                             {"F7", "Widescreen"},                {"F8", "Debug tab"},
                             {"F9", "Battle camera overlay"},
                             {"Page Up / Down", "Scroll a long description (Detail panel tweaks) or the blacksmith's party strip (pad: right stick)"},
                             {"~", "Guide overlay, when enabled on the QoL tab (pad: LB + RB)"}};
    for (const auto& shortcut : keys) {
      row(shortcut[0], "Keyboard shortcut (and pad button).");
      ImGui::AlignTextToFramePadding();
      ImGui::TextDisabled("%s", shortcut[1]);
    }
    end_rows();
  }
  };
  two_columns([&] { sec_game(); sec_audio(); }, [&] { sec_controls(); });
  return change;
}

OptionsChange ImGuiLayer::qol_tab(platform::Config& cfg) {
  OptionsChange change;
  struct Box {
    const char* label;
    const char* help;
    bool* value;
    bool enhancements;
  };
  // A section's checkboxes two to a line, as the Graphics tab's check grids, when two of the widest fit side by side; else one to a line.
  auto check_grid = [&](const char* id, std::initializer_list<Box> boxes) {
    float widest = 0;
    for (const Box& box : boxes) widest = std::max(widest, ImGui::CalcTextSize(box.label).x);
    const ImGuiStyle& style = ImGui::GetStyle();
    const float cell = ImGui::GetFrameHeight() + style.ItemInnerSpacing.x + widest + 2.0f * style.CellPadding.x;
    const int columns = ImGui::GetContentRegionAvail().x >= 2.0f * cell ? 2 : 1;
    if (!ImGui::BeginTable(id, columns, ImGuiTableFlags_SizingStretchSame | ImGuiTableFlags_NoSavedSettings)) return;
    for (const Box& box : boxes) {
      ImGui::TableNextColumn();
      if (ImGui::Checkbox(box.label, box.value)) (box.enhancements ? change.enhancements : change.other) = true;
      if (ImGui::IsItemHovered(ImGuiHoveredFlags_DelayShort)) tooltip(box.help);
    }
    ImGui::EndTable();
  };
  auto sec_battle = [&] {
    section("Battle");
    check_grid("battle_boxes",
               {{"Retry lost battles", "When the party is wiped in a battle whose loss would end the game, bosses included, a window offers Retry (the "
                 "same battle again from the state it began with), Retry after changes (Elements, Equip and Items first; the battle "
                 "starts again when the menu closes) or Give up (the normal game over). Battles the story lets you lose go on as the "
                 "story wants.", &cfg.retry_battle, false},
                {"Hide menus during casts", "Hides the battle HUD, menus, field effect ring and message windows while an element, tech or summon "
                 "plays, as holding the pad's Select does. The damage numbers still show, and the spell's name stays "
                 "for 2 seconds before it fades.", &cfg.autohide_cast_hud, true},
                {"Party HP bars", "Adds an HP bar to each party panel in battle, above the HP numbers.", &cfg.party_hp_bars, false},
                {"HP and stamina change flash", "When HP or stamina changes, the lost part of a bar flashes red before shrinking away and a "
                 "gained part shows green before the bar fills; for the party HP and stamina bars and the enemy HP bars.",
                 &cfg.bar_change_flash, false}});
    if (begin_rows("battle")) {
      row("Enemy HP bars", "Shows enemy HP bars in battle. Off: none. Defeated: only for kinds of enemy you have already defeated (the Records collection). Always: every enemy.");
      ImGui::SetNextItemWidth(-FLT_MIN);
      int mode = static_cast<int>(cfg.cheats.enemy_hp_mode);
      if (ImGui::Combo("##hpmode", &mode, "Off\0Defeated\0Always\0")) {
        cfg.cheats.enemy_hp_mode = static_cast<platform::EnemyHpMode>(mode);
        change.other = true;
      }
      row("Enemy HP bar place", "Target window: beside the enemy's name while you choose a target. Over enemies: a thin bar above each enemy for the whole battle. Both: the two together.");
      ImGui::SetNextItemWidth(-FLT_MIN);
      int place = static_cast<int>(cfg.cheats.enemy_hp_place);
      if (ImGui::Combo("##hpplace", &place, "Target window\0Over enemies\0Both\0")) {
        cfg.cheats.enemy_hp_place = static_cast<platform::EnemyHpPlace>(place);
        change.other = true;
      }
      row("Enemy HP numbers", "The bars come with the enemy's HP and maximum HP as numbers, in the target window even before an Infoscope has shown them.");
      if (ImGui::Checkbox("##hpnum", &cfg.cheats.enemy_hp_numbers)) change.other = true;
      row("Enemy colours", "Shows each enemy's innate colour as an icon beside its name in the target window: never, only for enemies you have already "
                           "defeated (from the collection), or always. It does not need Element colour symbols.");
      ImGui::SetNextItemWidth(-FLT_MIN);
      int colours = static_cast<int>(cfg.cheats.enemy_colours);
      if (ImGui::Combo("##enemycolours", &colours, "Off\0Defeated\0Always\0")) {
        cfg.cheats.enemy_colours = static_cast<platform::EnemyColours>(colours);
        change.other = true;
      }
      end_rows();
    }
  };
  auto sec_field = [&] {
    section("Field and messages");
    check_grid("field_boxes",
               {{"Camera-relative Movement", "In the field, up on the stick or the arrows walks away from the camera, whatever way the room is "
                 "drawn. Off: the game's own directions (each room's fixed axes).", &cfg.camera_relative, false},
                {"Auto-advance messages", "A message shown in full that waits for the confirm button goes on by itself after a pause for reading: "
                 "longer messages wait longer, and a voice line that plays is heard to its end. Choices, number entries "
                 "and messages the game closes by itself are left alone; the confirm button still goes on at once.", &cfg.auto_advance, false}});
    if (cfg.auto_advance && begin_rows("field")) {
      row("Auto-advance delay", "The reading pause in percent of the standard one (1 second, plus 1/25 second per letter; 1/12 second per "
                                "character in Japanese).");
      ImGui::SetNextItemWidth(-FLT_MIN);
      if (ImGui::SliderInt("##autoadvancedelay", &cfg.auto_advance_delay, 25, 300, "%d%%")) change.other = true;
      end_rows();
    }
  };
  auto sec_menus = [&] {
    section("Menus and shops");
    check_grid("menu_boxes",
               {{"Element grid presets", "Adds a third pair of rows to the element grid editor, Save Preset and Load Preset: three slots per character "
                 "that keep the grid's layout, each shown as its colour mix and top element. Loading fills the grid from "
                 "the elements you own and lists the ones you lack. Presets are kept in the OpenCross save folder, for "
                 "every save.", &cfg.grid_presets, false},
                {"Compare gear in shops", "At the blacksmith and the trading post, shows for the highlighted weapon, armour or accessory what it "
                 "would change for your party against what they wear now, and who else could wear it. Square pages "
                 "through every member.", &cfg.equip_compare, false}});
    if (qol_menu_rows && begin_rows("menus")) {
      qol_menu_rows();
      end_rows();
    }
  };
  auto sec_interface = [&] {
    section("Interface");
    check_grid("interface_boxes",
               {{"Hide cheat and speed icons", "Hides the icons at the bottom left that show which of Slow mode, Fast mode, No encounters, Battle boost "
                 "and Auto battle are on. They keep working, and their keys and buttons still switch them.", &cfg.hide_feature_icons, false}});
    if (qol_interface_rows && begin_rows("interface")) {
      qol_interface_rows();
      end_rows();
    }
    if (qol_feature_rows) qol_feature_rows();
  };
  two_columns([&] { sec_battle(); sec_field(); }, [&] { sec_menus(); sec_interface(); });
  return change;
}

OptionsChange ImGuiLayer::graphics_tab(platform::Config& cfg) {
  OptionsChange change;
  if (!startup_driver_) startup_driver_ = cfg.gpu_driver;
  // Monitor / resolution lists are queried from SDL a few times a second, not every frame.
  static std::vector<std::string> displays;
  // sys_modes: the display's own modes (aspect "System").
  static std::vector<platform::Window::Resolution> modes, sys_modes;
  static int cached_display = -1, cached_mode = -1, refresh = 0;
  const int mode = static_cast<int>(cfg.window_mode);
  if (cached_display != cfg.display || cached_mode != mode || --refresh <= 0) {
    displays = platform::Window::display_names();
    modes = platform::Window::resolutions(cfg.display, cfg.window_mode == platform::WindowMode::Exclusive);
    sys_modes = platform::Window::resolutions(cfg.display, true);
    cached_display = cfg.display;
    cached_mode = mode;
    refresh = 120;
  }

  auto sec_display = [&] {
  section("Display");
  if (begin_rows("display")) {
    row("Window mode", "Windowed: a fixed-size window (the size below). Borderless: fullscreen at the desktop resolution. "
                       "Exclusive: fullscreen with its own display mode (the size below).");
    static const std::vector<std::string> kModes = {"Windowed", "Borderless fullscreen", "Exclusive fullscreen"};
    int wm = mode;
    if (combo("##wmode", wm, kModes)) {
      cfg.window_mode = static_cast<platform::WindowMode>(wm);
      change.window = true;
    }

    row("Monitor", "The display the game window is shown on (fullscreen modes use this display).");
    int di = std::clamp(cfg.display, 0, static_cast<int>(displays.size()) - 1);
    if (combo("##display", di, displays)) {
      cfg.display = di;
      change.window = true;
    }

    row("Aspect ratio", "Filters the Resolution list below to sizes of this shape (16:10 includes 8:5; 21:9 includes the 2560 x 1080 / 3440 x 1440 "
                        "ultrawides). System: every mode the display itself offers, whatever its shape (phones, TVs, streaming devices). "
                        "Picking a shape the current size does not match switches to the nearest listed size.");
    {
      static const std::vector<std::string> kAspectNames(std::begin(platform::kAspects), std::end(platform::kAspects));
      int ai = 0;
      for (int i = 0; i < static_cast<int>(kAspectNames.size()); ++i)
        if (cfg.aspect == kAspectNames[static_cast<size_t>(i)]) ai = i;
      if (combo("##aspect", ai, kAspectNames)) {
        cfg.aspect = kAspectNames[static_cast<size_t>(ai)];
        if (!platform::aspect_matches(cfg.aspect, cfg.width, cfg.height) && cfg.window_mode != platform::WindowMode::Borderless) {
          // The listed size of that shape nearest in pixel count.
          long best = -1;
          for (const auto& resolution : cfg.aspect == "System" ? sys_modes : modes)
            if (platform::aspect_matches(cfg.aspect, resolution.w, resolution.h)) {
              const long diff = std::labs(static_cast<long>(resolution.w) * resolution.h - static_cast<long>(cfg.width) * cfg.height);
              if (best < 0 || diff < best) best = diff, cfg.width = resolution.w, cfg.height = resolution.h;
            }
          if (best >= 0) change.window = true;
        }
        change.other = true;
      }
    }
    row("Resolution", "Window size (windowed) or display mode (exclusive) of the aspect ratio above. Borderless always uses the desktop resolution.");
    if (cfg.window_mode == platform::WindowMode::Borderless) {
      const platform::Window::Resolution desktop = platform::Window::desktop_size(cfg.display);
      ImGui::AlignTextToFramePadding();
      ImGui::TextDisabled("%d x %d (desktop)", desktop.w, desktop.h);
    } else {
      std::vector<std::string> labels;
      int sel = -1;
      // The modes of the chosen aspect ratio.
      std::vector<platform::Window::Resolution> shown;
      for (const auto& resolution : cfg.aspect == "System" ? sys_modes : modes)
        if (platform::aspect_matches(cfg.aspect, resolution.w, resolution.h)) shown.push_back(resolution);
      // (a local list: the cached `modes` must stay complete - an earlier version swapped it and the next aspect found no sizes)
      for (size_t i = 0; i < shown.size(); ++i) {
        char buf[48];
        const int w = shown[i].w, h = shown[i].h;
        const int gcd = [](int lhs, int rhs) { while (rhs) { const int rem = lhs % rhs; lhs = rhs; rhs = rem; } return lhs; }(w, h);
        const int aw = gcd ? w / gcd : 0, ah = gcd ? h / gcd : 0;
        if (aw == 8 && ah == 5) std::snprintf(buf, sizeof buf, "%d x %d  (16:10)", w, h);
        else if (aw <= 21 && ah <= 9) std::snprintf(buf, sizeof buf, "%d x %d  (%d:%d)", w, h, aw, ah);
        else std::snprintf(buf, sizeof buf, "%d x %d", w, h);
        labels.emplace_back(buf);
        if (w == cfg.width && h == cfg.height) sel = static_cast<int>(i);
      }
      // A size from the ini that is not in the list.
      if (sel < 0) {
        char buf[48];
        std::snprintf(buf, sizeof buf, "%d x %d  (custom)", cfg.width, cfg.height);
        labels.insert(labels.begin(), buf);
        shown.insert(shown.begin(), {cfg.width, cfg.height});
        sel = 0;
      }
      if (combo("##res", sel, labels)) {
        cfg.width = shown[static_cast<size_t>(sel)].w;
        cfg.height = shown[static_cast<size_t>(sel)].h;
        change.window = true;
      }
    }

    row("Render scale", "Resolution of the 3D pictures (field, battle, title sea, world map) as a multiple of the window's: above 1x "
                        "supersampled and filtered down (smoother edges, more GPU time), below 1x drawn smaller and scaled up. Menus, "
                        "text and the HUD stay at the window's resolution. With PS1-resolution 3D (Retro look): the multiple of the PS1 "
                        "picture instead (1x = 320 x 224, 2x = 640 x 448, ...).");
    static const std::vector<std::string> kScaleNames = {"0.5x", "0.75x", "1x", "1.5x", "2x", "3x", "4x"};
    int si = 2;
    for (int i = 0; i < static_cast<int>(std::size(platform::Config::kRenderScales)); ++i)
      if (cfg.render_scale == platform::Config::kRenderScales[i]) si = i;
    if (combo("##rscale", si, kScaleNames)) {
      cfg.render_scale = platform::Config::kRenderScales[si];
      change.other = true;
    }

    row("Antialiasing", "Multisample antialiasing (MSAA) of the 3D pictures and the 2D drawn over them: smooths polygon edges, more "
                        "samples = smoother, more GPU time and memory. The PS1-resolution pictures (Retro look) are not antialiased. A "
                        "high render scale already supersamples the 3D: the samples are lowered there (at 4x, to none) to stay within "
                        "the memory of an 8x 4K picture.");
    {
      static const std::vector<std::string> kMsaaNames = {"Off", "2x MSAA", "4x MSAA", "8x MSAA"};
      int mi = 0;
      for (int i = 0; i < static_cast<int>(std::size(platform::Config::kMsaaLevels)); ++i)
        if (cfg.msaa == platform::Config::kMsaaLevels[i]) mi = i;
      if (combo("##msaa", mi, kMsaaNames)) {
        cfg.msaa = platform::Config::kMsaaLevels[mi];
        change.msaa = true;
      }
    }

    row("Frame rate limit", "Upper bound on rendered frames per second (the game itself always runs at 60 ticks per second; "
                            "frames in between are interpolated).");
    static const int kCaps[] = {0, 30, 60, 75, 120, 144, 165, 240};
    static const std::vector<std::string> kCapNames = {"Unlimited", "30", "60", "75", "120", "144", "165", "240"};
    int ci = 0;
    for (int i = 0; i < 8; ++i)
      if (cfg.frame_cap == kCaps[i]) ci = i;
    if (combo("##cap", ci, kCapNames)) {
      cfg.frame_cap = kCaps[ci];
      change.other = true;
    }
    row("VSync", "Wait for the display refresh: no tearing.");
    if (ImGui::Checkbox("##vsync", &cfg.vsync)) change.vsync = true;
    row("Backend", "The graphics API the game renders with. Auto lets the game choose. A change applies after a restart.");
    {
      static const std::vector<std::string> kDrivers = GpuContext::available_drivers();
      std::vector<std::string> labels = {"Auto"};
      int selected = 0;
      for (size_t i = 0; i < kDrivers.size(); ++i) {
        labels.push_back(driver_label(kDrivers[i]));
        if (kDrivers[i] == cfg.gpu_driver) selected = static_cast<int>(i) + 1;
      }
      if (combo("##driver", selected, labels)) {
        cfg.gpu_driver = selected == 0 ? std::string() : kDrivers[static_cast<size_t>(selected) - 1];
        change.other = true;
      }
      ImGui::TextDisabled("In use: %s", driver_label(active_driver_).c_str());
      if (cfg.gpu_driver != *startup_driver_) {
        ImGui::SameLine();
        if (ImGui::Button("Restart now") && on_restart) on_restart();
      }
    }
    end_rows();
  }

  };
  auto sec_wide = [&] {
  section("Widescreen");
  if (begin_rows("wide")) {
    row("Widescreen", "Fills the window's width with more of the field, world map, battle and title sea (F7 toggles). Off = 4:3 with "
                      "black bars. Menus, dialogue, the title logo / menu and movies stay 4:3.");
    if (ImGui::Checkbox("##wide", &cfg.widescreen)) change.widescreen = true;
    row("Edge fade", "Widescreen only: a room narrower than the window ends in a hard cut to black. This fades the room's edge into "
                     "black over the given number of picture pixels (0 = off, the straight cut).");
    ImGui::BeginDisabled(!cfg.widescreen);
    ImGui::SetNextItemWidth(-FLT_MIN);
    if (ImGui::SliderInt("##edgefade", &cfg.wide_edge_fade, 0, 96, cfg.wide_edge_fade == 0 ? "Off" : "%d px")) change.other = true;
    ImGui::EndDisabled();
    row("Field of view", "HORIZONTAL field of view in degrees of the 4:3 picture, for the battle and the title's sea; larger shows more space "
                         "(35 = the PS1 view). Field rooms keep the PS1 view: their painted backgrounds are fixed to it.");
    ImGui::SetNextItemWidth(-FLT_MIN);
    if (ImGui::SliderInt("##fov", &cfg.fov_deg, 30, 110, "%d deg")) change.other = true;
    row("Wide Menus/HUD", "Widescreen only. 4:3: the battle HUD and the main menu layouts stay on the centred 4:3 canvas. 16:9: the HUD's left "
                            "group (field effect, command / element menus) and the party panels, and the main menu screens, spread out to a "
                            "16:9 frame's width - on an ultrawide window that keeps them closer to the middle. Full (default): out to the window's edges.");
    ImGui::BeginDisabled(!cfg.widescreen);
    {
      static const std::vector<std::string> kWideHud = {"4:3", "16:9", "Full"};
      int wh = std::clamp(cfg.wide_hud, 0, 2);
      if (combo("##widehud", wh, kWideHud)) {
        cfg.wide_hud = wh;
        change.other = true;
      }
    }
    ImGui::EndDisabled();
    end_rows();
  }

  };
  auto sec_filters = [&] {
  section("Texture filtering");
  if (begin_rows("filters")) {
    if (filter_row("Room backgrounds", cfg.filter_rooms,
                   "Sampling of the room's background tiles: nearest keeps the pixel art sharp, bilinear smooths it."))
      change.other = true;
    if (filter_row("Effects", cfg.filter_effects,
                   "Sampling of the effect sprites of the field and of battles (clouds, splashes, particles, spell sheets): bilinear keeps them soft while the "
                   "backgrounds stay nearest."))
      change.other = true;
    if (filter_row("3D models", cfg.filter)) change.filter = true;
    row("Anisotropic filtering", "Keeps the bilinear textures of the 3D models, battle stages and title sea sharp on surfaces seen at a "
                                 "steep angle (floors, walls receding into the distance). No effect on nearest-filtered textures.");
    {
      static const std::vector<std::string> kAnisotropyNames = {"Off", "2x", "4x", "8x", "16x"};
      int ai = 0;
      for (int i = 0; i < static_cast<int>(std::size(platform::Config::kAnisotropyLevels)); ++i)
        if (cfg.anisotropy == platform::Config::kAnisotropyLevels[i]) ai = i;
      if (combo("##aniso", ai, kAnisotropyNames)) {
        cfg.anisotropy = platform::Config::kAnisotropyLevels[ai];
        change.anisotropy = true;
      }
    }
    end_rows();
  }

  };
  auto sec_art = [&] {
  section("Art");
  if (begin_rows("art")) {
    // The PS1 discs have only the classic art, with or without the mods, and the 1999 portraits.
    const bool disc = platform::disc_mode();
    row("Art mode", disc ? "Switches the art live (F6 cycles the art modes): the PS1 discs' art, or that art with the enabled mods."
                         : "Switches the art live (F6 cycles the art modes); nothing is reloaded or restarted.");
    std::vector<std::string> names;
    std::vector<platform::ArtMode> offered;
    int ai = 0;
    for (const ArtModeEntry& entry : kArtModes) {
      if (disc && entry.mode == platform::ArtMode::Hd) continue;
      if (entry.mode == cfg.art_mode) ai = static_cast<int>(offered.size());
      names.emplace_back(disc && entry.mode == platform::ArtMode::Modded ? "Modded (original + mods)" : entry.label);
      offered.push_back(entry.mode);
    }
    if (combo("##art", ai, names)) {
      cfg.art_mode = offered[static_cast<size_t>(ai)];
      change.art_mode = true;
    }
    ImGui::BeginDisabled(disc);
    row("Portraits", "RDE face art set.");
    static const std::vector<std::string> kPortraits = {"2021 (Radical Dreamers Edition)", "1999 (original)"};
    int pt = cfg.portraits == "1999" ? 1 : 0;
    if (combo("##portraits", pt, kPortraits)) {
      cfg.portraits = pt == 1 ? "1999" : "2021";
      change.portraits = true;
    }
    ImGui::EndDisabled();
    end_rows();
  }

  };
  // Retro look / Enhancements: labelled check boxes in a two-column grid, the description on hover only.
  auto check_cell = [&](const char* label, const char* help, bool& value) {
    ImGui::TableNextColumn();
    const bool clicked = ImGui::Checkbox(label, &value);
    if (ImGui::IsItemHovered(ImGuiHoveredFlags_DelayShort)) tooltip(help);
    return clicked;
  };
  auto sec_retro = [&] {
    section("Retro look");
    if (ImGui::BeginTable("retro", 2, ImGuiTableFlags_SizingStretchSame | ImGuiTableFlags_NoSavedSettings)) {
      if (check_cell("PS1 jitter",
                     "Simulates the PS1's rendering artefacts in the 3D pictures (field models, battle stage and models, effects): projected "
                     "vertices are snapped to whole pixels of the 320 x 224 PS1 picture, so models and floors wobble, and textures are mapped "
                     "without perspective correction, so they swim on large polygons.",
                     cfg.ps1_jitter))
        change.other = true;
      if (check_cell("PS1 resolution graphics",
                     "The field picture, the battle 3D and the title's sea (backgrounds, models, effects) are drawn at the PS1's 320 x 224 "
                     "(times the render scale) and scaled up with sharp pixels, in every art mode. Off: the window's resolution.",
                     cfg.ps1_res_graphics))
        change.ps1_res = true;
      if (check_cell("PS1 resolution UI",
                     "The menus, shops, title menu, name entry, Continue and party screens are drawn at their PS1 display size, and the battle "
                     "HUD, battle menus, results, pause screen and the dialogue windows in the 320 x 224 picture, scaled up with sharp pixels, "
                     "in every art mode. Original art uses the PS1's own disc textures, HD / modded art point-sample RDE's art (small text gets "
                     "rough). Off: the window's resolution. Playing from the PS1 discs the screens always keep their PS1 size; off draws "
                     "the menus' 3D models (the Status screen's character) at the window's resolution.",
                     cfg.ps1_res_ui))
        change.ps1_res = true;
      if (check_cell("Use legacy models in field",
                     "Draws the characters in the field with their original field models. Off: the playable characters, and the story "
                     "characters and enemies that have one, are drawn with their detailed Status-screen or battle model, moving as their "
                     "field models do.",
                     cfg.legacy_field_models))
        change.enhancements = true;
      ImGui::EndTable();
    }
  };
  // Opt-in shaders: a pass over the whole finished picture, and how the characters are shaded.
  // The rows of an option appear only while the choice they belong to is selected (the matcap look under Matcap, the CRT options under CRT,
  // the spell rim under Rim light).
  auto sec_shaders = [&] {
    static const std::vector<std::string> kStyles = {"Off", "Realistic", "Toon", "Cel", "Matcap"};
    // A list of look names (built-in ones shown capitalised, a mod's as its file name). A stored name the list lacks shows as missing until
    // another is picked.
    auto look_combo = [&](const char* id, std::string& value, const std::vector<std::string>& names, size_t builtin) {
      std::vector<std::string> labels;
      int selected = -1;
      for (size_t i = 0; i < names.size(); ++i) {
        std::string label = names[i];
        if (i < builtin && !label.empty()) label[0] = static_cast<char>(std::toupper(static_cast<unsigned char>(label[0])));
        labels.push_back(std::move(label));
        if (names[i] == value) selected = static_cast<int>(i);
      }
      const int missing = selected < 0 ? 1 : 0;
      if (missing) labels.insert(labels.begin(), value + " (missing)");
      int index = selected + missing;
      if (!combo(id, index, labels) || index < missing) return false;
      value = names[static_cast<size_t>(index - missing)];
      return true;
    };
    auto checkbox_row = [&](const char* label, const char* id, const char* help, bool& value) {
      row(label, help);
      if (ImGui::Checkbox(id, &value)) change.other = true;
    };
    // A 0..max_pct % slider over a 0..max_pct / 100 factor.
    // zero: the slider's text at 0%.
    auto percent_row = [&](const char* label, const char* id, const char* help, float& value, int max_pct, int min_pct = 0,
                           const char* zero = nullptr) {
      row(label, help);
      ImGui::SetNextItemWidth(-FLT_MIN);
      int pct = static_cast<int>(std::lround(value * 100.0f));
      if (ImGui::SliderInt(id, &pct, min_pct, max_pct, pct == 0 && zero ? zero : "%d%%")) {
        value = static_cast<float>(pct) / 100.0f;
        change.other = true;
      }
    };
    section("Full-screen shaders");
    if (begin_rows("screenshaders")) {
      row("Filter", "A final pass over the whole picture, before the settings window and notifications. CRT: scanlines, a phosphor mask and "
                    "a soft vignette. Composite video: colour bleeding and dot crawl, like a PS1 on a TV's video input.");
      static const std::vector<std::string> kFilters = {"Off", "CRT", "Composite video"};
      int filter_index = static_cast<int>(cfg.fullscreen_shader);
      if (combo("##screenshader", filter_index, kFilters)) {
        cfg.fullscreen_shader = static_cast<platform::FullscreenShader>(filter_index);
        change.other = true;
      }
      if (cfg.fullscreen_shader == platform::FullscreenShader::Crt) {
        row("CRT mask", "The CRT's phosphor layout. Classic: a faint colour triad. Aperture grille: strong vertical colour stripes (Trinitron). "
                        "Shadow mask: colour dots in staggered rows.");
        static const std::vector<std::string> kMasks = {"Classic", "Aperture grille", "Shadow mask"};
        int mask = static_cast<int>(cfg.crt_mask);
        if (combo("##crtmask", mask, kMasks)) {
          cfg.crt_mask = static_cast<platform::CrtMask>(mask);
          change.other = true;
        }
        checkbox_row("CRT curvature", "##crtcurve", "Bends the picture like the curved glass of a tube, with black corners.", cfg.crt_curvature);
        checkbox_row("CRT glow", "##crtglow", "Bright parts glow softly into the dark scanline gaps.", cfg.crt_glow);
      }
      row("Colour grade", "A colour look over the whole picture. Film: gentle contrast, warm highlights and cool shadows. Warm / Cold: a "
                          "white-balance shift. Faded: lifted blacks and softer colours. A mod can add its own as a LUT image "
                          "(shaders/luts/<name>.png: N x N squares side by side, e.g. 256 x 16).");
      if (look_combo("##grade", cfg.grade, grade_names_, std::size(platform::kBuiltinGrades))) change.other = true;
      checkbox_row("Ambient occlusion", "##ssao", "In battle, soft shadows in creases and where the characters stand on the floor. Not over the "
                                                  "spell effects, the HUD or the menus, and not with PS1-resolution graphics.", cfg.ssao);
      if (cfg.ssao)
        percent_row("AO distance", "##ssaorange", "How far from the camera the shadows reach, in multiples of the characters' distance; "
                    "beyond it they fade out, so distant scenery and the sky stay clean. 0% = no limit.", cfg.ssao_range, 1000, 0, "No limit");
      checkbox_row("Depth of field", "##dof", "In battle, what lies well behind or in front of the action is softly blurred; the characters "
                                              "in the shot stay sharp. Not over the spell effects, the HUD or the menus, and not with "
                                              "PS1-resolution graphics.", cfg.depth_of_field);
      if (cfg.depth_of_field) {
        percent_row("Focus range", "##dofrange", "How far in front of and behind the characters in focus the picture stays sharp before "
                    "the blur starts (100% = the standard band).", cfg.dof_focus_range, 400, 25);
        percent_row("Blur strength", "##dofstrength", "How strongly the out-of-focus parts are blurred.", cfg.dof_strength, 200);
      }
      end_rows();
    }
    section("Character shaders");
    if (begin_rows("charshaders")) {
      row("Style", "How the characters are shaded in the field, in battle and on the status screen. Off: the PS1's flat colours. Realistic: "
                   "soft shading from a light above and in front of the camera, with a glossy highlight. Toon: two flat tones, lit and shaded, "
                   "with a crisp step between them. Cel: four soft tone bands. Matcap: the shading "
                   "of a painted sphere. Parts without surface normals keep their PS1 colours. Replaces the key light of Enhanced lighting on "
                   "the characters; the spell lights still apply.");
      int style = static_cast<int>(cfg.character_shader);
      if (combo("##charstyle", style, kStyles)) {
        cfg.character_shader = static_cast<platform::CharacterShader>(style);
        change.other = true;
      }
      if (cfg.character_shader == platform::CharacterShader::Matcap) {
        row("Matcap", "The look of the Matcap style: Clay, Metal or Ink, or a mod's own (shaders/matcaps/<name>.png in a mod folder: a sphere "
                      "seen from the front, lit as the characters should be).");
        if (look_combo("##matcap", cfg.matcap, matcap_names_, std::size(platform::kBuiltinMatcaps))) change.other = true;
      }
      if (cfg.character_shader != platform::CharacterShader::Off)
        percent_row("Style strength", "##stylestrength", "How much of the style's shading shows: 0% keeps the PS1's flat colours.",
                    cfg.style_strength, 100);
      checkbox_row("Outlines", "##outlines", "A thin dark outline around the characters, in a darkened shade of their own colours.", cfg.outlines);
      if (cfg.outlines) {
        percent_row("Outline width", "##outlinewidth", "The outline's thickness (100% = the standard width).", cfg.outline_width, 400);
        checkbox_row("Distance based", "##outlinedepth", "Characters that are small on screen (far from the camera) get a thinner "
                                                           "outline.",
                     cfg.outline_depth);
      }
      checkbox_row("Rim light", "##rim", "A soft light along the characters' edges, so they stand out from the background. Works with every style.",
                   cfg.rim);
      if (cfg.rim) percent_row("Rim strength", "##rimstrength", "How bright the rim light is.", cfg.rim_strength, 100);
      if (cfg.rim)
        checkbox_row("Spell-coloured rim", "##spellrim", "In battle, while a spell plays, the rim takes the colour of its light (fire orange, ice "
                                                         "blue ...).",
                     cfg.spell_rim);
      checkbox_row("Cast glow", "##castglow", "In battle, a character casting an element glows in the element's colour while the cast runs.",
                   cfg.cast_glow);
      end_rows();
    }
  };
  // Optional improvements over the PS1 look, independent of the art mode.
  auto sec_enh = [&] {
    section("Enhancements");
    if (ImGui::BeginTable("enh", 2, ImGuiTableFlags_SizingStretchSame | ImGuiTableFlags_NoSavedSettings)) {
      if (check_cell("Enhanced lighting / shadows",
                     "Real lighting on top of the PS1's flat colours. Characters (field and battle) get a key light from above and in front "
                     "of the camera, so faces turning away are clearly darker and faces turning toward it brighter. In battle, bright spells "
                     "(fire, beams, flashes) glow: they light up the characters, the floor and the scenery around them in the spell's colour "
                     "while they play. Characters and enemies throw real shadows of their own shape: in the field right under them, in "
                     "battle away from the stage's sun, or from a spell bright enough to outshine it, and on the status screen. The battle floor and stage objects darken "
                     "smoothly with distance instead of one flat step per floor tile. Off: the PS1's flat lighting, soft blobs and stepped floor.",
                     cfg.lighting))
        change.enhancements = true;
      if (check_cell("Edge blending",
                     "Blends the edges where textures meet on the battle stages and the title scene. The hard lines between them are barely "
                     "visible at the PS1's resolution but stand out at higher resolutions and with upscaled textures.",
                     cfg.edge_blend))
        change.enhancements = true;
      if (check_cell("Retain battle scenery",
                     "Some battlefields show extra scenery while the camera pans in (the sea, fish and birds on the beach, drifting dust, "
                     "smoke ...) that the game removes once the fight starts and only brings back for the victory pose, most likely to "
                     "spare the PS1's limited performance for the characters and spells. This keeps it for the whole battle. Off: the "
                     "original behaviour.",
                     cfg.retain_battle_scenery))
        change.enhancements = true;
      if (check_cell("Full-precision effects",
                     "Draws glows, light shafts, sparkles, smoke and spell particles at full colour precision, as RDE does. The PS1 rounds "
                     "their colour down, and the effects were tuned with that loss, so they come out brighter. Warning: faint glows that "
                     "fade out and restart (light patches, lamp shimmer) pulse about twice as hard and may flicker. Off: the PS1's "
                     "brightness, with smooth gradients.",
                     cfg.full_precision_effects))
        change.enhancements = true;
      if (check_cell("Element colour symbols",
                     "Draws a symbol beside every element colour the game shows (element lists and grids, shops, the battle element menu and "
                     "field effect ring, the innate colour on the Status screen): a flame for red, a water drop for blue, a leaf for green, a "
                     "lightning bolt for yellow, a star for white and a crescent moon for black. For players who find the colours hard to tell "
                     "apart. Off: the colours alone, as in the original.",
                     cfg.element_symbols))
        change.enhancements = true;
      ImGui::EndTable();
    }
  };
  // Left: the window and how the picture is framed; right: how it is drawn (texture filtering, retro look, shaders, enhancements).
  two_columns([&] { sec_display(); sec_wide(); sec_art(); }, [&] { sec_filters(); sec_retro(); sec_shaders(); sec_enh(); });
  return change;
}

OptionsChange ImGuiLayer::options_window(platform::Config& cfg, const std::filesystem::path& file) {
  OptionsChange change;
  if (!options_open) {
    // Closed: the next open restores at Appearing.
    opts_scale_ = 0.0f;
    bumpers_ = {};
    return change;
  }
  tab_changed_ = false;
  const ImGuiIO& io = ImGui::GetIO();
  const float scale = ui_scale_ > 0 ? ui_scale_ : 1.0f;
  // First-open size: ~75 % of the game window (at least the default size), centred; the user can still resize it.
  const ImVec2 size(std::min(std::max(kWindowW * scale, io.DisplaySize.x * 0.75f), io.DisplaySize.x - 16.0f),
                    std::min(std::max(kWindowH * scale, io.DisplaySize.y * 0.78f), io.DisplaySize.y - 16.0f));
  // [Ui] Settings*: the saved window (unscaled logical units, x scale here), clamped so it stays reachable on the current display.
  ImVec2 start_size = size;
  bool have_pos = false;
  ImVec2 start_pos;
  if (cfg.settings_w >= 0 && cfg.settings_h >= 0) {
    start_size = ImVec2(std::clamp(static_cast<float>(cfg.settings_w) * scale, 360.0f * scale, std::max(360.0f * scale, io.DisplaySize.x - 16.0f)),
                        std::clamp(static_cast<float>(cfg.settings_h) * scale, 240.0f * scale, std::max(240.0f * scale, io.DisplaySize.y - 16.0f)));
  }
  if (cfg.settings_x >= 0 && cfg.settings_y >= 0) {
    have_pos = true;
    start_pos = ImVec2(std::clamp(static_cast<float>(cfg.settings_x) * scale, 0.0f, std::max(0.0f, io.DisplaySize.x - start_size.x)),
                       std::clamp(static_cast<float>(cfg.settings_y) * scale, 0.0f, std::max(0.0f, io.DisplaySize.y - start_size.y)));
  }
  if (!tab_restored_) {
    tab_restored_ = true;
    if (select_tab_.empty()) select_tab_ = cfg.settings_tab;
  }
  // A UI-scale or display-size change while the window is open (a resolution switch): the saved logical size / position (written last
  // frame at the old scale) is re-applied x the new scale and clamped, not only at ImGuiCond_Appearing.
  const bool rescale = opts_scale_ > 0.0f && (opts_scale_ != scale || opts_disp_w_ != io.DisplaySize.x || opts_disp_h_ != io.DisplaySize.y);
  opts_scale_ = scale;
  opts_disp_w_ = io.DisplaySize.x, opts_disp_h_ = io.DisplaySize.y;
  const ImGuiCond cond = rescale ? ImGuiCond_Always : ImGuiCond_Appearing;
  ImGui::SetNextWindowSize(start_size, cond);
  if (have_pos) ImGui::SetNextWindowPos(start_pos, cond);
  else ImGui::SetNextWindowPos(ImVec2(io.DisplaySize.x * 0.5f, io.DisplaySize.y * 0.5f), cond, ImVec2(0.5f, 0.5f));
  ImGui::SetNextWindowSizeConstraints(ImVec2(360.0f * scale, 240.0f * scale), ImVec2(FLT_MAX, FLT_MAX));
  if (ImGui::Begin("Settings", &options_open, ImGuiWindowFlags_NoCollapse | ImGuiWindowFlags_NoSavedSettings)) {
    // Built-in tabs first, then the registered ones, all by order.
    struct Entry {
      const char* name;
      int order;
      // builtin: 1 General, 2 Graphics, 3 QoL, 0 registered (index in tabs_).
      int builtin;
      size_t index;
    };
    std::vector<Entry> list = {{"General", 0, 1, 0}, {"QoL", 5, 3, 0}, {"Graphics", 10, 2, 0}};
    for (size_t i = 0; i < tabs_.size(); ++i) list.push_back({tabs_[i].name.c_str(), tabs_[i].order, 0, i});
    std::stable_sort(list.begin(), list.end(), [](const Entry& lhs, const Entry& rhs) { return lhs.order < rhs.order; });

    // LB / RB: the previous / next tab (wrapping), the cursor on its first item. Not while a slider takes them as its fine / coarse steps
    // or a list is open.
    const int step = bumpers_.poll(ImGui::IsKeyDown(ImGuiKey_GamepadL1), ImGui::IsKeyDown(ImGuiKey_GamepadR1));
    if (ImGui::IsAnyItemActive() || ImGui::IsPopupOpen("", ImGuiPopupFlags_AnyPopupId)) {
      bumpers_.cancel();
    } else if (step != 0) {
      const auto at = std::find_if(list.begin(), list.end(), [&](const Entry& entry) { return current_tab_ == entry.name; });
      const int count = static_cast<int>(list.size());
      const int from = at == list.end() ? 0 : static_cast<int>(at - list.begin());
      select_tab_ = list[static_cast<size_t>((from + step + count) % count)].name;
      focus_tab_ = select_tab_;
    }

    if (ImGui::BeginTabBar("tabs", ImGuiTabBarFlags_NoTooltip)) {
      for (const Entry& entry : list) {
        const ImGuiTabItemFlags flags = select_tab_ == entry.name ? ImGuiTabItemFlags_SetSelected : ImGuiTabItemFlags_None;
        const bool highlight = entry.builtin == 0 && tabs_[entry.index].highlight && tabs_[entry.index].highlight();
        // A highlighted label is drawn in the tabs' "good news" green with a small red dot at the text's top-right corner.
        if (highlight) ImGui::PushStyleColor(ImGuiCol_Text, ImVec4(0.55f, 0.85f, 0.55f, 1.0f));
        const bool open = ImGui::BeginTabItem(entry.name, nullptr, flags);
        if (highlight) {
          ImGui::PopStyleColor();
          const ImVec2 pad = ImGui::GetStyle().FramePadding;
          const float radius = ImGui::GetFontSize() * 0.16f;
          const ImVec2 text_min(ImGui::GetItemRectMin().x + pad.x, ImGui::GetItemRectMin().y + pad.y);
          const ImVec2 centre(text_min.x + ImGui::CalcTextSize(entry.name).x + radius * 1.2f, text_min.y + radius * 0.6f);
          ImGui::GetWindowDrawList()->AddCircleFilled(centre, radius, IM_COL32(230, 70, 60, 255));
        }
        if (!open) continue;
        current_tab_ = entry.name;
        // Flattened: the tab bar and the body are one navigation space, so Down from a tab lands on the body's first item.
        if (ImGui::BeginChild("body", ImVec2(0, 0), ImGuiChildFlags_NavFlattened, ImGuiWindowFlags_HorizontalScrollbar)) {
          if (focus_tab_ == entry.name) {
            focus_tab_.clear();
            nav_to_first_item();
          }
          ImGui::PushID(entry.name);
          if (entry.builtin == 1) change = general_tab(cfg);
          else if (entry.builtin == 2) change = graphics_tab(cfg);
          else if (entry.builtin == 3) change = qol_tab(cfg);
          else if (tabs_[entry.index].draw) tabs_[entry.index].draw();
          ImGui::PopID();
        }
        ImGui::EndChild();
        ImGui::EndTabItem();
      }
      ImGui::EndTabBar();
    }
    // A tab selected by the bumpers is shown the frame after; until then the cursor waits for it.
    if (select_tab_ != focus_tab_) focus_tab_.clear();
    select_tab_.clear();
    // Remember the window (logical = pixels / scale) and the shown tab; written once the mouse is released.
    const ImVec2 wp = ImGui::GetWindowPos(), ws = ImGui::GetWindowSize();
    const int nx = static_cast<int>(std::lround(wp.x / scale)), ny = static_cast<int>(std::lround(wp.y / scale));
    const int nw = static_cast<int>(std::lround(ws.x / scale)), nh = static_cast<int>(std::lround(ws.y / scale));
    if (nx != cfg.settings_x || ny != cfg.settings_y || nw != cfg.settings_w || nh != cfg.settings_h) {
      cfg.settings_x = std::max(0, nx), cfg.settings_y = std::max(0, ny), cfg.settings_w = nw, cfg.settings_h = nh;
      geom_dirty_ = true;
    }
    if (cfg.settings_tab != current_tab_) {
      cfg.settings_tab = current_tab_;
      geom_dirty_ = true;
    }
  }
  ImGui::End();
  end_nav_frame();
  if (tab_changed_) change.other = true;
  if (geom_dirty_ && !ImGui::IsMouseDown(0)) {
    geom_dirty_ = false;
    // Same save path as every other setting.
    change.other = true;
  }
  if (change.any() && !file.empty() && !cfg.save(file)) log::warn("could not write {}", file.string());
  return change;
}

void ImGuiLayer::toast(std::string text, double seconds) {
  if (!initialised_) return;
  const std::string key = text.substr(0, text.find(':'));
  const double now = ImGui::GetTime();
  for (Toast& item : toasts_) {
    if (item.text.substr(0, item.text.find(':')) == key) {
      item.text = std::move(text);
      item.born = now;
      item.life = seconds;
      return;
    }
  }
  toasts_.push_back({std::move(text), now, seconds});
  if (toasts_.size() > 4) toasts_.erase(toasts_.begin());
}

void ImGuiLayer::draw_toasts() {
  constexpr double kIn = 0.15, kOut = 0.45;
  const double now = ImGui::GetTime();
  std::erase_if(toasts_, [&](const Toast& item) { return now - item.born >= item.life; });
  if (toasts_.empty()) return;
  ImDrawList* dl = ImGui::GetForegroundDrawList();
  const ImVec2 disp = ImGui::GetIO().DisplaySize;
  const float pad = ImGui::GetFontSize() * 0.6f;
  float y = pad;
  for (const Toast& item : toasts_) {
    const double age = now - item.born;
    const float a = static_cast<float>(std::clamp(std::min(age / kIn, (item.life - age) / kOut), 0.0, 1.0));
    const ImVec2 ts = ImGui::CalcTextSize(item.text.c_str());
    const ImVec2 p1(disp.x - pad, y + ts.y + pad), p0(p1.x - ts.x - pad * 1.6f, y);
    dl->AddRectFilled(p0, p1, IM_COL32(16, 18, 28, static_cast<int>(210 * a)), pad * 0.5f);
    dl->AddRect(p0, p1, IM_COL32(120, 140, 200, static_cast<int>(160 * a)), pad * 0.5f);
    dl->AddText(ImVec2(p0.x + pad * 0.8f, p0.y + pad * 0.5f), IM_COL32(235, 238, 250, static_cast<int>(255 * a)), item.text.c_str());
    y = p1.y + pad * 0.4f;
  }
}

void ImGuiLayer::render(const Frame& frame) {
  draw_toasts();
  ImGui::Render();
  ImDrawData* draw_data = ImGui::GetDrawData();
  Imgui_ImplSDLGPU3_PrepareDrawData(draw_data, frame.ctx->upload_cmd());
  frame.ctx->begin_overlay();
  ImGui_ImplSDLGPU3_RenderDrawData(draw_data, frame.ctx->cmd(), frame.ctx->pass());
}

}  // namespace oc::render
