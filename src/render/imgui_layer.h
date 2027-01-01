#pragma once
// Dear ImGui over SDL3 + SDL_GPU. Draws inside the frame's rendering scope, after the scene.
//
// The Esc settings overlay is one tabbed window: General, QoL and Graphics are built in; other tabs (Mods, Debug) are registered by the
// modules that own them with add_tab() and drawn in `order` (General 0, QoL 5, Graphics 10, Mods 30, Debug 90).
#include <filesystem>
#include <functional>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include "platform/config.h"
#include "render/gpu_context.h"
#include "render/imgui_nav.h"

union SDL_Event;
struct ImFont;

namespace oc::render {

// What the options window changed this frame (the config has already been updated and saved).
struct OptionsChange {
  bool vsync = false;
  bool art_mode = false;
  bool audio = false;
  // Each flag names the config key that changed. `window` covers WindowMode / Width / Height / Display (needs Window::apply_video and a
  // swapchain rebuild); `other` is anything else that was saved (FrameCap, a registered tab's mark_changed).
  bool portraits = false;
  bool bgm_source = false;
  bool language = false;
  bool ps1_res = false;
  bool window = false;
  bool filter = false;
  bool msaa = false;
  bool anisotropy = false;
  bool widescreen = false;
  bool enhancements = false;
  bool other = false;
  // The General tab's Quit and Restart buttons.
  bool quit = false;
  bool restart_game = false;
  bool any() const {
    return vsync || art_mode || audio || portraits || bgm_source || language || ps1_res || window || filter || msaa || anisotropy ||
           widescreen || enhancements || other || quit || restart_game;
  }
};

// A tab of the settings window registered by the code that owns its content. `draw` runs inside the tab's scrolling child each frame the tab is shown;
// it may call ImGuiLayer::mark_changed() to have the config saved. `highlight`, when set and true, draws the tab's label in green
// with a small red dot at its top-right (the Update tab while a new release waits).
struct SettingsTab {
  std::string name;
  std::function<void()> draw;
  int order = 50;
  std::function<bool()> highlight;
};

class ImGuiLayer {
 public:
  ImGuiLayer() = default;
  ~ImGuiLayer() { shutdown(); }
  ImGuiLayer(const ImGuiLayer&) = delete;
  ImGuiLayer& operator=(const ImGuiLayer&) = delete;

  bool init(GpuContext& ctx, SDL_Window* window);
  void shutdown();

  // Window::set_event_hook-compatible; `user` is the ImGuiLayer.
  static void event_hook(const SDL_Event& event, void* user);

  // Before new_frame: `hidden` removes the OS mouse pointer; the ImGui backend would otherwise show it again every frame.
  void set_pointer_hidden(bool hidden);
  void new_frame();

  // Registers (or replaces, by name) a settings tab. One line for a new tab:
  //   ui.add_tab("Mods", [&] { draw_mods_tab(config); }, 30);
  void add_tab(std::string name, std::function<void()> draw, int order = 50, std::function<bool()> highlight = {});
  // Inside a registered tab's draw: the config changed and must be saved (reported as OptionsChange::other).
  void mark_changed() { tab_changed_ = true; }
  // [Shaders] the matcap and colour-grade names the settings window offers: the built-in ones, then the enabled mods' own.
  void set_shader_looks(std::vector<std::string> matcaps, std::vector<std::string> grades) {
    matcap_names_ = std::move(matcaps);
    grade_names_ = std::move(grades);
  }

  // Opens the overlay; a non-empty `tab` selects that tab (F8 opens "Debug").
  void open(std::string_view tab = {});
  void toggle(std::string_view tab = {});
  // The tab shown last ("General", "Graphics", ...).
  const std::string& current_tab() const { return current_tab_; }

  // The settings window. Edits `config` in place and writes it to `config_file` on any change (none when the path is empty).
  OptionsChange options_window(platform::Config& config, const std::filesystem::path& config_file);
  void render(const Frame& frame);

  bool options_open = false;
  // Called by the Graphics tab's "Restart now" button (after a graphics backend change).
  std::function<void()> on_restart;

