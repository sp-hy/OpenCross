// The boot sequence: config -> window -> GPU -> data source (app_source.cpp) -> VFS / mods -> renderer -> audio -> routes -> flow /
// saves -> menus -> field -> battle -> title, then the start state ([Debug] Room / Flow / Battle, the room sweep, or the title with RDE's boot logo).
#include "app/app.h"

#include <algorithm>
#include <chrono>
#include <cstdlib>
#include <future>
#include <string>
#include <string_view>
#include <system_error>

#include "core/log.h"
#include "data/table_rows.h"
#include "game/cheats.h"
#include "game/free_cam.h"
#include "platform/paths.h"
#include "render/imgui_mods_tab.h"
#include "render/imgui_update_tab.h"
#include "render/texture_registry.h"
#include "script/field_host.h"
#include "ui/ps1_font.h"

namespace oc::app {

namespace {

// Uploads ui/background.png from the install; leaves `texture` empty if the file is missing (always on the PS1 discs).
bool load_test_image(const vfs::Vfs& files, render::GpuContext& ctx, render::Texture& texture) {
  if (!files.has_archive("ui")) return false;
  auto bytes = files.read("ui/background.png");
  if (!bytes) {
    log::warn("ui/background.png not found in the install");
    return false;
  }
  render::DecodedImage img;
  if (!render::decode_image(*bytes, img)) return false;
  log::info("ui/background.png: {}x{}", img.width, img.height);
  return texture.create(ctx, img.width, img.height, render::TextureFormat::Rgba8, img.rgba.data(), nullptr, true);
}

// The names of a table's records mods add, for the save's side file (save::RecordNames).
save::RecordNames record_names(std::string table) {
  return {[table](u16 id) { return data::table_rows().name_of(table, id); },
          [table](std::string_view name) -> std::optional<u16> {
            const std::optional<size_t> id = data::table_rows().id_of(table, name);
            return id ? std::optional<u16>(static_cast<u16>(*id)) : std::nullopt;
          }};
}

// The characters mods add: a slot holds them (by name in the side file).
void set_save_characters(const data::GameTables& tables) {
  save::set_character_names(record_names("char"), static_cast<int>(tables.chars().rec.size()));
}

}  // namespace

int App::init(int argc, char** argv) {
  init_config(argc, argv);
  // A controlled run with depth: the field straight into the frame, whose depth image is the one read back.
  const bool want_depth = config.debug_control && config.debug_control_depth && !config.debug_script.empty();
  if (want_depth) {
    config.ps1_res_graphics = false;
    config.render_scale = 1.0f;
    config.msaa = 1;
    config.fullscreen_shader = platform::FullscreenShader::Off;
    config.grade = platform::kBuiltinGrades[0];
  }
  if (!init_window()) return 1;
  if (!init_gpu()) return 1;
  // The player quit on the not-found screen or the version picker: run() ends at once.
  if (!init_source()) return 0;
  init_vfs();
  // The menu's kb_70 face (~190 MB) is read on a worker while the renderer and the other screens start; init_menus finds it parsed.
  std::future<std::shared_ptr<const import::SpriteFont>> menu_font;
  if (files.has_archive("font"))
    menu_font = std::async(std::launch::async, [this] { return ui::font::load(files, ui::font::member(ui::font::kKb, !platform::art_is_hd(config.art_mode))); });
  if (!init_render()) return 1;
  control_depth = want_depth && ctx.enable_depth_readback();
  init_audio();
  if (!init_routes()) return 2;
  init_flow();
  init_saves();
  init_collection();
  init_dialogue_log();
  init_menus();
  init_field();
  init_randomizer();
  init_extras();
  init_disc_prompt();
  init_battle();
  init_oc_achievements();
  init_title();
  init_start_state();
  init_route_state();
  init_control();
  init_debug_tab();
  init_multiplayer();
  return 0;
}

void App::init_config(int argc, char** argv) {
  exe = platform::exe_dir();
  // --config <file>: use another ini (automated runs: tests/routes/*.ini); the log then sits next to it as <name>.log.
  // --profile <dir>: a player ini of its own in that folder (created when missing), with its log, shots and a relative [Paths] SaveDir
  // there; unlike --config it is a normal run (it connects, applies mods, is saved), so a second copy gets its own multiplayer identity.
  config_file = exe / "opencross.ini";
  profile_dir = exe;
  for (int i = 1; i + 1 < argc; ++i) {
    if (std::string_view(argv[i]) == "--config") config_file = std::filesystem::absolute(argv[i + 1]), own_ini = false;
    if (std::string_view(argv[i]) == "--profile") {
      profile_dir = std::filesystem::absolute(argv[i + 1]);
      std::error_code error;
      std::filesystem::create_directories(profile_dir, error);
      config_file = profile_dir / "opencross.ini";
    }
  }
  // The log file: [Debug] Log (Debug tab checkbox, default off) for the player's ini; --config runs (routes) and Debug builds always log.
  log_path = own_ini ? (profile_dir / "opencross.log").string() : std::filesystem::path(config_file).replace_extension(".log").string();
#ifdef NDEBUG
  log_forced = !own_ini;
#else
  log_forced = true;
#endif
  if (own_ini) config.use_player_defaults();
  first_launch = !config.load(config_file);
  // RDE's play-time toggles start every launch off; an older build's ini may still hold them. A --config ini keeps them (tests).
  if (own_ini) config.clear_session_toggles();
  if (log_forced || config.debug_log) log::init(log_path);
  if (first_launch) {
    // A first launch (no ini) opens 16:9 widescreen, 1280 x 720. Only here: the Config member defaults (4:3, 1280 x 960,
    // widescreen off) stay what an existing / --config ini without those keys reads, so route inis keep their frame size.
    config.aspect = "16:9";
    config.width = 1280;
    config.height = 720;
    config.widescreen = true;
    log::info("no opencross.ini, writing defaults");
    save_config();
  }
  // The rule code reads the live [Cheats] set.
  platform::bind_cheats(&config.cheats);
  // A previous Update tab install left <exe>.old behind.
  platform::Updater::cleanup_after_update();

  // Scripted runs stay off the player's Steam account.
  steam_allowed = own_ini && !std::getenv("OC_QUIET");

  // The game data and the save folder are found by init_source, once the window can show the not-found screen.
  // A --config run without its own [Paths] SaveDir found the player's save folder: it never auto-saves into it.
  if (!own_ini && config.save_dir.empty() && config.auto_save) {
    config.auto_save = false;
    log::info("autosave off: a --config run without [Paths] SaveDir");
  }
}

bool App::init_window() {
  if (!window.create("OpenCross", config.width, config.height, static_cast<int>(config.window_mode), config.display)) return false;
  // No ini yet: [Game] Language follows the OS (SDL is initialised by the window now); an existing ini is never overridden.
  if (first_launch) {
    config.language = platform::detect_os_language();
    log::info("first launch: [Game] Language = {} (from the OS locale)", config.language);
    save_config();
  }
  return true;
}

void App::init_vfs() {
  // init_source opened the discs already; an RDE install is opened here.
  if (!game_dir.empty() && !files.open(game_dir)) log::warn("VFS unavailable; running without game data");
  name_tables.init(&files);
  // RDE: cdrom2 overrides cdrom in HD mode.
  files.set_hd_mode(platform::art_is_hd(config.art_mode));
  // Mods: <GameDir>\mods\<name>\... (disc mode: next to opencross.exe), archives and bare .dat files there, resolved once; the overlay
  // follows the art mode (Modded = HD + mods).
  if (data_ready()) {
    {  // a missing <GameDir>\mods is created so players see where mods go (the Mods tab's Rescan finds what they drop in)
      std::error_code ec;
      if (!std::filesystem::exists(files.game_dir() / "mods", ec)) {
        if (std::filesystem::create_directories(files.game_dir() / "mods", ec)) log::info("mods: created {}", (files.game_dir() / "mods").string());
        else log::warn("mods: cannot create {}: {}", (files.game_dir() / "mods").string(), ec.message());
      }
    }
    // [Debug] DraftDir is read only by a controlled run (an editor's unsaved files).
    const bool controlled_run = config.debug_control && !config.debug_script.empty();
    const std::string draft_dir = controlled_run ? config.debug_draft_dir : std::string{};
    mods.scan(files, files.game_dir() / "mods", render::mod_prefs(config), std::filesystem::path(std::u8string(draft_dir.begin(), draft_dir.end())));
    // New folders get their defaults (written with the next save).
    render::store_mod_prefs(config, mods);
    // Scripted and --config runs test the game as shipped: no mod reaches them, also through a later art change, unless [Debug] ScriptMods
    // keeps them (a route testing a mod). The ini's choices stay as they are. A controlled run's draft folder stays on.
    if (!with_mods())
      for (vfs::Mod& mod : mods.mods())
        if (mod.name != vfs::kDraftMod) mod.enabled = false;
    if (with_mods() || has_draft_mod()) mods.apply(files, render::mod_art(config.art_mode));
  }
  // Engine features follow the mods enabled at launch (like game data, a later Mods tab change waits for the next launch). A run without
  // mods has the [Features] lines of its own ini only (a route that tests a feature turns it on there).
  {
    const std::vector<features::ModInput> inputs = with_mods() ? mods.feature_inputs() : std::vector<features::ModInput>{};
    features = features::resolve(inputs, config.features);
    for (const features::Resolved::Issue& issue : features.issues) log::warn("features: '{}': {}", issue.mod, issue.text);
    for (const features::Resolved::Conflict& conflict : features.conflicts)
      log::info("features: [{}] {}: '{}' wins over '{}'", conflict.section, conflict.key, conflict.winner, conflict.loser);
  }
  install_mod_rooms_and_text();
  // Mod variables ([Variables] in mod.ini, each mod's own handles; the name is the variable), from the mods enabled at launch.
  {
    std::vector<game::ModVars::Mod> var_mods;
    for (const vfs::Mod& mod : mods.mods())
      if (mod.enabled && mod.has_manifest && !mod.manifest.variables.empty())
        var_mods.push_back({mod.name, std::map<int, std::string>(mod.manifest.variables.begin(), mod.manifest.variables.end())});
    mod_vars.set(std::move(var_mods));
  }
  // The mods' table rows (tables\<table>.txt) and their own element ids ([Elements]), read when the tables load. A run without mods
  // has only its draft folder enabled.
  data::set_table_mods(&files, data::table_mods_of(mods, files));
  // Texture replacement is always on; a texture mod is switched by its own Mods row. Per-visit dumping is off - the
  // "Dump all textures" button / `occ dump-textures` write the files.
  render::texture_registry::bind(&files);
  render::texture_registry::configure({false, true});
  // Mods tab "Dump all textures": the headless dump on a worker thread, progress polled by the tab.
  render::TextureDumpHooks hooks;
  // `what` holds game::DumpSet bits.
  // The dump opens the RDE install a second time: there is none in disc mode.
  hooks.start = [this](unsigned what) { return !game_dir.empty() && what != 0 && texture_dump_job.start(game_dir, what); };
  hooks.cancel = [this] { texture_dump_job.request_cancel(); };
  hooks.running = [this] { return texture_dump_job.running(); };
  hooks.status = [this] {
    auto& progress = texture_dump_job.progress();
    return progress.phase() + " " + std::to_string(progress.done.load()) + " / " + std::to_string(progress.total.load()) + ", " +
           std::to_string(progress.files.load()) + " files";
  };
  hooks.fraction = [this] {
    auto& progress = texture_dump_job.progress();
    return progress.total ? static_cast<float>(progress.done.load()) / static_cast<float>(progress.total.load()) : 0.0f;
  };
  hooks.summary = [this] { return texture_dump_job.progress().summary(); };
  render::set_texture_dump_hooks(std::move(hooks));
  // The "Export all models" button: every model as glTF into <GameDir>\dump\models, on a worker thread (no RDE install in disc mode).
  render::ModelExportHooks export_hooks;
  export_hooks.start = [this] { return !game_dir.empty() && model_export_job.start(game_dir); };
  export_hooks.cancel = [this] { model_export_job.request_cancel(); };
  export_hooks.running = [this] { return model_export_job.running(); };
  export_hooks.status = [this] {
    auto& progress = model_export_job.progress();
    return progress.phase() + " " + std::to_string(progress.done.load()) + " / " + std::to_string(progress.total.load()) + ", " +
           std::to_string(progress.files.load()) + " files";
  };
  export_hooks.fraction = [this] {
    auto& progress = model_export_job.progress();
    return progress.total ? static_cast<float>(progress.done.load()) / static_cast<float>(progress.total.load()) : 0.0f;
  };
  export_hooks.summary = [this] { return model_export_job.progress().summary(); };
  render::set_model_export_hooks(std::move(export_hooks));
}

bool App::init_gpu() {
  if (!ctx.init(window.handle(), config.vsync, config.gpu_driver)) return false;
  ctx.set_msaa(static_cast<u32>(config.msaa));
  ctx.set_anisotropy(static_cast<u32>(config.anisotropy));
  ctx.set_clear_color(0.08f, 0.09f, 0.14f);
  if (!ui.init(ctx, window.handle())) return false;
  window.set_event_hook(&render::ImGuiLayer::event_hook, &ui);
  return true;
}

bool App::init_render() {
  // The [Shaders] full-screen pass.
  screen_ok = screen_pass.init(ctx);
  if (!screen_ok) log::warn("full-screen shader pass unavailable");
  if (!sprites.init(ctx)) return false;
  if (!meshes.init(ctx)) return false;
  if (!linear.create(ctx, true)) return false;
  if (ctx.driver_fallback()) ui.toast("Graphics backend: " + config.gpu_driver + " unavailable, using " + ctx.driver());
  // The unknown build warning of disc mode, on the first screen.
  if (!source_warning.empty()) ui.toast(source_warning, 8.0);
  load_shader_looks();
  ui.on_restart = [this] { restart_for_update = true; };
  guide.init(platform::local_data_dir() / "guides");
  ui.qol_menu_rows = [this] { opencross_menu_row(); };
  ui.qol_interface_rows = [this] {
    if (guide.settings_rows(config)) ui.mark_changed();
  };
  ui.qol_feature_rows = [this] { draw_menu_features(features::Menu::Qol); };
  ui.add_tab("Mods", [this] {
    bool settings_dirty = false;
    if (render::draw_mods_tab(config, mods, files, &settings_dirty)) {
      ui.mark_changed();
      mods_dirty = true;
    } else if (settings_dirty) {
      // The dump category checkboxes and the feature settings: save the ini only.
      ui.mark_changed();
    }
    // The randomizer follows its settings at once.
    if (settings_dirty) update_randomizer();
  }, 30);
  ui.add_tab("Cheats", [this] {
    if (game::draw_cheats_tab(config)) ui.mark_changed();
  }, 40);
  // The Update tab: GitHub release check / install. "Restart now" leaves the loop, then starts the new exe. The label is highlighted while
  // a newer release waits.
  ui.add_tab("Update", [this] { render::draw_update_tab(updater, &restart_for_update); }, 80, [this] { return render::update_pending(updater); });
  // The launch update check runs on the updater's worker; run() toasts its answer. Scripted runs stay offline.
  if (steam_allowed && config.debug_script.empty()) {
    updater.check();
    update_notice_pending = true;
  }

  if (load_test_image(files, ctx, background)) background_set = render::TexRef(background, linear);
  if (nearest.create(ctx, false) && field_rt.create(ctx, static_cast<u32>(render::kLayerW), static_cast<u32>(render::kFieldRows)))
    field_rt_set = field_rt.ref(nearest);
  return true;
}

// A mod's shaders/matcaps/<name>.png and shaders/luts/<name>.png, in mod priority order (the first mod with a name wins; the built-in names
// cannot be replaced). Like a mod's features they do not follow "load on"; a run without mods adds none.
void App::load_shader_looks() {
  meshes.clear_added_matcaps();
  if (screen_ok) screen_pass.clear_luts();
  std::vector<std::string> matcaps(std::begin(platform::kBuiltinMatcaps), std::end(platform::kBuiltinMatcaps));
  std::vector<std::string> grades(std::begin(platform::kBuiltinGrades), std::end(platform::kBuiltinGrades));
  if (with_mods())
    for (const vfs::Mod& mod : mods.mods()) {
      if (!mod.enabled) continue;
      for (const vfs::ModFile& file : mod.shaders) {
        const bool is_lut = file.target.starts_with("luts/");
        const std::string name = file.target.substr(file.target.find('/') + 1);
        std::vector<std::string>& names = is_lut ? grades : matcaps;
        if (std::find(names.begin(), names.end(), name) != names.end()) continue;
        const auto bytes = files.read_mod_file({file.file, file.member});
        render::DecodedImage image;
        const bool decoded = bytes && render::decode_image(*bytes, image);
        const bool added = decoded && (is_lut ? screen_ok && screen_pass.add_lut(name, image.width, image.height, image.rgba.data())
                                              : meshes.add_matcap(name, image.width, image.height, image.rgba.data()));
        if (!added) {
          log::warn("mods: '{}' {}: not a usable {} (a LUT is N*N x N pixels)", mod.name, file.rel, is_lut ? "LUT" : "matcap");
          continue;
        }
        names.push_back(name);
      }
    }
  ui.set_shader_looks(std::move(matcaps), std::move(grades));
}

void App::init_audio() {
  if (!import::parse_lang(config.language, lang)) log::warn("unknown [Game] Language '{}', using en", config.language);
  sweeping = config.debug_sweep_ticks > 0;

  // BGM mixer (RDE gain formula with the config percentages as bus gains), the AKAO sound-effect bank (field C6 / FE 22, menus,
  // battle) and the AKAO sequencer for [Audio] BgmSource=original.
  // Voice lines: searched in the enabled mods' voices folders, priority order.
  voice_player = std::make_unique<audio::VoicePlayer>(mixer);
  audio::VoicePlayer::set_instance(voice_player.get());
  voice_player->set_search([this] {
    std::vector<std::filesystem::path> roots;
    for (const vfs::Mod& mod : mods.mods())
      if (mod.enabled) roots.push_back(mod.root.empty() ? mod.source : mod.root);
    return roots;
  });
  voice_player->set_packed_lookup([this](const std::filesystem::path& path) -> audio::VoicePlayer::PackedLine {
    const auto line = mods.packed_voice(path);
    if (!line) return {};
    return [this, file = *line] { return files.read_mod_file(file); };
  });
  apply_audio_config();
  if (data_ready()) mixer.set_vfs(&files);
  sfx_ok = data_ready() && !sweeping && sfx_bank.load(files);
  if (!sfx_ok && !sweeping) log::warn("audio: effect00.dat / wave0000.dat unavailable; sound effects are only logged");
  if (sfx_ok) mixer.set_sfx_bank(&sfx_bank);
  sfx_sink = sfx_ok ? static_cast<audio::Sfx*>(&akao_sfx) : static_cast<audio::Sfx*>(&log_sfx);
  ui_sfx = [this](int id) {
    // Menu sounds use the menus' mask; a new sound cuts the last one.
    if (sfx_ok) akao_sfx.play_menu(id);
  };
  // Scripted runs stay silent, unless OC_ROUTE_AUDIO asks for the live device (OC_QUIET keeps it at zero gain).
  if (!sweeping && (config.debug_script.empty() || std::getenv("OC_ROUTE_AUDIO")) && !mixer.open_device()) log::warn("audio: no output device, running silent");
  // OC_AUDIO_DUMP captures the mix of a scripted run, rendered per game tick (Mixer::capture_tick).
  if (const char* dump = std::getenv("OC_AUDIO_DUMP"); dump && *dump && !mixer.device_open())
    mixer.start_capture(dump);
}

// [Debug] Script / Record / Replay: scripted or recorded input instead of the keyboard.
bool App::init_routes() {
  routing = !config.debug_script.empty();
  replaying = !routing && !config.debug_replay.empty();
  shots_dir = config_file.parent_path() / "shots";
  if (routing) {
    std::string err;
    if (!route.load(config.debug_script, &err)) {
      log::error("[Debug] Script: {}", err);
      return false;
    }
    log::info("route: {} commands from {}", route.line_count(), config.debug_script);
    std::filesystem::create_directories(shots_dir);
  }
  if (replaying) {
    std::string err;
    if (!replayer.load(config.debug_replay, &err)) {
      log::error("[Debug] Replay: {}", err);
      return false;
    }
    config.debug_room = replayer.room();
    config.debug_entrance = replayer.entrance();
    log::info("replay: {} frames from {}", replayer.frames(), config.debug_replay);
  }

  // How the session starts: the title (default), a flow screen, or straight into a field room ([Debug] Room / Flow).
  {
    std::string fl = config.debug_flow;
    if (fl.empty()) fl = config.debug_room.empty() && !sweeping && !replaying && config.debug_battle < 0 ? "title" : "field";
    if (!game::parse_flow_start(fl, flow_start, flow_enabled)) log::warn("unknown [Debug] Flow '{}', starting at the title", fl);
    if (sweeping || replaying || config.debug_battle >= 0) flow_enabled = false;
  }
  dev_room = config.debug_room.empty() ? "alu_a01f" : config.debug_room;
  if (!replaying && !config.debug_record.empty() && recorder.open(config.debug_record, dev_room, config.debug_entrance))
    log::info("recording input to {}", config.debug_record);
  return true;
}

void App::init_flow() {
  if (data_ready() && !sweeping) tables_ok = tables.load(files);
  if (tables_ok) set_save_characters(tables);

  if (tables_ok) {
    flow_ready = flow.init(ctx, files, sprites, &tables, lang, &mixer);
    if (flow_ready) {
      flow.machine().set_seed(config.debug_seed);
      flow.set_art_mode(platform::art_is_hd(config.art_mode) ? ui::ArtMode::Hd : ui::ArtMode::Original);
      flow.set_sfx(ui_sfx);
      flow.set_load_sfx([this](int id, u32 mask) {
        if (sfx_ok) akao_sfx.play_menu(id, mask);
      });
      // The press-start chime: each sound on its own field sound slot (centre pan, full volume), so none cuts another.
      flow.title().set_layered_sfx([this](int id, int layer) {
        if (sfx_ok) akao_sfx.play_field(0x100 + id, 127, 64, 1u << (layer + 8));
      });
      // The title room's script plays no song (the title FMV carries the audio).
      flow.set_title_song(-1);
    } else {
      log::warn("game flow unavailable (title / name entry / continue)");
      flow_enabled = false;
    }
  } else {
    flow_enabled = false;
  }
}

// The save file for Continue and the menu's Save screen. The first write keeps a one-time backup next to it.
void App::init_saves() {
  save_path = save_dir.empty() ? std::filesystem::path() : save_dir / config.save_file;
  if (!save_path.empty() && !sweeping) {
    // RDE's boot: the Steam\<id> folder is created, then each card member that is missing or not 0x20000 bytes is formatted and
    // written, which creates save.dat with memcard1.mcr + memcard2.mcr on the first launch. A save.dat that does not open is left
    // alone (RDE's zip_open fails on it too).
    std::error_code ec;
    try {
      if (std::filesystem::exists(save_path, ec)) {
        save_dat = save::SaveDat::load(save_path);
        have_save_dat = true;
        log::info("save: {}", save_path.string());
        if (save_dat.ensure_cards()) {
          save_dat.save(save_path);
          log::info("save: formatted a missing memory card in {}", save_path.string());
        }
      } else {
        std::filesystem::create_directories(save_dir, ec);
        save_dat = save::SaveDat::create_empty();
        save_dat.save(save_path);
        have_save_dat = true;
        log::info("save: created {} (two formatted memory cards, as RDE's first boot)", save_path.string());
      }
    } catch (const std::exception& error) {
      log::warn("save {}: {}", save_path.string(), error.what());
    }
  }
  if (have_save_dat) {
    // The OpenCross page lives next to its save file: "OpenCross" for save.dat, "<name>_OpenCross" for another [Paths] SaveFile.
    const std::string stem = save_path.stem().string();
    oc_saves.set_dir(save_path.parent_path() / (stem == "save" ? std::string("OpenCross") : stem + "_OpenCross"));
    // Element ids past 511, item ids past 255 and key items past 64 (a mod's records) go into side files there, for every slot write
    // (save::set_wide_store).
    save::set_wide_store(oc_saves.dir() / "wide");
    // ... with the names of the records mods add, so a save keeps them when the mods change.
    save::set_element_names(record_names("pgdat"));
    save::set_item_names(record_names("waa"));
    save::set_key_item_names(record_names("keyitem"));
    oc_saves.load();
  }
  if (flow_ready && have_save_dat) flow.set_save_dat(&save_dat, &oc_saves);
  // ext_save.dat: every slot write (Save menu, auto-save) also stores the language, the battle counter and the custom character
  // names; a load (GameFlow::tick_fade) restores them for RDE-compatible saves.
  ext_host.language = static_cast<u32>(lang);
  if (flow_ready) ext_host.names = &flow.machine().custom_names();
  // OpenCross saves keep the mod room by name (ids are each mod's own).
  ext_host.room = [this] { return world.mod_room(); };
  save_dat.set_ext_host(&ext_host);
  oc_saves.set_ext_host(&ext_host);
}

ui::DescriptionOptions App::description_options() const {
  return {features.enabled(features::kDetailedDescriptions) && !platform::disc_mode(), features.value(features::kDetailedDescriptions, "StatusChance") != 0,
          features.value(features::kDetailedDescriptions, "ConsumIcon") != 0, features.value(features::kDetailedDescriptions, "SmallText") != 0};
}

void App::init_menus() {
  if (!flow_ready) return;
  const ui::ArtMode art = platform::art_is_hd(config.art_mode) ? ui::ArtMode::Hd : ui::ArtMode::Original;
  if (menu_text.init(ctx, sprites)) {
    menu_ok = menu.init(ctx, files, sprites, menu_text, tables, lang);
    if (menu_ok) {
      // A rotating 3D member on the Status screen, the creature of the Bestiary page.
      menu.set_model_view(&status_model);
      menu.set_enemy_view(&enemy_models);
      spell_preview.configure(ctx, files, sprites, meshes, tables);
      spell_preview.set_art_mode(platform::art_is_hd(config.art_mode), false);
      spell_preview.set_language(lang);
      menu.set_spell_view(&spell_preview);
      menu.set_collection(&collection);
      menu.set_rules(&flow.machine().rules());
      menu.set_custom_names(&flow.machine().custom_names());
      menu.set_saved_name_lookup([this](const save::SaveSlot& data, const std::map<int, std::u32string>& ext_names, int id) { return flow.saved_name(data, ext_names, id); });
      menu.set_preview_name_lookup([this](const save::SaveSlot& data) { return flow.preview_name(data); });
      menu.set_mode(art);
      menu.set_portrait_set(config.portraits);
      menu.set_description_options(description_options());
      menu.set_sfx(ui_sfx);
      menu.set_sfx_layer([this](int id, u32 mask) {
        if (sfx_ok) akao_sfx.play_menu(id, mask);
      });
      if (have_save_dat) {
        std::filesystem::path bak = save_path;
        bak += ".ocbak";
        std::error_code ec;
        if (!std::filesystem::exists(bak, ec)) std::filesystem::copy_file(save_path, bak, ec);
        menu.set_save_target(&save_dat, save_path, &oc_saves);
      }
      menu.set_quick_save_slot(features.enabled(features::kQuickSave));
      flow.set_quick_save_slot(features.enabled(features::kQuickSave));
    }
    shop_ok = shop.init(ctx, files, sprites, menu_text, tables, lang);
    if (shop_ok) {
      shop.set_rules(&flow.machine().rules());
      shop.set_custom_names(&flow.machine().custom_names());
      shop.set_mode(art);
      shop.set_description_options(description_options());
      shop.set_sfx(ui_sfx);
    }
    key_popup_ok = key_popup.init(ctx, files, sprites, menu_text);
    dialogue_log_view_ok = dialogue_log_view.init(ctx, files, sprites);
    dialogue_log_view.set_log(&dialogue_log);
    if (menu_ok && dialogue_log_view_ok) menu.set_dialogue_log_view(&dialogue_log_view);
    // The Options pages' changes go to the ini at once.
    if (menu_ok)
      menu.set_oc_options_host(
          [this](const ui::MainMenu::OcOptions& options) {
            config.records_hints = options.records_hints;
            config.records_show_all = options.records_show_all;
            config.extras_unlock_all = options.extras_unlock_all;
            config.achievements = options.achievements;
            config.hide_achievement_notices = options.hide_achievement_notices;
            log::info("menu options: RecordsHints {}, RecordsShowAll {}, ExtrasUnlockAll {}, Achievements {}, HideAchievementNotices {}",
                      platform::kRecordsHintNames[std::clamp(options.records_hints, 0, 2)], options.records_show_all ? 1 : 0,
                      options.extras_unlock_all ? 1 : 0, options.achievements ? 1 : 0, options.hide_achievement_notices ? 1 : 0);
            save_config();
          },
          [this] { reset_collection(); });
    // RDE pause screen (Start / P): colour filter + PAUSE bar + Vibration / World Names rows.
    pause_ok = pause_screen.init(ctx, files, sprites, menu_text);
    retry_prompt.init(ctx, files, sprites);
    feature_icons_ok = feature_icons.init(ctx, files, sprites, menu_text);
    world_name_ok = world_name.init(ctx, files, sprites);
    // The Tele-Porter's "Current Party" screen.
    party_ok = party_screen.init(ctx, files, sprites, menu_text, lang);
    if (party_ok) {
      party_screen.set_portrait_set(config.portraits);
      party_screen.set_custom_names(&flow.machine().custom_names());
    }
    // The Grand Slam monster picker: its frames are the room's background group 1.
    monster_picker_ok = monster_picker.init(ctx, files, sprites, menu_text, lang);
    if (monster_picker_ok) {
      monster_picker.set_model_view(&picker_models);
      monster_picker.set_backdrop([this](render::SpriteBatch& batch, float vw, float vh) { world.draw_room(batch, vw, vh); });
    }
  }
  if (!menu_ok || !shop_ok) log::warn("menu {} / shop {} unavailable", menu_ok ? "ok" : "failed", shop_ok ? "ok" : "failed");
}

void App::init_field() {
  if (!data_ready() || !world.init(files, ctx, sprites, meshes, lang)) return;
  world.set_mod_rooms(&mod_rooms);
  // The VFS reads the disc the field puts in the drive (FE 65, the map transitions' disc check, a loaded save, a debug warp).
  world.set_on_disc_change([this](int disc) { disc_changed(disc); });
  world.set_mod_vars(&mod_vars);
  // No pickup panel: the room script shows its own "received" message window; only logged here.
  world.set_on_key_item([this](int item) {
    const std::string name = item < static_cast<int>(tables.key_item_names.size()) ? tables.key_item_names[static_cast<size_t>(item)] : std::string("?");
    log::info("key item {} obtained: {}", item, name);
  });
  world.set_on_item_given([this](int id) {
    achievements.item_given(id, world.vm().var(script::var::kMapId));
    oc_achievements.item_given(id);
    if (randomizer_settings.enabled() && randomizer_pools) log::info("randomizer: the field gave {} ({:#x})", randomizer_pools->thing_name(id), id);
  });
  world.set_on_var_bit_set([this](u32 bit_ref) { achievements.var_bit_set(bit_ref, world.vm().var(script::var::kMapId)); });
  world.set_art_mode(platform::art_is_hd(config.art_mode));
  world.set_portrait_set(config.portraits);
  if (!sweeping) world.set_audio(&mixer, sfx_sink);
  world.set_effects_gpu(!sweeping);
  // [Debug] Seed = 0: the field script RNG (RAND, e.g. the title's `RAND & 3` scene pick) takes a clock seed like the PS1's
  // rand() state, which depends on the frames elapsed before the call; a set seed keeps routes reproducible.
  world.set_seed(config.debug_seed ? config.debug_seed
                                   : static_cast<u32>(std::chrono::steady_clock::now().time_since_epoch().count() & 0x7FFFFFFF) | 1u);
  world.set_bgm_remastered(config.bgm_source != "original");
  game::FieldDebug dbg;
  dbg.auto_walk = config.debug_autowalk;
  dbg.action_tick = config.debug_action_tick;
  dbg.target = config.debug_auto_target;
  dbg.auto_confirm = config.debug_auto_confirm;
  dbg.teleport = config.debug_auto_teleport;
  dbg.show_message = config.debug_show_message;
  dbg.show_choice = config.debug_show_choice;
  dbg.show_choice_first = config.debug_show_choice_first;
  dbg.show_face = config.debug_show_face;
  dbg.show_flags = config.debug_show_flags;
  world.set_debug(dbg);
  world.set_tele_porter_anywhere(features::tele_porter_anywhere(features));
  if (flow_ready) {
    world.set_game_state(&flow.game_state());
    world.set_custom_names(&flow.machine().custom_names());
    world.set_name_store([this](int char_id, std::u32string name) { flow.machine().set_custom_name(char_id, std::move(name)); });
    if (const ui::GameFontCodec* codec = flow.machine().codec())
      world.set_record_decoder([codec](ByteSpan record) { return codec->unpack_record(record); });
  }
  world_ok = true;
}

// [Debug] Battle=<scene>: start straight in a battle (development view) instead of the field.
void App::init_battle() {
  if (data_ready() && !sweeping && (config.debug_battle >= 0 || world_ok)) {
    if (!tables_ok && (tables_ok = tables.load(files))) set_save_characters(tables);
    battle_ready = tables_ok && battle.init(ctx, files, sprites, meshes, tables, &mixer);
    if (battle_ready) {
      battle.set_art_mode(platform::art_is_hd(config.art_mode));
      battle.set_bgm_remastered(config.bgm_source != "original");
      battle.set_auto(config.debug_battle_auto);
      battle.set_language(lang);
      battle.set_description_options(description_options());
      battle.set_enemy_defeated_query([this](int monster_id) { return collection.enemy_defeated(monster_id); });
    } else {
      log::warn("battle view unavailable; field encounters will be skipped");
    }
    if (config.debug_battle >= 0) {
      // The standalone battle's start options, kept for every start (a controlled run's restarts play the same fight).
      game::BattleView::StartOptions options;
      battle.set_showcase(config.debug_showcase);
      // [Debug] Seed makes the standalone fight repeatable unless the environment already pins OC_BATTLE_SEED; a controlled run is
      // always seeded (seed 1 when Seed is 0), so its restarts play the same fight.
      const u32 seed = config.debug_seed ? config.debug_seed : config.debug_control && routing ? 1u : 0u;
      if (seed && !std::getenv("OC_BATTLE_SEED")) _putenv_s("OC_BATTLE_SEED", std::to_string(seed).c_str());
      debug_battle_options = options;
      battle_ok = battle_ready && start_debug_battle();
      if (battle_ok && config.debug_showcase) {
        // Front-on overview of the line-up (the characters face -x).
        game::free_cam().set_on(true);
        game::free_cam().init_from({-15000.0f, 3500.0f, 0.0f}, {0.0f, 600.0f, 0.0f});
      }
      if (!battle_ok) log::warn("[Debug] Battle={}: could not start", config.debug_battle);
    }
  }
  // Post-battle results screen: shown by the host after a won, fled or script-ended (code 5+) battle, before the rewards are written back and the field resumes.
  if (battle_ready) {
    results_ok = results.init(ctx, files, sprites, tables, lang);
    if (results_ok) {
      results.set_art_mode(platform::art_is_hd(config.art_mode));
      results.set_portrait_set(config.portraits);
      results.set_sfx(ui_sfx);
      results.set_on_exit([this] { battle.stop_music(); });
      results.set_auto(config.debug_battle_auto);
      battle.set_external_results(true);
    } else {
      log::warn("battle results screen unavailable; the battle view shows its own panel");
    }
  }
}

// The standalone battle: the scene of [Debug] Battle, the party of BattleParty (character ids; the battle's default party when empty) on
// the battlefield of BattleField (else ShowcaseStage, else the scene's own).
bool App::start_debug_battle() {
  std::vector<battle::PartyMember> party;
  for (size_t at = 0; at < config.debug_battle_party.size() && party.size() < 3;) {
    const size_t comma = config.debug_battle_party.find(',', at);
    const std::string id = config.debug_battle_party.substr(at, comma == std::string::npos ? std::string::npos : comma - at);
    if (!id.empty()) party.push_back(battle::make_party_member(tables, std::atoi(id.c_str()), 0, "char"));
    if (comma == std::string::npos) break;
    at = comma + 1;
  }
  game::BattleView::StartOptions options = debug_battle_options;
  options.battlefield = config.debug_battle_field >= 0 ? config.debug_battle_field : config.debug_showcase_stage;
  options.intro_live = config.debug_battle_intro_live;
  results_shown = false;
  return battle.start(config.debug_battle, std::move(party), options);
}

void App::init_title() {
  if (flow_ready) flow.set_title_scene(world_ok && config.debug_battle < 0 && !sweeping);
  // The title room's underwater 3D scene: D3 PLAY_EFFECT "tit0".."tit3" are sequences of the global title.prd.
  if (flow_ready && world_ok && data_ready() && config.debug_battle < 0 && !sweeping && title_bd.init(files, ctx, sprites, meshes)) {
    world.set_effect_tap([this](script::NamedOp op, std::string_view effect_name) {
      if (world.room_name() != game::kTitleRoom) return false;
      if (op == script::NamedOp::PlayEffect && effect_name.size() == 4 && effect_name.compare(0, 3, "tit") == 0) {
        ++title_plays;
        title_seq = std::string(effect_name);
        return title_bd.play(effect_name);
      }
      return false;
    });
  }
}

void App::init_start_state() {
  if (world_ok && config.debug_battle < 0) {
    if (flow_ready) {
      // The hero's default name in the game's language (the disc's own on the PS1 discs).
      std::u32string hero = name_tables.default_name(0, lang);
      if (hero.empty()) hero = U"Serge";
      if (!flow_enabled) flow.machine().new_game(hero, false);
      else if (*flow_start == game::FlowState::Opening) flow.machine().new_game(hero);
      world.set_game_state(&flow.game_state());
    }
    if (sweeping) {
      world.load_room(dev_room, 0);
      // OC_SWEEP_ROOMS=a,b,c: sweep only those rooms; OC_SWEEP_FROM=<room>: start at that room; OC_SWEEP_COUNT=n: stop after n rooms
      // (softlock hunting on a few rooms).
      sweep_rooms = world.room_list();
      if (const char* only = std::getenv("OC_SWEEP_ROOMS"); only && *only) {
        std::vector<std::string> keep;
        const std::string list = std::string(",") + only + ",";
        for (const auto& room : sweep_rooms)
          if (list.find("," + room + ",") != std::string::npos) keep.push_back(room);
        sweep_rooms = std::move(keep);
      }
      if (const char* from = std::getenv("OC_SWEEP_FROM"); from && *from) {
        const auto it = std::find(sweep_rooms.begin(), sweep_rooms.end(), std::string(from));
        if (it != sweep_rooms.end()) sweep_first = static_cast<size_t>(it - sweep_rooms.begin());
      }
      if (!sweep_rooms.empty()) world.load_room(sweep_rooms[sweep_first], 0);
    } else if (!flow_enabled || !flow_ready) {
      if (flow_ready) flow.machine().start(game::FlowState::Field);
      world.reset_for_new_game();
      world.select_disc_for_room(dev_room);
      world_ok = world.load_room(dev_room, config.debug_entrance);
    } else if (*flow_start == game::FlowState::Opening) {
      world.reset_for_new_game();
      flow.start(game::FlowState::Opening);
      world_ok = world.load_room(game::kNewGameRoom, game::kNewGameParam);
    } else {
      flow.start(*flow_start);
      // RDE's boot logo: a fresh boot to the title shows ui/logo.png before the core runs at all. Not for scripted
      // routes / replays / [Debug] Screenshot runs (their tick counts start at the title).
      if (*flow_start == game::FlowState::Title && !routing && !replaying && !config.debug_screenshot) flow.begin_boot_logo();
    }
  }

  screenshot_pending = config.debug_screenshot;
  screenshot_tick = config.debug_screenshot_tick >= 0
                        ? static_cast<u64>(config.debug_screenshot_tick)
                        : (config.debug_autowalk ? static_cast<u64>(config.debug_action_tick + 90) : 40u);
  screenshot_name = config.debug_autowalk ? "screenshot_dialogue.png" : "screenshot.png";
  sweep_idx = sweep_first;
}

// Mod rooms ([Rooms] in mod.ini, each mod's own ids) and the mods' text rows (text\<member>), from the enabled mods: at launch, and
// again when a controlled run reads the mods again (Control `reload`, a plan with another DraftDir), so an editor's draft text plays.
void App::install_mod_rooms_and_text() {
  std::vector<game::ModRooms::Mod> room_mods;
  std::map<std::string, std::string> owners;
  std::vector<import::TextMod> text_mods;
  for (const vfs::Mod& mod : mods.mods()) {
    if (!(with_mods() || mod.name == vfs::kDraftMod) || !mod.enabled) continue;
    if (mod.has_manifest && !mod.manifest.rooms.empty())
      room_mods.push_back({mod.name, std::map<int, std::string>(mod.manifest.rooms.begin(), mod.manifest.rooms.end())});
    // The mod whose room script runs owns the room: its ids are the ones that script uses (the first mod in the list wins a file). The
    // draft folder (a controlled run's DraftDir: an editor's copy of a mod's room) owns none: the room keeps the owner its mod gives it,
    // so the script's mod-local ids (characters, variables, rooms) mean what they mean in the game.
    if (mod.name == vfs::kDraftMod) continue;
    for (const std::vector<vfs::ModFile>* list : {&mod.data, &mod.files})
      for (const vfs::ModFile& file : *list)
        if (file.target.starts_with("cdrom/map/mapbin/") && file.target.ends_with(".bin"))
          owners.try_emplace(file.target.substr(17, file.target.size() - 21), mod.name);
  }
  mod_rooms.set(std::move(room_mods), std::move(owners));
  for (const vfs::Mod& mod : mods.mods()) {
    if (!(with_mods() || mod.name == vfs::kDraftMod) || !mod.enabled || mod.text.empty()) continue;
    import::TextMod text{mod.name, {}, {}};
    for (const vfs::ModFile& file : mod.text)
      text.files[file.target] = [this, source = vfs::OverlayFile{file.file, file.member}] { return files.read_mod_file(source); };
    if (const std::map<int, std::string>* rooms = mod_rooms.rooms_of(mod.name))
      for (const auto& [id, stem] : *rooms) text.rooms[id] = mod_rooms.internal_id(stem);
    // The draft folder (a controlled run's DraftDir: an editor's unsaved dialog) has no [Rooms]: its rows name a mod room by the id
    // the room's own mod gives it.
    if (mod.name == vfs::kDraftMod)
      for (const vfs::Mod& other : mods.mods())
        if (other.enabled && other.name != mod.name)
          if (const std::map<int, std::string>* rooms = mod_rooms.rooms_of(other.name))
            for (const auto& [id, stem] : *rooms) text.rooms.try_emplace(id, mod_rooms.internal_id(stem));
    log::info("mods: '{}' text rows for {} member(s)", mod.name, text.files.size());
    text_mods.push_back(std::move(text));
  }
  import::set_text_mods(std::move(text_mods));
  // The mods' own ids for their text, once the tables are loaded (a controlled run's reload); at launch the tables' load gives them.
  if (const std::vector<data::TableMod>* table_mods = data::table_mods(files); table_mods && tables_ok)
    data::set_text_mod_ids_of(data::table_rows(), *table_mods);
}

}  // namespace oc::app
