// The Extras page's unlocks and rules: the three bit-set chunks of the collection file (layout, round trip, bounds, other chunks
// untouched), the shuffle's picks, the portrait gallery's grouping of the dialogue faces, and the jukebox's song titles (the title line
// keys, a mod.ini [Jukebox] section, the player's lines over the mods', the language fallback, lines that give no title).
#include <cstdio>
#include <set>
#include <string>
#include <vector>

#include "core/features.h"
#include "core/song_titles.h"
#include "save/extras_unlocks.h"
#include "ui/dialogue_box.h"
#include "ui/menu/extras.h"

using namespace oc;
using save::Collection;
using save::Unlock;

static int g_fail = 0;
#define CHECK(c) do { if (!(c)) { std::printf("FAIL line %d: %s\n", __LINE__, #c); ++g_fail; } } while (0)

static void test_bits() {
  Collection collection;
  CHECK(!save::unlocked(collection, Unlock::Song, 0));
  CHECK(save::unlock(collection, Unlock::Song, 0));
  CHECK(!save::unlock(collection, Unlock::Song, 0));
  CHECK(save::unlock(collection, Unlock::Song, 9));
  CHECK(save::unlocked(collection, Unlock::Song, 0) && save::unlocked(collection, Unlock::Song, 9) && !save::unlocked(collection, Unlock::Song, 8));
  const Bytes* songs = collection.chunk(save::kSongChunk);
  CHECK(songs && songs->size() == 2 && (*songs)[0] == 0x01 && (*songs)[1] == 0x02);
  CHECK(!save::unlock(collection, Unlock::Face, -1) && !save::unlock(collection, Unlock::Face, save::kUnlockBits));
  CHECK(!save::unlocked(collection, Unlock::Face, -1) && !save::unlocked(collection, Unlock::Face, 1000));
  CHECK(save::unlock(collection, Unlock::Face, save::kUnlockBits - 1));
  CHECK(collection.chunk(save::kFaceChunk)->size() == save::kUnlockBits / 8);
  CHECK(!save::unlocked(collection, Unlock::Song, 255) && !save::unlocked(collection, Unlock::Movie, 255));
  CHECK(save::movie_key(1, 19) == 19 && save::movie_key(2, 0) == 32 && save::movie_key(2, 10) == 42);
  CHECK(save::unlock(collection, Unlock::Movie, save::movie_key(2, 4)));
  CHECK(save::unlocked(collection, Unlock::Movie, 36) && !save::unlocked(collection, Unlock::Movie, 4));
  CHECK(collection.mark_enemy(3, Collection::kEnemyMet) && collection.enemy_met(3));
}

static void test_round_trip() {
  Collection collection;
  save::unlock(collection, Unlock::Song, 67);
  save::unlock(collection, Unlock::Movie, 33);
  save::unlock(collection, Unlock::Face, 91);
  collection.mark_enemy(7, Collection::kEnemyDefeated);
  const Collection back = Collection::parse(collection.serialize());
  CHECK(save::unlocked(back, Unlock::Song, 67) && save::unlocked(back, Unlock::Movie, 33) && save::unlocked(back, Unlock::Face, 91));
  CHECK(!save::unlocked(back, Unlock::Song, 33) && !save::unlocked(back, Unlock::Face, 67));
  CHECK(back.enemy_defeated(7));
  CHECK(back.serialize() == collection.serialize());
  // The tags as the file stores them.
  CHECK(save::kSongChunk == 0x474E4F53u && save::kMovieChunk == 0x49564F4Du && save::kFaceChunk == 0x45434146u);
}

static void test_shuffle() {
  u32 state = 0;
  CHECK(ui::shuffle_next({}, 3, state) == -1);
  CHECK(ui::shuffle_next({5}, 5, state) == 5);
  CHECK(ui::shuffle_next({5}, -1, state) == 5);
  const std::vector<int> songs = {1, 4, 9, 20};
  std::set<int> seen;
  int current = 4;
  for (int i = 0; i < 200; ++i) {
    const int next = ui::shuffle_next(songs, current, state);
    CHECK(next != current && (next == 1 || next == 4 || next == 9 || next == 20));
    seen.insert(next);
    current = next;
  }
  CHECK(seen.size() == songs.size());
  u32 first = 0, second = 0;
  CHECK(ui::shuffle_next(songs, 4, first) == ui::shuffle_next(songs, 4, second));
}

