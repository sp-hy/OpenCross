#include "vfs/mods.h"

#include <algorithm>
#include <array>
#include <cctype>
#include <atomic>
#include <fstream>
#include <map>
#include <mutex>
#include <set>
#include <unordered_map>

#include "core/log.h"
#include "vfs/mod_archive.h"
#include "vfs/vfs.h"

namespace oc::vfs {

namespace {

namespace fs = std::filesystem;

// Shipped archives a mod can replace members of. cdrom2 members are addressed as cdrom/ (the path every caller reads).
constexpr std::array<const char*, 7> kArchives = {"cdrom", "cdrom2", "hd", "lang", "font", "ui", "movie"};

std::string u8(const fs::path& path) {
  const std::u8string text = path.generic_u8string();
  return std::string(text.begin(), text.end());
}

std::string lower(std::string text) {
  for (char& ch : text) ch = static_cast<char>(std::tolower(static_cast<unsigned char>(ch)));
  return text;
}

std::vector<std::string> split(std::string_view path) {
  std::vector<std::string> out;
  size_t start = 0;
  while (start <= path.size()) {
    size_t slash = path.find('/', start);
    if (slash == std::string_view::npos) slash = path.size();
    if (slash > start) out.emplace_back(path.substr(start, slash - start));
    start = slash + 1;
  }
  return out;
}

bool is_zip(const fs::path& file) {
  std::ifstream in(file, std::ios::binary);
  char sig[4] = {};
  in.read(sig, 4);
  return in.gcount() == 4 && sig[0] == 'P' && sig[1] == 'K' && sig[2] == 3 && sig[3] == 4;
}

// Shipped member paths by lower-case file name: `by_name` maps a file name to the component lists of the logical paths carrying it,
// `archives` holds the archive names present in data\ as ZIPs.
struct Index {
  std::unordered_map<std::string, std::vector<std::vector<std::string>>> by_name;
  std::set<std::string> archives;
  // Every folder that holds a shipped member, at any depth ("cdrom/battle", "cdrom/battle/monster/komodo", ...).
  std::set<std::string> folders;
};

Index build_index(const Vfs& vfs) {
  Index idx;
  std::set<std::string> seen;
  for (const char* arc : kArchives) {
    const std::vector<std::string> names = vfs.list(arc);
    if (!names.empty()) idx.archives.insert(arc);
    const std::string prefix = std::string(arc) == "cdrom2" ? "cdrom" : arc;
    for (const std::string& name : names) {
      std::string logical = prefix + "/" + normalise_path(name);
      const bool is_directory = logical.back() == '/';
      if (is_directory) continue;
      if (!seen.insert(logical).second) continue;
      for (size_t slash = logical.find('/'); slash != std::string::npos; slash = logical.find('/', slash + 1))
        idx.folders.insert(logical.substr(0, slash));
      std::vector<std::string> comps = split(logical);
      idx.by_name[comps.back()].push_back(std::move(comps));
    }
  }
  // Without hd.dat (the PS1 discs) a mod's chip2 is still a room's background: every room the game names has its chip2 name.
  if (!idx.archives.contains("hd")) {
    std::vector<std::vector<std::string>> chip2s;
    for (const auto& [name, paths] : idx.by_name) {
      if (!name.ends_with(".bin")) continue;
      for (const std::vector<std::string>& comps : paths)
        if (comps.size() == 4 && comps[0] == "cdrom" && comps[1] == "map" && comps[2] == "mapbin")
          chip2s.push_back({"hd", "map", "mapbin", name.substr(0, name.size() - 4) + ".chip2"});
    }
    if (!chip2s.empty()) idx.folders.insert({"hd", "hd/map", "hd/map/mapbin"});
    for (std::vector<std::string>& comps : chip2s) idx.by_name[comps.back()].push_back(std::move(comps));
  }
  return idx;
}

std::string join(const std::vector<std::string>& comps) {
  std::string joined;
  for (const std::string& comp : comps) {
    if (!joined.empty()) joined += '/';
    joined += comp;
  }
  return joined;
}

// Resolves one mod file. Returns 0 = unmatched, 1 = matched (target set), 2 = ambiguous.
int resolve(const Index& idx, const std::vector<std::string>& rel, std::string& target) {
  auto it = idx.by_name.find(rel.back());
  if (it == idx.by_name.end()) return 0;
  size_t best = 0, count = 0;
  const std::vector<std::string>* winner = nullptr;
  for (const std::vector<std::string>& cand : it->second) {
    size_t k = 0;
    while (k < rel.size() && k < cand.size() && rel[rel.size() - 1 - k] == cand[cand.size() - 1 - k]) ++k;
    if (k > best) {
      best = k;
      count = 1;
      winner = &cand;
    } else if (k == best) {
      ++count;
    }
  }
  if (!winner) return 0;
  if (count > 1) return 2;
  target = join(*winner);
  return 1;
}

// Whether the game ships any member in the folder that holds `path`.
bool in_shipped_folder(const Index& idx, const std::string& path) {
  const size_t slash = path.rfind('/');
  return slash != std::string::npos && idx.folders.contains(path.substr(0, slash));
}

// A path spelled below an archive folder (`spelled`, from added_target) that the one member of its name contradicts: a folder it names
// below the archive is not among the member's folders in that order (fieldobj/player/dario/dario.obj against the game's
// battle/monster/dario/dario.obj). Such a file is a new member, not that member's replacement; a path that only leaves folders out
// (cdrom/alu_a01f.bin, cdrom/map/alu_a01f.bin for cdrom/map/mapbin/alu_a01f.bin) still matches. The archive folders themselves are not
// compared (a member is found in any archive, as before).
bool contradicts(const std::string& spelled, const std::string& member) {
  const std::vector<std::string> mine = split(spelled), theirs = split(member);
  size_t at = 1;
  for (size_t k = 1; k + 1 < mine.size(); ++k) {
    while (at + 1 < theirs.size() && theirs[at] != mine[k]) ++at;
    if (at + 1 >= theirs.size()) return true;
    ++at;
  }
  return false;
}

// A file that matches no shipped member is a new member when its path names an archive: the first folder called after one (cdrom2 as
// cdrom) starts the target; with none, `root` (the archive the mod folder is called after, or "") does.
bool added_target(const Index& idx, const std::vector<std::string>& rel, std::string_view root, std::string& target) {
  const auto prefix = [](std::string_view arc) { return std::string(arc == "cdrom2" ? "cdrom" : arc); };
  for (size_t i = 0; i + 1 < rel.size(); ++i) {
    if (!idx.archives.contains(rel[i])) continue;
    target = prefix(rel[i]);
    for (size_t k = i + 1; k < rel.size(); ++k) target += "/" + rel[k];
    return true;
  }
  if (root.empty()) return false;
  target = prefix(root) + "/" + join(rel);
  return true;
}

// "[wrapper/]textures/<category>/..." (lower-case components) with a known category -> the canonical texture path.
bool texture_target(const std::vector<std::string>& rel, std::string& target) {
  for (size_t i = 0; i + 2 < rel.size(); ++i) {
    if (rel[i] != "textures") continue;
    const bool known =
        std::any_of(std::begin(kTextureCategories), std::end(kTextureCategories), [&](const char* category) { return rel[i + 1] == category; });
    if (!known) continue;
    target.clear();
    for (size_t k = i + 1; k < rel.size(); ++k) target += (k > i + 1 ? "/" : "") + rel[k];
    return true;
  }
  return false;
}

// "[wrapper/]models/<classic|hd>/<member stem>.glb" (lower-case components) -> "<classic|hd>/<member stem>".
bool model_target(const std::vector<std::string>& rel, std::string& target) {
  if (rel.empty() || rel.back().size() <= 4 || !rel.back().ends_with(".glb")) return false;
  for (size_t i = 0; i + 2 < rel.size(); ++i) {
    if (rel[i] != "models" || (rel[i + 1] != "classic" && rel[i + 1] != "hd")) continue;
    target.clear();
    for (size_t k = i + 1; k < rel.size(); ++k) target += (k > i + 1 ? "/" : "") + rel[k];
    target.resize(target.size() - 4);
    return true;
  }
  return false;
}

struct FileProblems {
  std::mutex mutex;
  std::map<std::pair<fs::path, std::string>, std::string> by_file;
  std::atomic<unsigned> generation{0};
};

FileProblems& file_problem_list() {
  static FileProblems list;
  return list;
}

// A resolved game file goes with the files that follow "load on" or with the mod's game data.
void add_matched(Mod& mod, ModFile mod_file) {
  (is_game_data(mod_file.target) ? mod.data : mod.files).push_back(std::move(mod_file));
}

void log_list(const char* what, const std::vector<std::string>& list) {
  constexpr size_t kMax = 12;
  for (size_t i = 0; i < list.size() && i < kMax; ++i) log::info("mods:     {}: {}", what, list[i]);
  if (list.size() > kMax) log::info("mods:     ... {} more {}", list.size() - kMax, what);
}

bool is_packed(const std::string& lowered_name) {
  return lowered_name.ends_with(".zip") || lowered_name.ends_with(".7z") || lowered_name.ends_with(".rar");
}

// Length of the leading folders every member shares: an archive made from a folder starts inside it, where a mod folder would.
// "voices", "textures", "shaders" and "models" are mod layout, not wrappers.
size_t wrapper_length(const std::vector<std::string>& names) {
  if (names.empty()) return 0;
  size_t length = 0;
  while (true) {
    const size_t slash = names[0].find('/', length);
    if (slash == std::string::npos) return length;
    const std::string_view folder = std::string_view(names[0]).substr(length, slash - length);
    if (folder == "voices" || folder == "textures" || folder == "shaders" || folder == "models") return length;
    const std::string_view prefix = std::string_view(names[0]).substr(0, slash + 1);
    if (!std::all_of(names.begin(), names.end(), [&](const std::string& name) { return name.starts_with(prefix); })) return length;
    length = slash + 1;
  }
}

// A mod's <archive>.dat: every member is resolved as if it were a loose file at <archive>/<member>, so an exact path wins and a member
// the game does not have is added at <archive>/<member>, except a loose movie (.mp4 / .mkv), which only ever replaces a movie by name.
void add_archive(Mod& mod, const Vfs& vfs, const Index& idx, ModFile dat, const std::string& arc) {
  const std::string prefix = arc == "cdrom2" ? "cdrom" : arc;
  std::string error;
  const std::shared_ptr<ModArchive> packed = vfs.mod_archive(dat.file, &error);
  if (!packed) log::warn("mods: cannot read {}: {}", dat.rel, error);
  for (const std::string& member : packed ? packed->names() : std::vector<std::string>{}) {
    ModFile mod_file;
    mod_file.file = dat.file;
    mod_file.member = member;
    mod_file.rel = dat.rel + "/" + member;
    int found = resolve(idx, split(prefix + "/" + member), mod_file.target);
    if (found == 1 && contradicts(normalise_path(prefix + "/" + member), mod_file.target)) found = 0;
    switch (found) {
      case 1: add_matched(mod, std::move(mod_file)); break;
      case 2: mod.ambiguous.push_back(mod_file.rel); break;
      default:
        mod_file.target = normalise_path(prefix + "/" + member);
        if (mod_file.target.ends_with(".mp4") || mod_file.target.ends_with(".mkv")) {
          mod.unmatched.push_back(mod_file.rel);
          break;
        }
        mod.added.push_back(mod_file.rel);
        add_matched(mod, std::move(mod_file));
        break;
    }
  }
  dat.target = arc;
  mod.archives.push_back(std::move(dat));
}

// Classifies one file of a mod (`rel` set, plus `member` inside an archive); `voice_folder` = the mod is called "voices"; `root` = the
// archive a mod folder is called after, or "". An <archive>.dat inside an archive stays unmatched: a ZIP cannot be read from within
// another archive without unpacking it.
void add_file(Mod& mod, const Vfs& vfs, const Index& idx, ModFile mod_file, bool voice_folder, std::string_view root) {
  const std::vector<std::string> rel = split(lower(mod_file.rel));
  if (rel.empty()) return;
  const std::string& fname = rel.back();
  if (fname.size() > 4 && fname.ends_with(".dat")) {
    const std::string arc = fname.substr(0, fname.size() - 4);
    if (mod_file.member.empty() && idx.archives.contains(arc) && is_zip(mod_file.file)) {
      add_archive(mod, vfs, idx, std::move(mod_file), arc);
      return;
    }
  }
  // text\<member>: the mod's own rows of a lang.dat text member (import::TextMod), merged over it rather than replacing it.
  if (rel.size() == 2 && rel[0] == "text" && root.empty()) {
    mod_file.target = fname;
    mod.text.push_back(std::move(mod_file));
    return;
  }
  // tables\<table>.txt: the mod's field changes to the records of one battle / menu table (data::TableMod), applied over the table.
  if (rel.size() == 2 && rel[0] == "tables" && root.empty() && fname.size() > 4 && fname.ends_with(".txt")) {
    mod_file.target = fname.substr(0, fname.size() - 4);
    mod.tables.push_back(std::move(mod_file));
    return;
  }
  if (rel.size() == 1 && fname == "mod.ini") {
    const std::optional<Bytes> text = vfs.read_mod_file({mod_file.file, mod_file.member});
    mod.has_manifest = text.has_value();
    if (text) mod.manifest = features::parse_manifest(std::string_view(reinterpret_cast<const char*>(text->data()), text->size()));
    else mod.manifest.problems.push_back("mod.ini cannot be read");
    return;
  }
  if (fname.size() > 4 && fname.ends_with(".png") && rel.size() == 3 && rel[0] == "shaders" && (rel[1] == "matcaps" || rel[1] == "luts")) {
    mod_file.target = rel[1] + "/" + fname.substr(0, fname.size() - 4);
    mod.shaders.push_back(std::move(mod_file));
    return;
  }
  if (fname.size() > 4 && fname.ends_with(".png")) {
    std::string tex;
    if (texture_target(rel, tex)) {
      mod_file.target = tex;
      mod.textures.push_back(std::move(mod_file));
      return;
    }
  }
  if (model_target(rel, mod_file.target)) {
    mod.models.push_back(std::move(mod_file));
    return;
  }
  if (fname.size() > 4 && (fname.ends_with(".mp4") || fname.ends_with(".mkv")) &&
      idx.by_name.contains(fname.substr(0, fname.size() - 4) + ".bk2")) {
    mod_file.target = "movie/" + fname;
    mod.files.push_back(std::move(mod_file));
    return;
  }
  if (fname.size() > 4 && fname.ends_with(".mp3") && ((rel.size() > 1 && rel[0] == "voices") || voice_folder)) {
    mod_file.target = "voices/" + fname;
    mod.voices.push_back(std::move(mod_file));
    return;
  }
  int found = resolve(idx, rel, mod_file.target);
  if (std::string spelled; found == 1 && added_target(idx, rel, root, spelled) && contradicts(spelled, mod_file.target))
    found = 0;
  switch (found) {
    case 1: add_matched(mod, std::move(mod_file)); break;
    case 2:
      // A name several members carry (at0.prd) under an archive folder, in a folder the game ships nothing in (a new monster's own
      // folder): a new member. In one of the game's folders it stays ambiguous (a folder left out, most likely).
      if (std::string target; added_target(idx, rel, root, target) && !in_shipped_folder(idx, target)) {
        mod_file.target = std::move(target);
        mod.added.push_back(mod_file.rel);
        add_matched(mod, std::move(mod_file));
      } else {
        mod.ambiguous.push_back(mod_file.rel);
      }
      break;
    default:
      if (added_target(idx, rel, root, mod_file.target)) {
        mod.added.push_back(mod_file.rel);
        add_matched(mod, std::move(mod_file));
      } else {
        mod.unmatched.push_back(mod_file.rel);
      }
      break;
  }
}

}  // namespace

bool is_game_data(std::string_view target) {
  constexpr std::array<std::string_view, 5> kFolders = {"lang/", "cdrom/battle/data/", "cdrom/battle/event/", "cdrom/battle/mes/", "cdrom/prog/"};
  constexpr std::array<std::string_view, 7> kFiles = {"cdrom/menu/el_shop.bin",       "cdrom/menu/waa_shop.bin", "cdrom/menu/trade.bin",
                                                      "cdrom/menu/waa_tbl.bin",       "cdrom/menu/keyitem.dat",  "cdrom/sound/effect/common/effect00.dat",
                                                      "cdrom/sound/wave/wave0000.dat"};
  const auto within = [&](std::string_view folder) { return target.starts_with(folder); };
  return std::any_of(kFolders.begin(), kFolders.end(), within) || std::find(kFiles.begin(), kFiles.end(), target) != kFiles.end();
}

void report_file_problem(const OverlayFile& file, std::string problem) {
  FileProblems& list = file_problem_list();
  const std::lock_guard lock(list.mutex);
  std::string& held = list.by_file[{file.file, file.member}];
  if (held == problem) return;
  held = std::move(problem);
  ++list.generation;
}

std::vector<std::string> file_problems(const Mod& mod) {
  FileProblems& list = file_problem_list();
  const std::lock_guard lock(list.mutex);
  std::vector<std::string> out;
  if (list.by_file.empty()) return out;
  for (const ModFile& model : mod.models)
    if (const auto it = list.by_file.find({model.file, model.member}); it != list.by_file.end()) out.push_back(model.rel + ": " + it->second);
  return out;
}

unsigned file_problems_generation() { return file_problem_list().generation.load(); }

const char* load_on_name(ModLoadOn load_on) {
  switch (load_on) {
    case ModLoadOn::Modded: return "modded";
    case ModLoadOn::Sd: return "sd";
    case ModLoadOn::Hd: return "hd";
    case ModLoadOn::All: return "all";
  }
  return "modded";
}

ModLoadOn parse_load_on(std::string_view name) {
  const std::string lowered = lower(std::string(name));
  if (lowered == "sd" || lowered == "original") return ModLoadOn::Sd;
  if (lowered == "hd") return ModLoadOn::Hd;
  if (lowered == "all") return ModLoadOn::All;
  return ModLoadOn::Modded;
}

bool loads_on(ModLoadOn load_on, ModArt art) {
  switch (load_on) {
    case ModLoadOn::Modded: return art == ModArt::Modded;
    case ModLoadOn::Sd: return art == ModArt::Sd;
    case ModLoadOn::Hd: return art == ModArt::Hd;
    case ModLoadOn::All: return true;
  }
  return art == ModArt::Modded;
}

// Mods are collected in name order, then reordered by the saved priority. Each file is classified in turn (add_file): a <archive>.dat
// that is a ZIP = its members are resolved one by one (add_archive); textures\<category>\...png = a dumped texture's replacement;
// models\<classic|hd>\...glb = a model's replacement; an .mp3 under voices\ (or anywhere in a mod called "voices") = a voice line
// (its "voices/<name>" target is not a VFS target, kept for the count / display);
// an .mp4 / .mkv named after a shipped movie (a01op_de.mp4 for a01op_de.bk2) = its replacement, kept as "movie/<name>.mp4|.mkv";
// everything else is resolved against the shipped member index, and what matches nothing there but names an archive is added (added_target).
void ModManager::scan(const Vfs& vfs, const fs::path& mods_dir, const std::vector<ModPref>& prefs, const fs::path& draft) {
  dir_ = mods_dir;
  mods_.clear();
  packed_voices_.clear();
  {
    FileProblems& problems = file_problem_list();
    const std::lock_guard lock(problems.mutex);
    if (!problems.by_file.empty()) {
      problems.by_file.clear();
      ++problems.generation;
    }
  }
  std::error_code ec;
  if (mods_dir.empty() || !fs::is_directory(mods_dir, ec)) {
    log::info("mods: no mods folder at {}", u8(mods_dir));
    return;
  }

  std::vector<Mod> found;
  for (const fs::directory_entry& entry : fs::directory_iterator(mods_dir, ec)) {
    Mod mod;
    mod.name = u8(entry.path().filename());
    const std::string lowered = lower(mod.name);
    if (entry.is_directory(ec)) mod.root = entry.path();
    else if (is_packed(lowered) || lowered.ends_with(".dat")) mod.source = entry.path();
    else continue;
    found.push_back(std::move(mod));
  }
  std::sort(found.begin(), found.end(), [](const Mod& lhs, const Mod& rhs) { return lower(lhs.name) < lower(rhs.name); });
  for (const ModPref& pref : prefs) {
    auto it = std::find_if(found.begin(), found.end(), [&](const Mod& mod) { return mod.name == pref.name; });
    if (it == found.end()) continue;
    it->enabled = pref.enabled;
    it->load_on = pref.load_on;
    mods_.push_back(std::move(*it));
    found.erase(it);
  }
  for (Mod& mod : found) mods_.push_back(std::move(mod));
  if (!draft.empty() && fs::is_directory(draft, ec)) {
    Mod mod;
    mod.name = kDraftMod;
    mod.root = draft;
    mod.enabled = true;
    mod.load_on = ModLoadOn::All;
    mods_.insert(mods_.begin(), std::move(mod));
  }
  if (mods_.empty()) {
    log::info("mods: {} has no mods", u8(mods_dir));
    return;
  }

  const Index idx = build_index(vfs);
  for (Mod& mod : mods_) {
    if (!mod.root.empty()) {
      std::vector<fs::path> files;
      for (auto it = fs::recursive_directory_iterator(mod.root, fs::directory_options::skip_permission_denied, ec);
           it != fs::recursive_directory_iterator(); it.increment(ec)) {
        if (ec) break;
        if (it->is_regular_file(ec)) files.push_back(it->path());
      }
      std::sort(files.begin(), files.end());
      const bool voice_folder = lower(mod.name) == "voices";
      const std::string root = idx.archives.contains(lower(mod.name)) ? lower(mod.name) : std::string();
      for (const fs::path& file : files) add_file(mod, vfs, idx, {{}, file, {}, u8(file.lexically_relative(mod.root))}, voice_folder, root);
    } else if (is_packed(lower(mod.name))) {
      const bool voice_folder = lower(u8(mod.source.stem())) == "voices";
      const std::shared_ptr<ModArchive> packed = vfs.mod_archive(mod.source, &mod.error);
      mod.may_be_slow = packed && packed->may_be_slow();
      const size_t wrapper = packed && !voice_folder ? wrapper_length(packed->names()) : 0;
      for (const std::string& member : packed ? packed->names() : std::vector<std::string>{})
        add_file(mod, vfs, idx, {{}, mod.source, member, member.substr(wrapper)}, voice_folder, {});
      for (const ModFile& voice : mod.voices) {
        const fs::path rel = fs::path(std::u8string(voice.rel.begin(), voice.rel.end()));
        const fs::path path = voice.rel.starts_with("voices/") ? mod.source / rel : mod.source / "voices" / rel;
        packed_voices_.emplace(lower(u8(path)), OverlayFile{voice.file, voice.member});
      }
    } else {
      add_file(mod, vfs, idx, {{}, mod.source, {}, mod.name}, false, {});
    }
    log::info("mods: '{}' ({}, load on {}): {} matched, {} game data, {} archive(s), {} texture(s), {} model(s), {} voice(s), {} added, {} unmatched, {} "
              "ambiguous{}{}",
              mod.name, mod.enabled ? "enabled" : "disabled", load_on_name(mod.load_on), mod.files.size(), mod.data.size(), mod.archives.size(),
              mod.textures.size(), mod.models.size(), mod.voices.size(), mod.added.size(), mod.unmatched.size(), mod.ambiguous.size(),
              mod.error.empty() ? "" : ", cannot read: ", mod.error);
    if (mod.has_manifest)
      log::info("mods: '{}' mod.ini: '{}' {} by {}, {} feature section(s), requires {}, {} problem(s)", mod.name, mod.manifest.name, mod.manifest.version,
                mod.manifest.author, mod.manifest.sections.size(), mod.manifest.requires_features.size(), mod.manifest.problems.size());
    for (const std::string& problem : mod.manifest.problems) log::warn("mods: '{}' mod.ini {}", mod.name, problem);
    for (const ModFile& archive : mod.archives) log::info("mods:     archive: {} overlays data\\{}.dat", archive.rel, archive.target);
    log_list("added", mod.added);
    log_list("unmatched", mod.unmatched);
    log_list("ambiguous", mod.ambiguous);
  }
}

std::optional<OverlayFile> ModManager::packed_voice(const fs::path& path) const {
  auto it = packed_voices_.find(lower(u8(path)));
  if (it == packed_voices_.end()) return std::nullopt;
  return it->second;
}

std::vector<features::ModInput> ModManager::feature_inputs() const {
  std::vector<features::ModInput> out;
  for (const Mod& mod : mods_)
    if (mod.enabled && mod.has_manifest) out.push_back({mod.name, &mod.manifest});
  return out;
}

std::vector<ModPref> ModManager::prefs() const {
  std::vector<ModPref> out;
  out.reserve(mods_.size());
  for (const Mod& mod : mods_)
    if (mod.name != kDraftMod) out.push_back({mod.name, mod.enabled, mod.load_on});
  return out;
}

void ModManager::apply(Vfs& vfs, ModArt art) {
  if (!boot_data_) {
    boot_data_.emplace();
    for (const Mod& mod : mods_)
      if (mod.enabled)
        for (const ModFile& file : mod.data) boot_data_->try_emplace(file.target, OverlayFile{file.file, file.member});
  }
  Overlay ov;
  ov.enhance = art == ModArt::Modded;
  ov.files = *boot_data_;
  size_t active = 0;
  for (const Mod& mod : mods_) {
    if (!mod.enabled || !loads_on(mod.load_on, art)) continue;
    ++active;
    for (const ModFile& file : mod.files) ov.files.try_emplace(file.target, OverlayFile{file.file, file.member});
    for (const ModFile& texture : mod.textures) ov.textures.try_emplace(texture.target, OverlayFile{texture.file, texture.member});
    for (const ModFile& model : mod.models) ov.models.try_emplace(model.target, OverlayFile{model.file, model.member});
  }
  log::info("mods: {} active mod(s), {} file(s), {} texture(s), {} model(s)", active, ov.files.size(), ov.textures.size(), ov.models.size());
  vfs.set_overlay(std::move(ov));
}

std::vector<ModManager::Conflict> ModManager::conflicts(size_t index) const {
  std::vector<Conflict> out;
  if (index >= mods_.size() || !mods_[index].enabled) return out;
  const Mod& me = mods_[index];
  constexpr std::array<ModArt, 3> kArts = {ModArt::Sd, ModArt::Hd, ModArt::Modded};
  const auto shares_mode = [&](const Mod& other) {
    for (ModArt art : kArts)
      if (loads_on(me.load_on, art) && loads_on(other.load_on, art)) return true;
    return false;
  };
  const auto provides = [](const Mod& mod, const ModFile& file) {
    const auto same = [&](const ModFile& candidate) { return candidate.target == file.target; };
    return std::any_of(mod.files.begin(), mod.files.end(), same) || std::any_of(mod.textures.begin(), mod.textures.end(), same) ||
           std::any_of(mod.models.begin(), mod.models.end(), same) || std::any_of(mod.data.begin(), mod.data.end(), same);
  };
  const auto check = [&](const ModFile& file, bool any_mode = false) {
    bool clash = false;
    size_t winner = index;
    for (size_t j = 0; j < mods_.size(); ++j) {
      if (j == index || !mods_[j].enabled || !(any_mode || shares_mode(mods_[j])) || !provides(mods_[j], file)) continue;
      clash = true;
      if (j < winner) winner = j;
    }
    if (clash) out.push_back({file.target, winner});
  };
  for (const ModFile& file : me.files) check(file);
  for (const ModFile& texture : me.textures) check(texture);
  for (const ModFile& model : me.models) check(model);
  for (const ModFile& data : me.data) check(data, true);
  return out;
}

}  // namespace oc::vfs
