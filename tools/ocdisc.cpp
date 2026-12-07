// ocdisc: PS1 disc image inspector.
//   ocdisc identify <image>                                   every disc the image names: container, layout, build, disc number
//   ocdisc ls <image> [--disc N] [--from R] [--count M]       file table records: record, LBA, size, empty flag
//   ocdisc extract <image> <record> <out> [--disc N]          one record's bytes to a file
//   ocdisc verify <image> --against <cdrom.dat> [--disc N]    every named record against the cdrom.dat member of that name
//   ocdisc audit <image> --against <cdrom.dat> [--disc N] [--only C1,C2]
//                                                             every file through the engine's importers, next to the member
//   ocdisc chip2-map <image> [<image> ...] --against <cdrom.dat> --out <file.inc>
//                                                             the chip2 key remap of the rooms whose tiles draw other art than RDE's
//   ocdisc drives                                             optical drives: device, disc, read mode, Chrono Cross identity
// <image> is any container the disc reader opens (cue, raw / cooked image, ccd, mds, m3u, pbp) or an optical drive ("D:"). --disc
// picks a disc of a playlist or multi-disc PBP (1-based, default 1).
#include <algorithm>
#include <array>
#include <cctype>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <format>
#include <fstream>
#include <map>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <tuple>
#include <vector>

#include "import/disc/disc_ident.h"
#include "import/disc/disc_image.h"
#include "import/disc/disc_table.h"
#include "import/chip2.h"
#include "import/disc/drive_source.h"
#include "import/room.h"
#include "vfs/archive.h"

using namespace oc;
using namespace oc::import::disc;

int ocdisc_audit(const std::string& image, const std::string& against, size_t disc_index, const std::string& only);