  // A small fading notification in the top-right corner ("Art: HD"), drawn over everything in render() for `seconds`. A toast with the
  // same text up to the first ':' replaces the earlier one.
  void toast(std::string text, double seconds = 1.8);

  // The font for text players write (chat, names): Segoe UI with Latin, Greek and Cyrillic, plus the Japanese glyphs of Meiryo or Yu
  // Gothic and the symbols of Segoe UI Symbol. Built at the next new_frame after the first request (it is large, so only multiplayer
  // asks for it); until then, or when Segoe UI is missing, chat_font() is the UI font.
  void request_chat_font() { chat_font_wanted_ = true; }
  ImFont* chat_font() const;
  // The font for preformatted guide text: Consolas with Latin, punctuation, arrows, box drawing, blocks and shapes, drawn at the UI
  // font's size. Built like the chat font at the next new_frame after the first request; until then, or without Consolas, the UI font.
  void request_mono_font() { mono_font_wanted_ = true; }
  // A text field has the keyboard (the hotkeys that are printable keys stand aside).
  static bool text_input();
  ImFont* mono_font() const;
  // Extra rows of the QoL tab (row() then the control), drawn after the built-in checkboxes of the Menus and shops section and of the
  // Interface section; they call mark_changed() when they edit the config.
  std::function<void()> qol_menu_rows;
  std::function<void()> qol_interface_rows;
  // QoL checkboxes for features whose destination is that tab. They call mark_changed() when they edit the config.
  std::function<void()> qol_feature_rows;

  // Shared widgets for tab bodies (consistent look across tabs).
  // section: a header line with a rule. begin_panes: side-by-side panes (next_pane() before each pane; one column when narrow),
  // end_panes() if it returned true; side by side, Up / Down stay in a pane (nav columns). begin_rows: a two-column label / control
  // table, end_rows() if it returned true. row: next row, label cell then the control cell (full width). tooltip: a hover description, word-wrapped at ~36 em. two_column_width: the tab body width from which
  // the settings tabs lay their sections out in two columns (one column below it).
  static void section(const char* title);
  static float two_column_width();
  static bool begin_panes(const char* id);
  static void next_pane();
  static void end_panes();
  static bool begin_rows(const char* id);
  static void end_rows();
  static void row(const char* label, const char* help = nullptr);
  static void tooltip(const char* text);

 private:
  void apply_style();
  void build_chat_font();
  void build_mono_font();
  OptionsChange general_tab(platform::Config& cfg);
  OptionsChange graphics_tab(platform::Config& cfg);
  OptionsChange qol_tab(platform::Config& cfg);

  bool initialised_ = false;
  // The GPU driver in use, and the [Video] Driver value when the Graphics tab was first drawn (a different one now needs a restart).
  std::string active_driver_;
  std::optional<std::string> startup_driver_;
  std::vector<std::string> matcap_names_, grade_names_;
  struct Toast {
    std::string text;
    double born = 0.0;
    double life = 1.8;
  };
  std::vector<Toast> toasts_;
  void draw_toasts();
  std::vector<SettingsTab> tabs_;
  // select_tab_: tab to select on the next frame. geom_dirty_: window moved / resized, saved once the mouse button is up. opts_scale_ /
  // opts_disp_*: UI scale / display size seen by the last options_window frame (0 = closed); a change re-applies the saved size.
  // tab_restored_: the saved tab was applied at the first open. focus_tab_: the tab the bumpers selected, whose first item takes the
  // navigation cursor once it is shown.
  std::string select_tab_;
  std::string focus_tab_;
  BumperTap bumpers_;
  std::string current_tab_ = "General";
  bool geom_dirty_ = false;
  float opts_scale_ = 0.0f;
  float opts_disp_w_ = 0.0f, opts_disp_h_ = 0.0f;
  bool tab_restored_ = false;
  bool tab_changed_ = false;
  // Style scale currently applied (0 = not yet).
  float ui_scale_ = 0.0f;
  bool custom_font_ = false;
  bool chat_font_wanted_ = false, chat_font_built_ = false;
  ImFont* chat_font_ = nullptr;
  bool mono_font_wanted_ = false, mono_font_built_ = false;
  ImFont* mono_font_ = nullptr;
};

}  // namespace oc::render