static void test_gallery() {
  const std::vector<ui::GalleryFace> faces = ui::gallery_faces();
  size_t ids = 0;
  std::set<std::string> arts;
  for (const ui::GalleryFace& face : faces) {
    ids += face.ids.size();
    arts.insert(face.art);
    for (const int id : face.ids) CHECK(face.art == ui::dialogue_face_art(id));
  }
  CHECK(ids == static_cast<size_t>(ui::kDialogueFaces));
  CHECK(arts.size() == faces.size());
  CHECK(faces.size() == 86);
  CHECK(faces.front().art == "00_seljyu" && faces.front().ids.size() == 1);
  bool placeholder = false;
  for (const ui::GalleryFace& face : faces)
    if (face.art == "kao00") placeholder = face.ids.size() == 7 && face.ids.front() == 83;
  CHECK(placeholder);
  CHECK(std::string(ui::dialogue_face_art(-1)).empty() && std::string(ui::dialogue_face_art(92)).empty());
}

static void test_song_titles() {
  using jukebox::parse_key;
  CHECK(parse_key("Name6") && parse_key("Name6")->song == 5 && parse_key("Name6")->language == -1);
  CHECK(parse_key("name12.FR") && parse_key("name12.FR")->song == 11 && parse_key("name12.FR")->language == 1);
  CHECK(parse_key("Name1.jp") && parse_key("Name1.jp")->language == 5 && parse_key("Name9999") && parse_key("Name9999")->song == 9998);
  CHECK(!parse_key("Name0") && !parse_key("Name10000") && !parse_key("Name") && !parse_key("Name-1") && !parse_key("Name6.ja"));
  CHECK(!parse_key("Name6.") && !parse_key("Name6x") && !parse_key("Title6") && !parse_key("Name.en") && !parse_key("Name 6"));

  // A mod's mod.ini: valid lines are kept in file order, the others are problems; the section is not a feature section.
  const features::Manifest mod = features::parse_manifest(
      "[Mod]\nName=Titles\n[Jukebox]\nName6=Mod Six\nName6.fr=Six du mod\nName7=Mod Seven\nName8.de=Acht\nName9=\nTrack3=x\nName4.xx=y\n");
  CHECK(mod.sections.empty() && mod.problems.size() == 3);
  CHECK(mod.jukebox.size() == 4 && mod.jukebox[0].first == "Name6" && mod.jukebox[3].second == "Acht");
  const features::Manifest other = features::parse_manifest("[Jukebox]\nName7=Other Seven\nName10=Other Ten\n");
  CHECK(other.problems.empty() && other.jukebox.size() == 2);

  // The player's lines first (a repeated key keeps its last title; bad lines give nothing), then the mods in list order.
  jukebox::Titles titles;
  const std::vector<std::pair<std::string, std::string>> player = {
      {"Name6", "Old"}, {"Name6", "Player Six"}, {"Name11.jp", "\xE5\x8D\x81\xE4\xB8\x80"}, {"Volume", "3"}, {"Name12", ""}};
  CHECK(jukebox::add(titles, player) == std::vector<std::string>({"Volume", "Name12"}));
  CHECK(jukebox::add(titles, mod.jukebox).empty());
  CHECK(jukebox::add(titles, other.jukebox).empty());
  CHECK(titles.songs.size() == 5);
  // The player's title of song 6 wins over the mod's, its French one included.
  CHECK(jukebox::title(titles, 5, 0) == "Player Six" && jukebox::title(titles, 5, 1) == "Player Six");
  // The first mod in the list wins song 7; song 10 only the second mod names.
  CHECK(jukebox::title(titles, 6, 0) == "Mod Seven" && jukebox::title(titles, 9, 3) == "Other Ten");
  // A language's own title, else the language-less one, else none.
  CHECK(jukebox::title(titles, 7, 3) == "Acht" && jukebox::title(titles, 7, 0).empty() && jukebox::title(titles, 7, -1).empty());
  CHECK(jukebox::title(titles, 10, 5) == "\xE5\x8D\x81\xE4\xB8\x80" && jukebox::title(titles, 10, 0).empty());
  CHECK(jukebox::title(titles, 11, 0).empty() && jukebox::title(titles, 40, 0).empty() && jukebox::title(titles, 5, 9) == "Player Six");
}

int main() {
  test_bits();
  test_round_trip();
  test_shuffle();
  test_gallery();
  test_song_titles();
  if (g_fail) {
    std::printf("%d failure(s)\n", g_fail);
    return 1;
  }
  std::printf("extras: all passed\n");
  return 0;
}