namespace {

struct Options {
  std::vector<std::string> positional;
  size_t disc = 1;
  size_t from = 0;
  size_t count = ~size_t{0};
  std::string against;
  std::string only;
  std::string out;
};

bool parse(int argc, char** argv, Options& options) {
  for (int i = 2; i < argc; ++i) {
    const std::string arg = argv[i];
    const bool has_value = i + 1 < argc;
    if (arg == "--disc" && has_value) options.disc = std::strtoull(argv[++i], nullptr, 10);
    else if (arg == "--from" && has_value) options.from = std::strtoull(argv[++i], nullptr, 10);
    else if (arg == "--count" && has_value) options.count = std::strtoull(argv[++i], nullptr, 10);
    else if (arg == "--against" && has_value) options.against = argv[++i];
    else if (arg == "--only" && has_value) options.only = argv[++i];
    else if (arg == "--out" && has_value) options.out = argv[++i];
    else if (arg.starts_with("--")) return false;
    else options.positional.push_back(arg);
  }
  return options.disc >= 1;
}

int usage() {
  std::fprintf(stderr,
               "usage: ocdisc identify <image>\n"
               "       ocdisc ls <image> [--disc N] [--from R] [--count M]\n"
               "       ocdisc extract <image> <record> <out> [--disc N]\n"
               "       ocdisc verify <image> --against <cdrom.dat> [--disc N]\n"
               "       ocdisc audit <image> --against <cdrom.dat> [--disc N] [--only C1,C2]\n"
               "       ocdisc chip2-map <image> [<image> ...] --against <cdrom.dat> --out <file.inc>\n"
               "       ocdisc drives\n");
  return 2;
}

// "D:" or "D:\": a drive letter rather than a file.
bool is_drive_name(const std::string& path) {
  return (path.size() == 2 || (path.size() == 3 && (path[2] == '\\' || path[2] == '/'))) && std::isalpha(static_cast<unsigned char>(path[0])) &&
         path[1] == ':';
}

std::unique_ptr<SectorSource> open_disc(const std::string& path, size_t disc) {
  std::string error;
  std::unique_ptr<SectorSource> source;
  if (is_drive_name(path)) source = open_optical_drive(path, &error);
  else source = open_image(std::filesystem::path(path), &error, disc - 1);
  if (!source) std::fprintf(stderr, "ocdisc: %s\n", error.c_str());
  return source;
}

std::optional<FileTable> open_table(const SectorSource& source) {
  std::string error;
  std::optional<FileTable> table = FileTable::read(source, &error);
  if (!table) std::fprintf(stderr, "ocdisc: %s\n", error.c_str());
  return table;
}

void print_identity(const DiscIdentity& id) {
  std::printf("    volume %s, boot %s, exe sha256 %s\n", id.volume_id.c_str(), id.boot_file.c_str(), id.exe_sha256.c_str());
  if (!id.chrono_cross) std::printf("    not Chrono Cross: %s\n", id.reason.c_str());
  else if (id.known_build) std::printf("    Chrono Cross disc %u, build %s, %u file records\n", id.disc_number, id.build.c_str(), id.file_records);
  else
    std::printf("    Chrono Cross disc %u, unknown build, closest region %s, %u file records\n", id.disc_number, region_name(id.region),
                id.file_records);
}

int identify_command(const std::string& path) {
  const std::filesystem::path file(path);
  std::printf("%s: %s\n", path.c_str(), format_name(detect_format(file)));
  DiscSet set = open_disc_set(file);
  if (set.discs.empty()) {
    std::printf("  error: %s\n", set.error.c_str());
    return 1;
  }
  int failures = 0;
  for (size_t i = 0; i < set.discs.size(); ++i) {
    const SectorSource& source = *set.discs[i];
    const DiscIdentity id = identify(source);
    std::printf("  image disc %zu of %zu: %s, %u sectors\n", i + 1, set.discs.size(), source.description().c_str(), source.sector_count());
    print_identity(id);
    if (!id.chrono_cross) ++failures;
  }
  return failures == 0 ? 0 : 1;
}

int drives_command() {
  const std::vector<DriveCandidate> drives = probe_optical_drives();
  if (drives.empty()) {
    std::printf("no optical drives\n");
    return 1;
  }
  size_t found = 0;
  for (const DriveCandidate& drive : drives) {
    std::printf("%s %s: %s%s%s\n", drive.drive.c_str(), drive.product.empty() ? "(unknown device)" : drive.product.c_str(),
                drive.media ? "disc" : "no disc", drive.label.empty() ? "" : ", label ", drive.label.c_str());
    if (!drive.source) {
      if (drive.media) std::printf("  error: %s\n", drive.error.c_str());
      continue;
    }
    std::printf("  %s, %u sectors\n", drive.source->description().c_str(), drive.source->sector_count());
    print_identity(drive.identity);
    if (drive.identity.chrono_cross) ++found;
  }
  std::printf("%zu drive(s), %zu with a Chrono Cross disc\n", drives.size(), found);
  return found > 0 ? 0 : 1;
}

int ls_command(const Options& options) {
  const std::unique_ptr<SectorSource> source = open_disc(options.positional[0], options.disc);
  if (!source) return 1;
  const std::optional<FileTable> table = open_table(*source);
  if (!table) return 1;
  std::printf("record      lba       size  empty\n");
  for (size_t i = options.from; i < table->size() && i - options.from < options.count; ++i) {
    const FileSpan& span = table->span(i);
    std::printf("%6zu %8u %10u  %s\n", i, span.lba, span.size, span.empty ? "yes" : "no");
  }
  return 0;
}

int extract_command(const Options& options) {
  if (options.positional.size() < 3) return usage();
  const std::unique_ptr<SectorSource> source = open_disc(options.positional[0], options.disc);
  if (!source) return 1;
  const std::optional<FileTable> table = open_table(*source);
  if (!table) return 1;
  const size_t record = std::strtoull(options.positional[1].c_str(), nullptr, 10);
  const std::optional<Bytes> bytes = read_record(*source, *table, record);
  if (!bytes) {
    std::fprintf(stderr, "ocdisc: record %zu cannot be read (the table has %zu)\n", record, table->size());
    return 1;
  }
  std::ofstream out(std::filesystem::path(options.positional[2]), std::ios::binary);
  out.write(reinterpret_cast<const char*>(bytes->data()), static_cast<std::streamsize>(bytes->size()));
  if (!out) {
    std::fprintf(stderr, "ocdisc: cannot write %s\n", options.positional[2].c_str());
    return 1;
  }
  std::printf("record %zu: %zu bytes -> %s\n", record, bytes->size(), options.positional[2].c_str());
  return 0;
}

// The .fnd record as a cdrom.dat member name, doubled separators collapsed ("" when the record names no file under the cdrom
// tree).
std::string member_of(std::string_view record, bool& outside) {
  std::string name;
  for (const char ch : record) {
    const char mapped = ch == '\\' ? '/' : static_cast<char>(std::tolower(static_cast<unsigned char>(ch)));
    if (mapped != '/' || !name.ends_with('/')) name += mapped;
  }
  constexpr std::string_view kRoot = "c:/work/cdrom/";
  outside = !name.empty() && !name.starts_with(kRoot);
  return outside || name.empty() ? std::string() : name.substr(kRoot.size());
}

// Equal, or equal up to the shorter length with the longer one less than a sector longer (trailing sector padding).
bool same_file(const Bytes& disc, const Bytes& member) {
  const size_t shorter = std::min(disc.size(), member.size());
  const size_t longer = std::max(disc.size(), member.size());
  return longer - shorter < kUserSectorSize && std::equal(disc.begin(), disc.begin() + static_cast<std::ptrdiff_t>(shorter), member.begin());
}

int verify_command(const Options& options) {
  if (options.against.empty()) return usage();
  const std::unique_ptr<SectorSource> source = open_disc(options.positional[0], options.disc);
  if (!source) return 1;
  const std::optional<FileTable> table = open_table(*source);
  if (!table) return 1;
  const u32 disc_number = read_disc_number(*source).value_or(0);
  const vfs::Archive archive{std::filesystem::path(options.against)};
  if (!archive.ok()) {
    std::fprintf(stderr, "ocdisc: cannot open %s\n", options.against.c_str());
    return 1;
  }
  const std::string fnd_name = disc_number == 2 ? "cdrom2.fnd" : "cdrom.fnd";
  const std::optional<Bytes> fnd = archive.read(fnd_name);
  if (!fnd) {
    std::fprintf(stderr, "ocdisc: %s has no %s\n", options.against.c_str(), fnd_name.c_str());
    return 1;
  }
  constexpr size_t kRecordSize = 0x40;
  size_t identical = 0, padded = 0, empty_slots = 0, unnamed = 0, outside = 0, missing = 0;
  std::vector<std::string> differ, missing_names;
  for (size_t i = 0; i < table->size(); ++i) {
    const FileSpan& span = table->span(i);
    std::string_view record;
    if ((i + 1) * kRecordSize <= fnd->size()) {
      const char* text = reinterpret_cast<const char*>(fnd->data() + i * kRecordSize);
      record = std::string_view(text, strnlen(text, kRecordSize));
    }
    bool other_tree = false;
    const std::string member = member_of(record, other_tree);
    if (span.empty) {
      ++empty_slots;
      continue;
    }
    if (other_tree) {
      ++outside;
      continue;
    }
    if (member.empty()) {
      ++unnamed;
      std::printf("unnamed record %zu: %u bytes at LBA %u\n", i, span.size, span.lba);
      continue;
    }
    if (!archive.contains(member)) {
      ++missing;
      missing_names.push_back(std::to_string(i) + " " + member);
      continue;
    }
    const std::optional<Bytes> disc_bytes = read_record(*source, *table, i);
    const std::optional<Bytes> member_bytes = archive.read(member);
    if (!disc_bytes || !member_bytes || !same_file(*disc_bytes, *member_bytes)) {
      differ.push_back(std::to_string(i) + " " + member);
      continue;
    }
    ++identical;
    if (disc_bytes->size() != member_bytes->size()) ++padded;
  }
  for (const std::string& name : differ) std::printf("differs: %s\n", name.c_str());
  for (const std::string& name : missing_names) std::printf("missing: %s\n", name.c_str());
  std::printf("disc %u against %s (%s): %zu records\n", disc_number, options.against.c_str(), fnd_name.c_str(), table->size());
  std::printf("  identical %zu (%zu with trailing padding), differ %zu, missing %zu, unnamed %zu, outside cdrom.dat %zu, empty slots %zu\n",
              identical, padded, differ.size(), missing, unnamed, outside, empty_slots);
  return differ.empty() && missing == 0 ? 0 : 1;
}

using Texels = std::array<u16, 256>;

// One room's remap and the name it was found under.
struct RoomRemap {
  std::string name;
  std::vector<import::Chip2KeyPair> pairs;
};

// The furthest (mean channel step) a tile may be from an RDE tile and still be that art, recoloured: at its own key, or at another key
// drawn with the same palette indices (art moved and recoloured).
constexpr float kSameArt = 3.0f;
// The furthest a tile may be from an RDE tile with other palette indices and still be that art, moved: past this distance the closest
// tile is only alike.
constexpr float kMovedArt = 1.0f;
// A tile stays on its own key while that is at most this much further than the closest RDE tile elsewhere.
constexpr float kKeepMargin = 0.5f;
constexpr float kFar = 1e9f;

// The mean step (of 31) of the colour channels over the texels either tile draws, a transparent texel counting as black (the PS1 builds
// turn some dark palette entries transparent and back); kFar once the distance is certainly over `limit`.
float tile_distance(const Texels& a, const Texels& b, float limit) {
  const float stop = limit * 3.0f * 256.0f;
  int drawn = 0;
  float sum = 0.0f;
  for (size_t i = 0; i < a.size(); ++i) {
    if (a[i] == 0 && b[i] == 0) continue;
    ++drawn;
    for (int shift = 0; shift < 15; shift += 5) sum += static_cast<float>(std::abs(((a[i] >> shift) & 31) - ((b[i] >> shift) & 31)));
    if (sum > stop) return kFar;
  }
  return drawn ? sum / (3.0f * static_cast<float>(drawn)) : 0.0f;
}

// How the tiles of the disc's rooms compared with RDE's: kept (the same key holds the same art), moved (found where RDE's tile at the same
// place on screen draws from, or by its art), new art (no RDE tile has it); and the distances of the matches, in steps of 0.25.
struct MatchStats {
  size_t kept = 0, placed = 0, searched = 0, none = 0;
  std::array<size_t, 16> kept_distances{}, moved_distances{};
  static void note(std::array<size_t, 16>& counts, float distance) {
    ++counts[std::min<size_t>(static_cast<size_t>(distance * 4.0f), counts.size() - 1)];
  }
};

// For each chip2 key of `disc`, the keys RDE's tiles at the same places (layer, group, screen position) draw from, by how many places.
std::map<u32, std::map<u32, size_t>> place_votes(const import::RoomTiles& disc, const import::RoomTiles& rde) {
  using Place = std::tuple<u32, u8, s16, s16>;
  std::map<Place, std::vector<u32>> rde_keys;
  for (const import::RoomTilePlace& place : rde.places) rde_keys[{place.layer, place.group, place.x, place.y}].push_back(place.key);
  std::map<u32, std::map<u32, size_t>> votes;
  for (const import::RoomTilePlace& place : disc.places)
    if (const auto found = rde_keys.find({place.layer, place.group, place.x, place.y}); found != rde_keys.end())
      for (const u32 key : found->second) ++votes[place.key][key];
  return votes;
}

// The keys of `disc` whose art is not RDE's at the same key, each mapped to the RDE key holding that art, or to kChip2NoTile. The PS1 builds
// move art on the texture pages and recolour some rooms' palettes slightly, so a key's art is first looked for among the keys RDE's tiles at
// the same places on screen draw from (the closest within kSameArt); else it is matched by its art: within kSameArt for a tile drawn with
// the same palette indices, within kMovedArt for any other (one with an HD tile in RDE's own chip2 first among equally close ones), and
// kept while its own key is within kSameArt and kKeepMargin of that.
std::vector<import::Chip2KeyPair> remap_keys(const import::RoomTiles& disc, const import::RoomTiles& rde,
                                             const std::optional<import::Chip2>& rde_chip2, MatchStats& stats) {
  const auto has_hd = [&](u32 key) { return rde_chip2 && rde_chip2->table[key] != 0; };
  const std::map<u32, std::map<u32, size_t>> votes = place_votes(disc, rde);
  std::map<std::array<u8, 256>, std::vector<u32>> by_indices;
  for (const auto& [key, art] : rde.art) by_indices[art.indices].push_back(key);
  std::vector<import::Chip2KeyPair> pairs;
  for (const auto& [key, art] : disc.art) {
    const auto distance_to = [&](u32 candidate, float limit) {
      const auto found = rde.art.find(candidate);
      return found == rde.art.end() ? kFar : tile_distance(art.colours, found->second.colours, limit);
    };
    const float same_distance = distance_to(key, kSameArt);
    if (const auto voted = votes.find(key); voted != votes.end()) {
      float placed = kFar;
      u32 placed_key = import::kChip2NoTile;
      for (const auto& [candidate, count] : voted->second)
        if (const float distance = distance_to(candidate, std::min(placed, kSameArt)); distance < placed) {
          placed = distance;
          placed_key = candidate;
        }
      if (placed_key == key || (placed_key != import::kChip2NoTile && same_distance <= placed)) {
        ++stats.kept;
        MatchStats::note(stats.kept_distances, same_distance);
        continue;
      }
      if (placed_key != import::kChip2NoTile) {
        ++stats.placed;
        MatchStats::note(stats.moved_distances, placed);
        pairs.push_back({key, placed_key});
        continue;
      }
    }
    if (same_distance == 0.0f) {
      ++stats.kept;
      MatchStats::note(stats.kept_distances, 0.0f);
      continue;
    }
    float best = kFar;
    u32 best_key = import::kChip2NoTile;
    const auto consider = [&](u32 candidate, float limit) {
      const float distance = distance_to(candidate, std::min(best, limit));
      if (distance < best || (distance == best && distance < kFar && !has_hd(best_key) && has_hd(candidate))) {
        best = distance;
        best_key = candidate;
      }
    };
    if (const auto twins = by_indices.find(art.indices); twins != by_indices.end())
      for (const u32 candidate : twins->second) consider(candidate, kSameArt);
    for (const auto& [candidate, candidate_art] : rde.art) consider(candidate, kMovedArt);
    if (same_distance <= kSameArt && same_distance <= best + kKeepMargin) {
      ++stats.kept;
      MatchStats::note(stats.kept_distances, same_distance);
    } else if (best_key != import::kChip2NoTile) {
      ++stats.searched;
      MatchStats::note(stats.moved_distances, best);
      pairs.push_back({key, best_key});
    } else {
      ++stats.none;
      pairs.push_back({key, import::kChip2NoTile});
    }
  }
  return pairs;
}

int chip2_map_command(const Options& options) {
  if (options.against.empty() || options.out.empty()) return usage();
  const vfs::Archive archive{std::filesystem::path(options.against)};
  if (!archive.ok()) {
    std::fprintf(stderr, "ocdisc: cannot open %s\n", options.against.c_str());
    return 1;
  }
  const vfs::Archive hd{std::filesystem::path(options.against).parent_path() / "hd.dat"};
  std::map<u64, RoomRemap> rooms;
  MatchStats stats;
  for (const std::string& image : options.positional) {
    const std::unique_ptr<SectorSource> source = open_disc(image, options.disc);
    if (!source) return 1;
    const std::optional<FileTable> table = open_table(*source);
    if (!table) return 1;
    const u32 disc_number = read_disc_number(*source).value_or(0);
    const std::optional<Bytes> fnd = archive.read(disc_number == 2 ? "cdrom2.fnd" : "cdrom.fnd");
    if (!fnd) {
      std::fprintf(stderr, "ocdisc: %s has no index for disc %u\n", options.against.c_str(), disc_number);
      return 1;
    }
    constexpr size_t kRecordSize = 0x40;
    std::map<std::string, size_t> records;
    for (size_t i = 0; i < table->size() && (i + 1) * kRecordSize <= fnd->size(); ++i) {
      if (table->span(i).empty) continue;
      const char* text = reinterpret_cast<const char*>(fnd->data() + i * kRecordSize);
      bool outside = false;
      const std::string member = member_of(std::string_view(text, strnlen(text, kRecordSize)), outside);
      if (member.starts_with("map/mapbin/")) records.emplace(member, i);
    }
    size_t checked = 0, remapped = 0;
    for (const auto& [member, record] : records) {
      if (!member.ends_with(".bin")) continue;
      const std::string stem = member.substr(11, member.size() - 15);
      const auto ctd_record = records.find("map/mapbin/" + stem + ".ctd");
      const std::optional<Bytes> rde_bin = archive.read(member), rde_ctd = archive.read("map/mapbin/" + stem + ".ctd");
      if (ctd_record == records.end() || !rde_bin || !rde_ctd) continue;
      const std::optional<Bytes> bin = read_record(*source, *table, record), ctd = read_record(*source, *table, ctd_record->second);
      if (!bin || !ctd) continue;
      ++checked;
      const std::optional<u64> key = import::room_tile_key(*bin, *ctd);
      if (!key || key == import::room_tile_key(*rde_bin, *rde_ctd) || rooms.contains(*key)) continue;
      std::string error;
      const auto tiles = import::room_tiles(*bin, *ctd, &error);
      const auto rde_tiles = import::room_tiles(*rde_bin, *rde_ctd, &error);
      if (!tiles || !rde_tiles) {
        std::fprintf(stderr, "ocdisc: %s: %s\n", stem.c_str(), error.c_str());
        continue;
      }
      std::optional<import::Chip2> rde_chip2;
      if (hd.ok())
        if (const std::optional<Bytes> file = hd.read("map/mapbin/" + stem + ".chip2")) rde_chip2 = import::parse_chip2(*file);
      std::vector<import::Chip2KeyPair> pairs = remap_keys(*tiles, *rde_tiles, rde_chip2, stats);
      if (pairs.empty()) continue;
      ++remapped;
      rooms[*key] = {stem, std::move(pairs)};
    }
    std::printf("disc %u (%s): %zu rooms checked, %zu remapped\n", disc_number, image.c_str(), checked, remapped);
  }
  size_t pair_count = 0, no_tile = 0;
  std::string pair_lines, room_lines;
  for (const auto& [key, room] : rooms) {
    room_lines += std::format("    {{0x{:016x}ull, {}, {}}},  // {}\n", key, pair_count, room.pairs.size(), room.name);
    for (const import::Chip2KeyPair& pair : room.pairs) {
      pair_lines += std::format("    {{0x{:04x}, 0x{:x}}},\n", pair.from, pair.to);
      if (pair.to == import::kChip2NoTile) ++no_tile;
    }
    pair_count += room.pairs.size();
  }
  std::string text = "// Generated by `ocdisc chip2-map`; do not edit.\n";
  text += "// Per room tile key: the chip2 keys whose 1x texels differ from RDE's room of that name, each to the key of RDE's room with the same\n";
  text += "// texels (0xffffffff: none, drawn upscaled). Rooms sorted by tile key, pairs by the key they remap.\n";
  const auto array = [](std::string_view type, std::string_view name, size_t count, const std::string& lines) {
    return count ? std::format("constexpr std::array<{}, {}> {} = {{{{\n{}}}}};\n", type, count, name, lines)
                 : std::format("constexpr std::array<{}, 0> {} = {{}};\n", type, name);
  };
  text += array("Chip2KeyPair", "kRemapPairs", pair_count, pair_lines);
  text += array("Chip2RoomRemap", "kRemapRooms", rooms.size(), room_lines);
  std::ofstream file(options.out, std::ios::binary);
  file << text;
  if (!file) {
    std::fprintf(stderr, "ocdisc: cannot write %s\n", options.out.c_str());
    return 1;
  }
  std::printf("tiles: %zu kept, %zu moved (%zu by place, %zu by art), %zu new art", stats.kept, stats.placed + stats.searched, stats.placed,
              stats.searched, stats.none);
  for (const auto* counts : {&stats.kept_distances, &stats.moved_distances}) {
    std::printf("; %s by 0.25:", counts == &stats.kept_distances ? "kept" : "moved");
    for (const size_t count : *counts) std::printf(" %zu", count);
  }
  std::printf("\n");
  std::printf("%zu rooms, %zu keys remapped (%zu without RDE art) -> %s\n", rooms.size(), pair_count, no_tile, options.out.c_str());
  return 0;
}

}  // namespace

int ocdisc_main(int argc, char** argv) {
  Options options;
  if (argc == 2 && std::string_view(argv[1]) == "drives") return drives_command();
  if (argc < 3 || !parse(argc, argv, options) || options.positional.empty()) return usage();
  const std::string command = argv[1];
  if (command == "identify") return identify_command(options.positional[0]);
  if (command == "ls") return ls_command(options);
  if (command == "extract") return extract_command(options);
  if (command == "verify") return verify_command(options);
  if (command == "chip2-map") return chip2_map_command(options);
  if (command == "audit") return options.against.empty() ? usage() : ocdisc_audit(options.positional[0], options.against, options.disc, options.only);
  return usage();
}
