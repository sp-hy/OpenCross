# opencross.ini

OpenCross keeps every user setting, the developer/automation switches and the Esc settings window's geometry in one INI file. This document describes the file location, how it is read and written, and every key (`src/platform/config.*`, `src/app/app_boot.cpp`). Mods and the `Dump*` keys also appear in `docs/formats/mods.md`; the save folder in `docs/formats/save.md`.

## 1. Location, lifecycle, syntax

* **Location.** `opencross.ini` next to the exe. `--config <file>` (anywhere on the command line, followed by a path) uses that file instead; the path is made absolute. A `--config` ini (a route or test) is read only: settings changed during the run, the settings window's geometry and new mod lines are never written back to it. `--profile <dir>` (followed by a folder, made when missing) uses `opencross.ini` in that folder as the player's own ini: it is written like the default one, the log goes to `opencross.log` there and a relative `SaveDir` is taken from that folder (a second copy of the game with its own multiplayer `PlayerId`, `tools.md` section 6.4).
* **Log file.** With the default ini the log is `opencross.log` next to the exe and is written only when `[Debug] Log=1` (Debug builds always log). With `--config` the log is the ini's path with the extension replaced by `.log`, and is always written.
* **First launch.** If the file is missing or cannot be opened, the engine starts with the first-launch values of section 3 and writes the file at once. After the window exists it sets `[Game] Language` from the OS locale and writes the file again.
* **When it is saved.** Every change made in the Esc settings window (all tabs, including the window's own position, size and tab), F6 (art mode cycle), F7 (widescreen toggle), Alt+Enter (`WindowMode`, see section 2) and the Debug tab's *Write log file* box. There is no save on exit. A write that fails is logged as a warning.
* **Session-only keys.** RDE's five play-time toggles, `[Game] FastMode` / `SlowMode` and `[Cheats] NoEncounters` / `BattleBoost` / `AutoBattle`, are never written, and with the default ini every launch starts with them off (an older build's file may still hold them; they are ignored and the next save drops them), as RDE keeps them only in memory. A `--config` ini may set them (tests); `ocbattleview` reads them only from its `--config` ini. The hotkeys F1-F5 (and the pad equivalents) and the Cheats tab change them for the session only.
* **Rewrite, not patch.** Saving rebuilds the whole file from the in-memory settings: comments and key order of a hand-edited file are not preserved, unknown sections and keys are dropped, and the file starts with the one-line comment `; OpenCross settings. Leave GameDir/SaveDir empty to auto-discover.` The file is written with LF line endings.
* **Parsing (`Ini`).**
  * A UTF-8 byte order mark at the start of the file is skipped. A line is trimmed of spaces, tabs and `\r`. Empty lines and lines starting with `;` or `#` are skipped. A comment must be a whole line; text after a value is part of the value.
  * `[Name]` starts a section (the name is trimmed; a line with `[` but no `]` is skipped). `key=value` splits at the first `=`; both sides are trimmed; a line without `=` is skipped.
  * Section and key names are case-sensitive and compared exactly. A repeated key keeps the last value; a repeated section merges into the first. Keys before any section header belong to the unnamed section, which no setting reads.
  * Booleans are read by `parse_bool`: `1 true yes on` are true, `0 false no off` are false (lowercase only); anything else keeps the default. Booleans are written as `1` / `0`.
  * Integers that do not parse keep the default. Floats are read with `strtof` and written with two decimals.
  * Keys that are not read by `Config::load` are ignored. Choice values that match no name keep the default unless stated in a table.
* **Missing keys.** Every key is read with the in-memory default as the fallback, so an ini may hold any subset of the keys.

## 2. Keys

Sections are listed in the order `Config::save` writes them; keys in each table are in written order. "Default" is the value the struct holds before the file is read (what a `--config` ini reads; the player's ini and first-launch overrides are in section 3). "Written" notes keys that are saved only conditionally.

### 2.1 `[Paths]`

| Key | Default | Values / clamp | Meaning |
|---|---|---|---|
| `GameDir` | empty | folder containing `data\cdrom.dat` | Game install. Used only if it holds `data\cdrom.dat`; otherwise (and when empty) the exe folder and up to 12 parent folders are searched. |
| `SaveDir` | empty | folder | Folder holding the save file. Non-empty = that folder; a relative one (`savee`, `..\saves`) is taken from the folder of `opencross.exe` (of the `--profile` folder in such a run), except in `--config` runs, where it is taken from the working folder (the routes' `tmp`). Don't start it with `\`, which means the root of the drive. Empty = the newest `Documents\My Games\CHRONO CROSS  THE RADICAL DREAMERS EDITION\Steam\<id>` folder that contains a `save.dat`; else the current Steam user's folder (registry, then `loginusers.vdf`); else the most recently modified `Steam\<id>` folder; else `saves` next to the exe. Playing from the PS1 discs, empty = `%LOCALAPPDATA%\OpenCross\saves\jp` or `\usa` by the discs' build. |
| `SaveFile` | `save.dat` | file name | Save file name inside `SaveDir`. Written only when it differs from `save.dat`. Automated runs point it at a scratch copy. |
| `Source` | `auto` | `auto rde disc` | Where the game data comes from. `auto`: the RDE install (`GameDir` and its search); else the images `Disc1` / `Disc2` name and those in `DiscDir`; else the disc images next to `opencross.exe`; else the discs in the optical drives; the first of these that has a Chrono Cross disc is used, and with none the "no game files found" screen shows. `rde` searches only the install, `disc` skips it (tests use `disc`). Images are recognised by their content, never by their name. An unknown value keeps `auto`. Playing from the discs fixes the art (classic), `[Audio] BgmSource` (`original`), `[Game] Language` (the discs' language) and `[Game] Portraits` (`1999`) for the run; the ini keeps the player's values. The discs' screens are always drawn at their PS1 size (`Ps1ResUi`). |
| `Disc1` | empty | file | The player's image of PS1 disc 1 (`.cue`, `.chd`, `.iso`, an `.m3u` or multi-disc `.pbp` naming both, ...). Empty = not set. A file that holds disc 2 serves as disc 2. The not-found screen's Browse... writes it. |
| `Disc2` | empty | file | The image of disc 2, as `Disc1`. |
| `DiscDir` | empty | folder | A folder whose image files (not its subfolders) are searched for the discs. Empty = not set. |

### 2.2 `[Video]`

| Key | Default | Values / clamp | Meaning |
|---|---|---|---|
| `Aspect` | `4:3` | `4:3 16:10 16:9 21:9 32:9 System` | Aspect ratio the settings window's Resolution list is filtered by. If missing or not one of the names, the first entry matching the stored `Width` x `Height` within 3.5 % is taken (`System` matches any). |
| `Width` | 1280 | min 320 | Window width (windowed) or the requested display mode width (exclusive). |
| `Height` | 960 | min 240 | Window height, as `Width`. |
| `WindowMode` | `windowed` | `windowed borderless exclusive` | Fixed-size window / desktop-size fullscreen window / fullscreen with the display mode closest to `Width` x `Height`. Alt+Enter (either Alt, main or keypad Enter) switches a fullscreen mode to `windowed` and `windowed` to the fullscreen mode last used in the session (the ini's at start, else `borderless`), applies it at once and saves the ini; the Enter of the chord never reaches the game as a confirm, and routes and replays ignore it. RDE's window procedure does the same with its own modes (fullscreen to window, window or borderless to fullscreen). RDE's borderless window keeps the configured size and can be dragged with the left button; OpenCross's borderless window always fills the display, so it has no drag. |
| `Display` | 0 | min 0 | Monitor index (0 = primary). |
| `VSync` | 1 | bool | Wait for the display refresh. |
| `Driver` | `auto` | `auto`, `vulkan`, `direct3d12` | Graphics backend. `auto` is read as empty (the library's choice); any other value is passed on as the driver name. If the driver is unavailable a toast names the one in use. |
| `FrameCap` | 0 | 0..1000 | Rendered frames per second limit; 0 = unlimited. The settings window offers 0, 30, 60, 75, 120, 144, 165, 240. Not applied in routes and replays. |
| `Filter` | `bilinear` | `nearest bilinear` | Texture sampling of the 3D models, battle stages and title sea, in every art mode. |
| `FilterRooms` | `nearest` | `nearest bilinear` | Sampling of the room background tiles. |
| `FilterEffects` | `bilinear` | `nearest bilinear` | Sampling of the field and battle effect sprites. |
| `FovDeg` | 35 | 30..110 | Horizontal field of view, in degrees of the 4:3 picture, of the battle and the title sea. 35 is the PS1 view; field rooms always keep the PS1 view. |
| `WideHud` | `full` | `default 16:9 full` | Widescreen only. `default` = the layout of the battle HUD, main menu, party screen, battle results and shops stays on the 4:3 canvas (shown as "4:3" in the window); `16:9` = spread to at most a 16:9 frame's width; `full` = to the window's edges. The backdrop of those screens covers the window's width in every setting (`rules/menus.md` section 16). An unknown value keeps the default. |
| `WideEdgeFade` | 4 | 0..96 | Widescreen only: fade the room picture's cut edge to black over this many layer pixels; 0 = hard cut. |
| `Widescreen` | 0 | bool | The field, world map, battle and title sea fill the window's width, and so does the backdrop of the main menu, party screen, shops, name entry, battle results and monster picker; the title menu, slot lists, user guide, dialogue, logo and movies stay 4:3. Off = 4:3 with black bars. F7 toggles it. |
| `ArtMode` | `hd` | `hd original modded` | Art set: RDE's HD assets / the PS1 disc assets / HD plus the mods and OpenCross's own improvements. `classic` is accepted as an alias of `original`. Any other value reads as `hd` and logs a warning. F6 cycles it. |
| `Ps1ResGraphics` | 0 | bool | "Retro look": draw the field picture, battle 3D and title sea (backgrounds, models, effects) at the PS1's 320 x 224 and scale up with sharp pixels. |
| `Ps1ResUi` | 0 | bool | "Retro look": draw the menus, shops, title menu, name entry, Continue and party screens at their PS1 display size, and the battle HUD, results, pause screen and dialogue windows in the 320 x 224 picture, scaled up with sharp pixels. In original art the menus use the PS1 disc textures. Playing from the PS1 discs those screens are always drawn at their PS1 size, and this key decides only the menus' 3D models (the Status screen's character): on, in the PS1-sized picture; off, at the window's resolution. |
| `RenderScale` | 1.00 (player's ini 2.00, section 3) | `0.5 0.75 1 1.5 2 3 4` | Resolution of the 3D pictures as a multiple of the output (with `Ps1ResGraphics`: of the 320 x 224 PS1 picture). The stored value snaps to the nearest listed value. |
| `Ps1Jitter` | 0 | bool | Integer vertex snapping and affine texture mapping in the 3D passes. |
| `LegacyFieldModels` | 1 | bool | "Retro look" (*Use legacy models in field*): the field actors keep their field models. Off (the player's ini default, section 3), the HD models in fields: field actors wearing a character's field model (model bytes 0..0x32: the party, an NPC wearing a room's own copy of a character's field model, and the remote parties' members) are drawn with that character's menu model (the Status screen's, `model.md` section 12) as tall as the field model (feet to the top of the head and hair, held props not counted), posed every frame by the field model's animation (`docs/architecture.md`, HD models in fields). The menu model's own part flags apply; a prop built into its mesh that the field model does not carry is not drawn (Nikki's guitar, Korcha's oar, Janice's drum, Pierre's shield), and a piece whose field piece the actor's animation hides is hidden with it; its stock-environment parts draw with their own texture, as there is no environment page in the field. All 51 menu models are used: 14 matched automatically, the other 37 by a hand-made joint pairing (`occ menu-rigs` lists which; `occ menu-rigs --audit`, `occ menu-rigs --motion` and `opencross modelview --sheet` check them over every field clip). Pieces only the menu model has ride on their parent joint (NeoFio's vines hang from her forearms). Story NPCs and field enemies whose battle model is more detailed than their field model (Solt, Peppor, the Acacia and Porre privates and sergeants, the Polis Police robot, Dario, Dark Serge and 19 enemies, `docs/architecture.md`) are drawn with that battle model the same way, known by their field mesh in every room; the Porre soldiers' battle rifle takes the field rifle's place (drawn only while the field rifle is), and a prop only the field model has (Radius's cane, the mounted Dragoon's lance, the Fossicker's shovel) is carried over onto the detailed body. Simulation, attach points, collision and scripts still use the field model. On, a character's own field model is still drawn this way in its all-uses model file when a mod has one (`mods.md` 7.3). |
| `Msaa` | 1 | 1, 2, 4, 8 | Multisample antialiasing of the window-resolution pictures. The stored value is rounded down to a listed level; the GPU layer lowers it to what the hardware supports. |
| `Anisotropy` | 1 | 1, 2, 4, 8, 16 | Anisotropic filtering of the bilinear 3D textures. Rounded down to a listed level. |

### 2.3 `[Game]`

| Key | Default | Values / clamp | Meaning |
|---|---|---|---|
| `FastMode` | 0 | bool | RDE fast mode (F2, pad RT). Session-only (section 1). Only the field and battle loops run faster; menus, shops, name entry, the title, the results, FMVs and play time keep normal speed; message text reveals 2.25 times as fast and its waits last 1/8; sound effects tick as fast as the loop (`docs/architecture.md` 2.4). |
| `SlowMode` | 0 | bool | RDE slow mode (F1, pad LT). Session-only (section 1). Read as off when `FastMode` is on; the two are exclusive. The same loops as `FastMode` run slower; message text reveals at half speed and its waits last twice as long. |
| `Steam` | 0 | bool | Connect to Steam as the game: presence and achievements (General tab). `--config` runs and `OC_QUIET` runs never connect. |
| `Achievements` | 0 | bool | OpenCross's own achievement set (`rules/oc_achievements.md`; the Achievements row of the OpenCross menu's Achievements Options page, `rules/menus.md` 17.9). Off: nothing is evaluated and no popup shows; the Achievements page still lists the stored unlocks. With `OpenCrossMenu` off it is set in the ini only. The player's ini reads a missing key as 1 (section 3). |
| `HideAchievementNotices` | 0 | bool | No unlock notice (the Hide notices row of the same Options page): neither OpenCross's popup nor the Steam achievement toast shows. Achievements are still earned and listed. With `OpenCrossMenu` off it is set in the ini only. The player's ini reads a missing key as 1 (section 3). |
| `OpenCrossMenu` | 0 | bool | QoL tab, Menus and shops (*OpenCross menu*). The OpenCross row of the main menu (`rules/menus.md` section 17) with its four entries: the Chronicle group of record pages (Bestiary, Characters, Elements, Key items, Treasure, Options), field battles adding what the party meets, beats and receives to the collection file, and loads and saves adding the characters, elements and key items the game holds (`save.md` section 13.1); the Extras group (Jukebox, Theatre, Portraits, Models, Options) and play adding the songs heard, the movies started and the dialogue faces shown to the collection file; the dialogue log (`rules/menus.md` section 17.7): every finished message window, story lines in battles included, in its window over the field (L, pad RB + Back) and as the Dialogue log entry, kept in the log file (`save.md` section 13.2, the newest 1,000 entries; a `--config` run never writes it); the Achievements page of OpenCross's own achievements with its Options page (`rules/menus.md` sections 17.9, 17.10; the set itself is `Achievements`); and the room-script scan the record pages read, started in the background. Only what shows depends on it: the collection file and the dialogue log are kept whether it is on or off, so turning it on later shows everything met, heard and read before. Off: the stock six-row menu and no scan. On in the player's ini (section 3). |
| `RecordsShowAll` | 0 | bool | The Chronicle's Options page (*Show all*, `rules/menus.md` 17.9). The record pages show every entry as met and beaten, with all its loot. Nothing recorded changes. |
| `RecordsHints` | `off` | `off hints full` | The Chronicle's Options page (*Hints*). What the Characters, Elements, Key items and Treasure pages tell of what has not been found: `off` only the "Missed" marks; `hints` where a character joins or a thing is given, the "Closes soon" warning and the unopened treasures of an area; `full` also how and until which story point, and what each unopened treasure holds (`rules/menus.md` 17.6). A word that is none of these keeps the default. |
| `ExtrasUnlockAll` | 0 | bool | The Extras' Options page (*Unlock all*). The Extras pages show every song, movie, portrait and model as unlocked. Nothing recorded changes. |
| `GridPresets` | 0 | bool | QoL tab, Menus and shops (*Element grid presets*). The element grid editor's third pair of label rows, Save Preset / Load Preset: three slots per character kept in the collection file (`save.md` section 13.1, `rules/menus.md` section 5). Off: the editor has the original's two pairs. Read every frame; off in the player's ini too. |
| `AutoSave` | 1 | bool | RDE's auto-save (card 1, slot 0) on every location change. A `--config` run with an empty `[Paths] SaveDir` (which finds the player's own save folder) keeps it off. |
| `PadShortcuts` | 1 | bool | General tab, Controls section (*Pad shortcuts*). RDE's controller shortcuts: LT slow mode, RT fast mode, an L3 tap No encounters, an R3 tap Battle boost, L3 + R3 Auto battle (`docs/tools.md` 4.1). Off: the triggers and stick clicks switch none of them; the F1..F5 keys still do, and the LT + L3 chord still opens and closes the settings window. Read every frame. |
| `CameraRelative` | 0 | bool | QoL tab, Field and messages (*Camera-relative Movement*). Field movement follows the room camera: up on the stick or the arrows walks along the camera's up axis on the floor (its forward row projected on XZ), the other directions turn with it. Off: the game's headings plus the room's control yaw (op 63). Read every frame. |
| `AutoAdvance` | 0 | bool | QoL tab, Field and messages (*Auto-advance messages*; *Auto-advance delay* while it is on). A field message window that waits for confirm with nothing else to take (no choice list, number entry or button panel) goes on by itself after a reading pause that grows with the text read, and not before a playing voice line has ended; confirm still goes on at once, and messages the script times (`{wend(n)}`) are untouched (`text.md` 7.8). Read every frame. |
| `RetryBattle` | 0 | bool | QoL tab, Battle (*Retry lost battles*). A wipe that would end the game (`docs/rules/battle.md` 7.5) offers Retry, Retry after changes or Give up before the game over (7.6). Losable battles end as the story has them. |
| `PartyHpBars` | 0 | bool | QoL tab, Battle (*Party HP bars*). Each party panel of the battle HUD gets an HP bar above its HP digits, built like the stamina bar; it shows the HP the damage and heal numbers have shown (`docs/rules/battle.md` 6.11). Off: the panels as the game draws them. Read every frame. |
| `BarChangeFlash` | 0 | bool | QoL tab, Battle (*HP and stamina change flash*). The party HP bars, the stamina bars and the enemy HP bars show a loss in red and a gain in green for half a second before the bar settles (`docs/rules/battle.md` 6.12). Off: the bars change at once. Read every frame. |
| `AutoAdvanceDelay` | 100 | 25..300 | The auto-advance pause in percent of the standard one, 1 s plus 1/25 s a glyph (1/12 s in JP; `text.md` 7.8); the slider under *Auto-advance messages*, shown while it is on. |
| `FastRate` | 0 | 0..5; 1 reads as 0 | Fast mode speed. 0 = RDE's (4x in the field, 2x in battle); 2..5 = that many times in both. |
| `SlowRate` | 50 | 10..90 | Slow mode speed in percent of normal, in the field and in battle. In the field, one 1/30 s stretch every 10 s (every 300th field frame) runs at normal speed. |
| `Language` | `en` | `en fr it de es jp` | Dialogue and menu text language. Stored as given; an unknown value is logged at boot and `en` is used. |
| `Portraits` | `2021` | `2021 1999` | RDE face art set; any other value reads as `2021`. |

Movies stay at normal speed in both speed modes, and both are off in room 386 (zel_a12i) and the battles launched from it (RDE tests the room, not the battle id, so the Radius tutorial, battle 386 from alu_a04f, is not locked): the factor is 1 there and the speed hotkeys are swallowed.

### 2.4 `[Mods]`

| Key | Default | Values / clamp | Meaning |
|---|---|---|---|
| `DumpStages` | 1 | bool | "Dump all textures" includes the battle stage textures. |
| `DumpTitle` | 1 | bool | ... the title 3D scene textures. |
| `DumpRooms` | 1 | bool | ... the room 3D meshes and the models in them. |
| `DumpModels` | 1 | bool | ... the character and monster models. |
| `DumpWeapons` | 1 | bool | ... the battle weapons. |
| `DumpEffects` | 0 | bool | ... the effect sprite sheets and meshes (large). |
| `DumpModelSource` | 0 | bool | With `DumpModels`: the models at their 1x size, the art RDE's 4x images were upscaled from, under the same file names (`mods.md` section 7). |
| `<mod name>` | `1,modded` | `<enabled>,<loadon>` | One line per mod of `<GameDir>\mods` (a folder, or a `.zip` `.7z` `.rar` `.dat` file, by its full name), in priority order (top wins). |

* **Mod line.** `<mod name>=<enabled>,<loadon>`: `enabled` is read with `parse_bool` (a value without a comma is `enabled` alone, `loadon` then `modded`); `loadon` is `modded`, `sd`, `hd` or `all` (a mod's game data loads in every art mode), kept as text here and interpreted by the mod manager (`docs/formats/mods.md`). Mods absent from the list are appended in name order with `1,modded`; lines whose mod no longer exists are dropped on the next save.
* The `Dump*` keys share the section with the mod lines and are never treated as mod names, except as noted in section 5. `DumpTextures` and `ReplaceTextures` are skipped on load and dropped on save.
* **`[Features]`**: the player's settings of the engine features mods turn on (`docs/formats/mods.md` section 8): `<Feature>.<Setting>=<value>`, for example `PartySwap.Enabled=0`. They win over every mod's `mod.ini` and are read at launch; the `Randomizer` lines also whenever the Mods tab changes them (the randomizer follows at once, `mods.md` section 8.1). The randomizer is on while any of `Randomizer.Items`, `Elements`, `Enemies`, `StartGear` or `StartElements` is 1 (all default 0); a `--config` ini that turns one on (a route testing it) gets its plan as the game would. A `Randomizer.Enabled=0` line from an older ini turns them all off. Lines are kept as written; one the build has no feature or setting for is reported in the log and ignored.
* **`[Jukebox]`**: the player's titles for the songs of the Extras jukebox, which the game data does not name: `Name<N>=<title>` (every language) or `Name<N>.<language>=<title>` (one of `en fr it de es jp`), N the number the jukebox shows (the song id + 1). The same lines as a mod's `mod.ini` `[Jukebox]` (`docs/formats/mods.md` section 8, which gives the rules); a song the player gives any title has the player's titles only, whatever the mods give. Read at launch, kept as written; a line that gives no title (another key, an empty title) is logged (`extras: [Jukebox] <key> gives no song title`) and ignored. Mods off (`--config`, a scripted run), these are the only titles. Example: `Name6=Home World`, `Name6.fr=Monde natal`.

### 2.5 `[Enhancements]`

Improvements, independent of `Ps1ResGraphics` and `Ps1ResUi`; each is also a checkbox in the Graphics tab (`AutoHideCastHud`, `HideFeatureIcons` and `EquipCompare` in the QoL tab). The Graphics tab's four (`RetainBattleScenery`, `FullPrecisionEffects`, `Lighting`, `EdgeBlend`) are on by default in the player's ini (section 3); `ElementSymbols` is off in every ini; the Default column is the member default a `--config` ini reads.

| Key | Default | Values / clamp | Meaning |
|---|---|---|---|
| `AutoHideCastHud` | 0 | bool | QoL tab, Battle (*Hide menus during casts*). Hide the battle HUD, menus and windows during element, tech and summon casts (as pad Select held). The cast header naming the spell stays for the first 2 seconds, then fades over half a second. |
| `HideFeatureIcons` | 0 | bool | QoL tab, Interface (*Hide cheat and speed icons*). The play-time feature icons (auto battle, battle boost, encounters off, slow, fast; `text.md` 10.2) are not drawn; the toggles, their hotkeys and the AUTO SAVE strip work as before. |
| `EquipCompare` | 0 | bool | QoL tab, Menus and shops (*Compare gear in shops*). The blacksmith's forge, break down and sell lists and the trading post's goods list show, for a highlighted weapon, armour or accessory, the party's faces with the stats it would change against what each wears now, who else could wear it, and a page button (item key / pad Square) through every available character (`rules/menus.md` section 8, *Gear compare*). Off by default in the player's ini too. |
| `RetainBattleScenery` | 0 | bool | Keep the battle stage's intro-only scenery layer for the whole battle. |
| `FullPrecisionEffects` | 0 | bool | Effect sprites keep the half 5-bit colour level the PS1 loses to rounding, as RDE draws them (`room_effects.md` 4.3): brighter faint glows that pulse about twice as hard when one object ends and the next grows in. Off: the PS1's average loss, without its steps. |
| `Lighting` | 0 | bool | Key light on field and battle characters, bright spell effects light the battle units and stage, and units cast shadows of their real shape on the floor: in battle from the stage's sun and spells (`battle_stage.md` 8.3.2), in the field straight below them (`docs/rules/field_actors.md` section 7), on the status screen along the PS1 flat shadow's own ray; the title's manta rays and turtle cast theirs straight down onto the sea floor (`title_scene.md` 2.1.1). The battle floor also darkens smoothly per vertex with distance; off = the stepped PS1 look. |
| `EdgeBlend` | 0 | bool | Cross-fade the faces along texture seams of the battle stage and title meshes. |
| `ElementSymbols` | 0 | bool | Graphics tab. A themed icon beside each of the six element colours wherever the game shows one (element grids and lists, shops, the battle element menu and field ring, the innate colour of the Status and party screens): flame (red), water drop (blue), leaf (green), lightning bolt (yellow), star (white), crescent moon (black). Drawn as vector shapes in every art mode (`docs/rules/menus.md` section 18, `docs/rules/battle.md` section 12). |

### 2.5.1 `[Shaders]`

Opt-in shaders, off by default, in every art mode; the Graphics tab's *Character shaders* and *Full-screen shaders* sections (`Ssao` and `DepthOfField` are in the latter).

| Key | Default | Values / clamp | Meaning |
|---|---|---|---|
| `Characters` | `off` | `off realistic toon cel matcap` | Shading of the characters: the field actors, the battle units and their weapons, the status screen's model and the title's models (manta rays, turtle). From the key light: in the field, on the status screen and on the title the camera-relative one (above, toward the camera, a little from the left); in battle the stage's sun, the light the `Lighting` shadows fall from (`battle_stage.md` 8.3.2), which also lights unstyled units under `Lighting` (the `matcap` style keeps its view-based look). The styles: `realistic`: soft diffuse shading with a glossy highlight; `toon`: two tones with a smooth narrow step; `cel`: four soft bands; `matcap`: the shading of a painted sphere, `Matcap`. Parts without vertex normals keep their PS1 colours. On a styled character it replaces the `[Enhancements] Lighting` key light; the spell lights still apply. The formulas are in `docs/architecture.md` (Shaders). An unknown value keeps the default. |
| `Matcap` | `clay` | `clay metal ink`, or a mod's matcap name | The look of the `matcap` style: a built-in one or a mod's `shaders/matcaps/<name>.png` (`mods.md` section 9). A name no enabled mod provides draws `clay`. |
| `StyleStrength` | 1.00 | 0..1 | How much of the `Characters` style shows: the styled colour blended with the unstyled PS1 colour (0 = the PS1 colour, without the `Lighting` key light). |
| `Outlines` | 0 | bool | A dark outline around the characters (an inverted hull of their opaque one-sided parts, 0.6 PS1 pixels wide on screen times `OutlineWidth`). |
| `OutlineWidth` | 1.00 | 0..4 | The outline's width factor; 0 draws none. |
| `OutlineDepth` | 1 | bool | With `Outlines`: a character small on screen (far from the camera) gets a thinner outline, in proportion to its size below about 36 PS1 pixels, down to a quarter of the width (`docs/architecture.md`, Shaders). |
| `Rim` | 0 | bool | A rim light along the characters' edges, with any style. |
| `RimStrength` | 1.00 | 0..1 | The rim light's strength. |
| `SpellRim` | 0 | bool | With `Rim`, in battle: the rim takes the colour of the running spell's light. The spell lights are then worked out even with `[Enhancements] Lighting` off, but they light nothing else. |
| `CastGlow` | 0 | bool | In battle, a unit casting an element glows in the element's colour while the cast is charged and released (in over 15 ticks, out over 30); an element without a colour gives none, the all-colour element glows white. |
| `Fullscreen` | `off` | `off crt composite` | The main filter of the final full-frame pass. `crt`: scanlines, a phosphor mask and a vignette; `composite`: composite-video colour bleeding, dot crawl and a faint ghost. The settings window and toasts are excluded. The pause screen uses the same pass for its colour ramp whatever this key says. |
| `CrtMask` | `classic` | `classic aperture shadow` | With `crt`: the phosphor layout. `classic` is the faint triad of the original CRT filter; `aperture` strong vertical colour stripes; `shadow` triads shifted every other pair of rows. |
| `CrtCurvature` | 0 | bool | With `crt`: a barrel warp, black outside the tube. |
| `CrtGlow` | 0 | bool | With `crt`: bright parts glow into the scanline gaps. |
| `Grade` | `off` | `off film warm cold faded`, or a mod's LUT name | A colour grade after the filter. `film`: a gentle S-curve, warm highlights, cool shadows; `warm` / `cold`: a white-balance shift; `faded`: lifted blacks, lower contrast and saturation; a mod's `shaders/luts/<name>.png` (`mods.md` section 9). A LUT name no enabled mod provides draws no grade. |
| `Ssao` | 0 | bool | Ambient occlusion on the battle 3D picture (stage, units, weapons): creases and the floor around a unit's feet darken softly; the sky never does. Applied before the effect sprites, the HUD, menus and windows, which it leaves untouched. Off under `[Video] Ps1ResGraphics` (the PS1-resolution picture is drawn as without it). The method is in `docs/architecture.md` (Shaders). |
| `SsaoRange` | 2.00 | 0..10 | How far the ambient occlusion reaches, in multiples of the focus distance (the depth of field's focus, computed whether or not `DepthOfField` is on): past it the occlusion fades out over a further quarter, so distant scenery and sky geometry stay clean. 0 = no limit. |
| `DepthOfField` | 0 | bool | Depth of field on the battle 3D picture: what lies well behind or in front of the focus is blurred. The focus is the depth of the unit in the picture nearest the camera's look-at point in depth, eased as it changes, and a band around it stays sharp; with no unit in the picture the blur fades out. Effect sprites, the HUD, menus and windows stay sharp; same `Ps1ResGraphics` rule as `Ssao`. |
| `DofFocusRange` | 1.00 | 0.25..4 | The width of the sharp band around the focus and of the ramps to the full blur, a factor. |
| `DofStrength` | 1.00 | 0..2 | The blur radius, a factor; 0 draws no blur. |

The settings window shows an option's rows only while the choice it belongs to is selected: `Matcap` under the `matcap` style, `SpellRim` under `Rim`, the `Crt*` rows under `crt`. `StyleStrength` shows under a style other than `off`, `OutlineWidth` and `OutlineDepth` under `Outlines`, `RimStrength` under `Rim`, `SsaoRange` under `Ssao`, `DofFocusRange` and `DofStrength` under `DepthOfField` (sliders in percent).

### 2.6 `[Audio]`

| Key | Default | Values / clamp | Meaning |
|---|---|---|---|
| `Master` | 1.00 | 0..1 | Overall gain (music, sound effects and voices). |
| `Music` | 1.00 | 0..1 | Music bus gain. |
| `Sfx` | 1.00 | 0..1 | Sound effect bus gain. |
| `Voices` | 1 | bool | Play the voice lines of the mods' `voices` folders. |
| `VoiceVolume` | 100 | 0..100 | Voice bus gain in percent, on top of `Master`. |
| `BgmSource` | `remastered` | `remastered original` | RDE's HCA soundtrack / the PS1 AKAO sequences through the built-in synthesiser. Any other value reads as `remastered`. |
| `MusicResume` | 0 | bool | General tab, Audio section (*Resume music*). A looping field song cut off by a battle, a jingle or a scene's own song continues from where it stopped when the game starts it again less than 5 minutes (mixer time) later, on both sources (`audio.md` 2.8). Off: songs restart as in the original game. Read every frame. |

### 2.6.1 `[Multiplayer]`

Presence and chat with other players (`multiplayer.md`), the settings window's Multiplayer tab. Off by default. Runs with `--config`, `OC_QUIET` or `[Debug] Script` never connect, make no `PlayerId` and draw nothing of it.

| Key | Default | Values / clamp | Meaning |
|---|---|---|---|
| `Enabled` | 0 | bool | Connect to the server of `Server` while the game runs. The first enable writes a new `PlayerId`. |
| `Server` | `master` | `master other` | `master`: the public OpenCross server, `wss://opencross-multiplayer.sphy.workers.dev/ws` (fixed). `other` (the tab's "Local / other"): the address in `ServerUrl`. Any other value keeps the default. |
| `ServerUrl` | `ws://127.0.0.1:8787/ws` | `ws://` or `wss://` address | The server used with `Server=other`: one run on this machine (`multiplayer.md` section 6) or anyone's own. A `ws://` address must name this machine (`localhost`, `127.x.x.x`, `[::1]`); use `wss://` for any other. Empty: the tab shows "No server address" and nothing connects. |
| `Name` | empty | text | The name other players see (the server cuts it to 24 code points). Empty = the Steam display name: from the Steam connection while `[Game] Steam` is on, else as Steam last stored it for the current user in `<SteamPath>\config\loginusers.vdf` (`PersonaName`), else `Player`. |
| `PlayerId` | empty | 32 lower-case hex digits | The install's random identity (128 bits from the system's random generator), made when multiplayer is enabled and the value is not of this form. Sent only in `hello` to the Master; another server gets an id derived from it and its address (`multiplayer.md` section 2). |
| `ShowPlayers` | 1 | bool | Draw the other players' parties in the room. |
| `MaxParties` | 8 | 1..32 | At most this many remote parties are drawn, the nearest to the camera's target. |
| `Translucent` | 0 | bool | Draw the remote parties see-through. |
| `ShowLabels` | 1 | bool | Each remote leader's name and Star Level above it. |
| `HideGlobalChat` | 0 | bool | The chat panel shows only room chat and private lines, and the input line has no Global option (Tab does not switch to it). |
| `ChatBubbles` | 1 | bool | A room chat line also shows in a bubble over the speaker's party, the player's own included (`multiplayer.md` section 7). |
| `Chat` | `new` | `always new hidden` | When the chat panel shows while not typing: `always` the last 8 lines; `new` a line for 10 s after it arrives, fading over its last 2 s; `hidden` never. Any other value keeps the default. |
| `MuteHidesParty` | 1 | bool | A muted player's party is hidden as well as their chat. |
| `Challenges` | 1 | bool | "Receive battle challenges": other players may challenge this one to a battle (`multiplayer.md` section 8). Off: the server refuses challenges to this player and the client answers any that arrive with `off`. |
| `AdminToken` | empty (not written) | text | The server's `ADMIN_TOKEN` (`multiplayer.md` section 6). Set by hand; the tab has no field for it. Sent only in `hello`, and only to the Master server (never to a "Local / other" address, whose operator would see it); when it matches, the server marks this player's chat lines and every client shows the name in red. |
| `Muted` | empty | comma list of `pid`s | The muted players (the tab's Mute buttons). Spaces around an entry and empty entries are dropped. |

### 2.6.2 `[Guide]`

The guide overlay (QoL tab, Interface; architecture.md section 7). Off by default.

| Key | Default | Values | Meaning |
|---|---|---|---|
| `Enabled` | 0 | bool | Shows the Guide row in the settings and lets `` ` `` (pad LB + RB) show the overlay. Ticking the box in the settings reads the guide list from the site again; otherwise the cached list is used. Turning it off closes the overlay and the browser. |
| `Url` | empty | address | The guide the overlay shows: the address of a guide in the game's GameFAQs list. Empty: none picked (the overlay says so). Picking one in the Guide row downloads it unless the cache already has it; a cached guide is never downloaded again. |

### 2.6.3 `[CrossWalk]`

The CrossWalk companion host (`crosswalk.md`). The feature itself is `[Features] DualScreenCompanion.Enabled`.

| Key | Default | Values / clamp | Meaning |
|---|---|---|---|
| `Enabled` | 0 | bool | Opens the listener in a `--config` run too. A run with the player's ini always listens. |
| `Port` | 18766 | 1..65535 | The loopback port. |
| `IntervalMs` | 250 | 50..10000 | How often the snapshot is published, in milliseconds. |
| `DualScreenHandshake` | 0 | bool | Set by the first power-on from a companion, which also turns `DualScreenAstralFmv` on. Later power-ons leave that setting alone. |

### 2.7 `[Debug]`

Developer and automation switches, read once at boot (except `Log` and `Panels`, see section 4). Keys marked "conditional" are written only when set (non-empty / non-zero).

| Key | Default | Values / clamp | Meaning |
|---|---|---|---|
| `Room` | empty | room name; conditional | Start in this field room instead of the title. The default debug room is `alu_a01f`. |
| `Flow` | empty | `title name slots opening field`; conditional | Start screen. Empty = `title`, or `field` when `Room` is set, a sweep or replay runs, or `Battle` is set. `field` = no flow screens. An unknown name is logged and the title is used. |
| `Seed` | 0 | min 0; conditional | Seeds every RNG (field, battle, effects) for reproducible runs; 0 = unseeded battles / effects. |
| `Screenshot` | 0 | bool | Save the first rendered frame as `screenshot.png` (`screenshot_dialogue.png` with `AutoWalk`) next to the exe. |
| `AutoWalk` | 0 | bool | Walk the player to the target NPC and press the action key at `AutoActionTick`. |
| `AutoActionTick` | 200 | int | Tick at which `AutoWalk` presses the action key. |
| `AutoTarget` | -1 | int | Entity index `AutoWalk` goes to; -1 = the nearest NPC with an `ON_ACTION` script. |
| `ScreenshotTick` | -1 | int | Tick of the screenshot; -1 = 40, or `AutoActionTick` + 90 with `AutoWalk`. |
| `ExitAfterScreenshot` | 0 | bool | Quit once the screenshot is written. |
| `Log` | 0 | bool | Write `opencross.log` next to the exe (Debug tab checkbox, hidden when logging is forced). |
| `Panels` | 0 | bool | Open the field debug panels (Debug tab) at start; F8 toggles the tab. |
| `Entrance` | 0 | int | `ROOM_PARAM` (entrance record) the debug room is entered with. |
| `AutoConfirm` | 0 | int | Press confirm every N ticks while a dialogue is open; 0 = never. |
| `AutoTeleport` | 0 | bool | Put the player next to the target at once instead of walking. |
| `SweepTicks` | 0 | int | Load every room in turn, run it for N ticks, log failures, then exit; 0 = off. |
| `SweepTalk` | 0 | int | With `SweepTicks`, also run every entity's `ON_ACTION` / `ON_COLLISION` for N ticks. |
| `ShowMessage` | -1 | int | Open this dialogue message of the debug room at tick 30; -1 = off. |
| `ShowChoice` | -1 | int | Make lines 0..N the in-window choices; -1 = plain message. |
| `ShowChoiceFirst` | 0 | int | First choice line (operand high nibble). |
| `ShowFace` | -1 | int | Force this portrait (face) id on the message; -1 = the scripts' own. |
| `ShowFlags` | 0 | int | Window flags of the message: the dialog op's flag byte (2 = the fixed window, `fieldscript.md` section 9) in the low byte; 0x800 / 0x1000 put the portrait on the right / left. |
| `Battle` | -1 | int | Start directly in the battle with this encounter scene id; -1 = off. |
| `BattleAuto` | 0 | bool | The battle plays itself (the player's auto battle rule: each PC attacks its remembered target) and the results pages confirm themselves. |
| `Showcase` | 0 | bool | With `Battle`: every playable character on stage, free camera on. |
| `ShowcaseStage` | -1 | int | Battlefield `bg_NN` used by `Showcase`; -1 = the scene's own. |
| `Script` | empty | file path | Route script of timed inputs and commands; the run exits when it ends. |
| `ScriptMods` | 0 | bool | A scripted or `--config` run keeps the enabled mods and their `mod.ini` features (otherwise it runs the game as shipped): for routes that test a mod's rooms or features. |
| `ScriptSpeed` | 2 | min 1 | Simulation ticks per rendered frame while a route script runs. |
| `Control` | 0 | bool | With `Script`: the program that started OpenCross drives the run over stdin / stdout (seek to a tick, the frame out, restart), and the run waits for its commands instead of exiting at the end (`routes.md` section 8.1). |
| `DraftDir` | | path | Read only with `Control` and `Script`: a mod folder outside the game's `mods` folder, taken as one more mod, enabled in every art mode and first in priority, also without `ScriptMods` (the other mods stay off then): an editor's unsaved files for a run it drives (`reload` looks at it again). Never stored in `[Mods]`. |
| `ControlDepth` | 0 | bool | With `Control`: each frame comes with its depth image (`routes.md` section 8.1). The field is then drawn straight into the frame: PS1-resolution graphics, render scale, MSAA, the full-screen shader and the grade are off for the run. |
| `BattleParty` | empty | character ids | The standalone battle's party (`Battle`): character ids, slot 0 first (`0,1,22`); empty = Serge, Kid, Harle. |
| `BattleField` | -1 | int | The standalone battle's battlefield (stage `bg_NN`); -1 = `ShowcaseStage`, else the scene's own. |
| `BattleIntroLive` | 0 | bool | The standalone battle's stage intro plays live for the load's ticks instead of being fast-forwarded by the load (a stage previewer). |
| `HoldScripts` | 0 | bool | With `Control`: the room's scripts stop after its INIT; effects, background animation and the clock go on (`routes.md` section 8). |
| `SkipBattles` | empty | list | With `Control`: a battle the field asks for (A3 / C9) is not fought; after the hand-over it ends with a result (0 won, 1 lost, 2 fled; the field comes back as from a losable fight): `r,r,...`, the run's nth skipped battle takes the nth, later ones the last. Empty or -1 = fought (an empty value in a later ini layer clears an earlier layer's list); an item that is not 0, 1 or 2 is skipped. Also a `plan` key (`routes.md`). |
| `SkipMovies` | 0 | bool | With `Control`: a movie the field asks for (7E / D4) is over at once. Also a `plan` key. |
| `SkipMenus` | 0 | bool | With `Control`: a screen a script opens (a save point's menu, a shop, name entry; one a route's `request` opens too) closes at once, as when the player backs out of it. Also a `plan` key. |
| `ForceBranches` | empty | `<pc>:<to>,...` | With `Control`: after the field script instruction at `<pc>` runs, its record goes on at `<to>` (decimal script addresses; `routes.md` section 8). |
| `Record` | empty | file path | Write the session's inputs to this file (replayable). Ignored while replaying. |
| `Replay` | empty | file path | Replay a recorded session; its room and entrance replace `Room` and `Entrance`. |

### 2.8 `[Ui]`

| Key | Default | Values / clamp | Meaning |
|---|---|---|---|
| `SettingsX` | -1 | int | Settings window x in unscaled logical units (pixels / UI scale); -1 = centred. |
| `SettingsY` | -1 | int | Settings window y; -1 = centred. |
| `SettingsW` | -1 | int | Settings window width; -1 = the default size. Clamped at open to 360..(display - 16) x UI scale. |
| `SettingsH` | -1 | int | Settings window height; -1 = default. Clamped to 240..(display - 16) x UI scale. |
| `SettingsTab` | empty | tab name | Tab shown on open; empty = General. |

Position and size are used only when both members of the pair are 0 or more.

### 2.9 `[Cheats]`

All off by default; they never lock saving. The first three also toggle from the RDE hotkeys and are session-only: never written, off at every launch with the default ini (section 1).

| Key | Default | Meaning |
|---|---|---|
| `NoEncounters` | 0 | Ordinary field battles are won without being fought (F3, pad L3 unless `[Game] PadShortcuts` is off). |
| `BattleBoost` | 0 | RDE's battle boost (F4, pad R3). The damage a hit would do to a PC is cancelled and its result is the miss result (the miss mark, no damage number; nothing is clamped); heals still land and no PC is knocked out. After every resolved hit or miss the PCs still standing lose their negative statuses (Frozen included). Every PC's element gauge is kept full, and a landed weapon hit fills the attacker's gauge to the top. HP and stamina are never refilled (that is God Mode and Max Stamina). |
| `AutoBattle` | 0 | The party plays the command menus itself (F5, pad L3 + R3); the results page and message windows stay manual. Each ready PC attacks its remembered target (the ring's first living enemy when it is gone); the HIT% menu then picks by the Auto rule (`docs/rules/battle.md` section 4). It never defends, runs or uses elements. |
| `GodMode` | 0 | Damage to a PC is turned into "no damage" (heals still work), a knocked-out PC is revived at full HP, and the negative statuses are cleared. |
| `NoClip` | 0 | The leader ignores the walk mesh and solid entities. |
| `MaxStamina` | 0 | Living PCs' stamina is set to 70 every update. |
| `FreeElements` | 0 | Element casts cost no gauge, mark no grid cell as used and use no stack copy. |
| `SummonAnyTime` | 0 | A party summon can be cast whatever colours the field ring holds. It still needs a star left and spends one (`FreeElements` waives the spending). |
| `MoreSummons` | 0 | Placing a summon in the element grid editor leaves its copy in the stock, so a summon the party owns one copy of can be placed in several cells and on every character that may hold it; in battle a summon cast does not use up its cell, so it can be cast again while stars are left. |
| `AlwaysHit` | 0 | The hit chance of every PC weapon attack is 100 %. |
| `MaxMoney` | 0 | G is set to the maximum (9,999,999) on every field tick. |
| `ShopAllElements` | 0 | An element shop's buy list also gets every other element (ids 1..0x7F) that is sellable and has a price. |
| `ShopAllWeapons` | 0 | The smith's forge list of the chosen category (weapon, armour, accessory) also gets every item of that category with a price and a recipe. |
| `RunSpeed` | 0 | Field walk / run speed x2 for the leader and the party followers: the party's movement of a tick is done twice with the normal step, so the followers keep the formation of normal speed and ladders, pushed blocks and the walk clips behave as they do per step walked; scenes are not sped up (`docs/rules/field_actors.md` 2.8). |
| `AlwaysLoot` | 0 | *Steals never miss*: every PC steal (Pilfer) succeeds. Which word it takes is rolled as usual, so `RareLoot` still sets the rare chance; kill drops are not touched. |
| `InstantGrowth` | 0 | In a non-boss fight, the star's growth progress jumps to its cap, so each living member gets the full stat gain of that star at once. After every won fight (boss fights too) each grown member is also raised to what a typical character holds after the star-ups so far (the average of the random star-up gains), which makes up star-ups a record missed; the raise shows as part of the fight's gain. |
| `SharedGrowth` | 0 | A won fight's stat growth also reaches every recruited character outside the party and the knocked-out members (a normal fight's minor growth; a boss's star-up bonus for the knocked-out). With `InstantGrowth`, one win takes everyone to the star's full gain. |
| `NoCraftCost` | 0 | The forge builds without needing materials or gold and takes neither. |
| `EnemyColours` | `off` | The target window of a battle shows each enemy's innate colour as an icon beside its name: `off`; `defeated` (only for an enemy species the collection records as defeated, `[Game] OpenCrossMenu`); `always`. A word that is none of these keeps the default. Independent of `[Enhancements] ElementSymbols`; QoL tab, Battle (*Enemy colours*; `docs/rules/battle.md` section 12). |
| `GoldPercent` | 100 | 0 to 400. A won fight's gold, after the Profiteer Purse bonus, times this percent; the total stays within the 9,999,999 G cap (`docs/rules/battle.md` section 10). |
| `RareLoot` | 1 | 1 to 10 in steps of 0.5 (a decimal such as `2.5`; other values go to the nearest step, a word that is not a number keeps the default). Multiplier of the rare kill drop's chance and of the rare item's chance when stealing; 1 is the game's own. 10 is *Always*: every enemy drops its rare drop (the common one when it has none) and every PC steal succeeds and takes the rare word when the enemy has one. A whole number is written as one (`3`), so the earlier whole-number values keep their meaning. The scale is defined in `docs/rules/battle.md` section 10. |
| `EnemyHpPercent` | 100 | 25 to 400. Enemies start with this percent of their HP, after the New Game+ doubling and the gender scaling. |
| `DamageTakenPercent` | 100 | 25 to 400. Every damaging hit on a PC (weapons, elements, techs) is scaled by this percent; heals are not. |
| `DamageDealtPercent` | 100 | 25 to 400. Every damaging hit of a PC on an enemy is scaled by this percent; heals are not. |
| `DifficultyBossesOnly` | 0 | The three difficulty percentages apply in boss fights only. |
| `EnemyHpBars` | `off` | `off`, `defeated` (only enemy kinds already in the defeated collection) or `always`: HP bars for enemies in battle (`docs/rules/battle.md` 6.10). QoL tab, Battle (*Enemy HP bars*), like the next two. |
| `EnemyHpNumbers` | 0 | *Enemy HP numbers*. With the bars on: the HP numbers too, also in the target window before an Infoscope. |
| `EnemyHpPlace` | `window` | *Enemy HP bar place*: `window` (beside the name in the target info window), `enemies` (a thin bar over each enemy for the whole battle) or `both`. |

The Cheats tab's Story, Normal, Hard and Very Hard buttons set the three difficulty percentages (50 / 50 / 150, 100 / 100 / 100, 150 / 150 / 100, 200 / 200 / 75); they are not stored. Versus battles ignore every value of this section's battle keys, and none of them blocks an achievement.

### 2.10 `[Disc]`

| Key | Default | Values / clamp | Meaning |
|---|---|---|---|
| `Region` | empty | empty, `jp`, `usa` | The PS1 build played when disc images of both regions are found; empty = not chosen yet: the version picker asks at boot and writes the answer here. Any other value reads as empty. |
| `ArtMode` | `original` | `original modded` | The art mode of disc mode, in place of `[Video] ArtMode` (which keeps the RDE install's): the discs' art, or that art with the mods (`docs/architecture.md` 3.7). F6 and the Graphics tab switch it while playing from the discs. `classic` reads as `original`; any other value reads as `original` and logs a warning. |

## 3. Player and first-launch defaults

**The player's ini.** The default `opencross.ini` and a `--profile` one (not a `--config` ini, and also as read by the dev tools that use the player's ini) read a missing key of the following with these defaults instead of section 2's, so the faithful member defaults stay what a route or test ini reads:

| Key | Player's ini | `--config` ini |
|---|---|---|
| `[Video] RenderScale` | 2.00 | 1.00 |
| `[Video] LegacyFieldModels` | 0 (HD models in fields) | 1 |
| `[Enhancements] RetainBattleScenery`, `FullPrecisionEffects`, `Lighting`, `EdgeBlend` | 1 | 0 |
| `[Game] Achievements`, `HideAchievementNotices` | 1 | 0 |
| `[Game] OpenCrossMenu` | 1 | 0 |

A player's ini written by an older build already holds the four `[Enhancements]` keys and keeps their stored values; it has no `LegacyFieldModels`, so it gets the HD models in fields. One without `OpenCrossMenu` gets it on, unless it holds the legacy keys of section 5.

**First launch.** When no ini exists the following also differ from the values an ini without those keys reads (route inis keep the struct defaults, so their frame size and framing do not change):

| Key | First launch | Key absent from an existing ini |
|---|---|---|
| `[Video] Aspect` | `16:9` | `4:3` (or the shape of the stored size) |
| `[Video] Width` x `Height` | 1280 x 720 | 1280 x 960 |
| `[Video] Widescreen` | 1 | 0 |
| `[Game] Language` | from the OS | `en` |

The language comes from the OS's preferred locales in order: the first of `en fr it de es` maps to itself, `ja` to `jp`; region suffixes (`en-US`, `pt_BR`) are ignored; with nothing supported, `en`. Everything else is the default of section 2. The `[Paths]` keys are written empty (`Source` as `auto`), so game and save folders are discovered on every run.

## 4. Live versus restart

The settings window applies a change as soon as it is made and saves the file in the same frame. The change flags (`OptionsChange`) and what they do:

| Key(s) | Effect |
|---|---|
| `VSync`, `Msaa`, `Anisotropy` | Applied to the GPU context at once. |
| `WindowMode`, `Width`, `Height`, `Display` | Applied at once: the window is reconfigured and the swapchain rebuilt. |
| `ArtMode`, mod lines | Art swap at once (rooms, models and caches reload); also on F6 (`ArtMode`). |
| `Master`, `Music`, `Sfx`, `Voices`, `VoiceVolume` | Mixer gains re-applied at once. |
| `BgmSource` | Field and battle music switch at once. |
| `Language` | Dialogue, flow, menus, shop and results switch at once. A movie already playing keeps its language. |
| `Portraits` | Field, menu and results portraits switch at once. |
| `Driver` | Needs a restart; the Backend row offers a *Restart now* button once it differs from the one the run started with. |
| `Filter`, `FilterRooms`, `FilterEffects`, `FovDeg`, `Widescreen`, `WideHud`, `WideEdgeFade`, `Ps1ResGraphics`, `Ps1ResUi`, `RenderScale`, `Ps1Jitter`, `LegacyFieldModels`, `FrameCap`, all of `[Enhancements]`, all of `[Shaders]`, `FastMode`, `SlowMode`, `FastRate`, `SlowRate`, `AutoSave`, `CameraRelative`, `AutoAdvance`, `AutoAdvanceDelay`, `PartyHpBars`, `BarChangeFlash`, `MusicResume`, all of `[Cheats]` | Read every frame (or every tick) from the in-memory settings; no restart. |
| `Log` | The Debug tab starts or stops the log at once. |
| `[Multiplayer] Enabled`, `Server`, `ServerUrl` | Connect, reconnect or disconnect at once; an address field applies when it is left. |
| other `[Multiplayer]` keys | Read every frame; `Name` goes to the server as a `profile` message. |
| `[Guide] Enabled`, `Url` | Read every frame: a new `Url` loads that guide from the cache or downloads it at once; off closes the overlay and ends the browser. |
| `Achievements` | Read every frame: off stops the set at once and drops the waiting popups. |
| `HideAchievementNotices` | Read every frame: on drops the waiting popups at once. |
| `GridPresets` | Read every frame: the third label pair appears or goes at once (an editor open on it falls back to the last pair that is still offered). |
| `OpenCrossMenu` | Read every frame: the OpenCross row appears or goes at once (a page that goes while it is shown returns to the list it was opened from; when it goes while the jukebox plays, the field's music comes back; an open log window closes); on, the windows opened from then on are logged and the scan starts if it has not run. |
| `RecordsShowAll`, `RecordsHints`, `ExtrasUnlockAll` | Changed on the Options pages of the OpenCross row (not in the settings window), which save the file at once; the pages read them every frame. The Chronicle's *Reset* (asked Yes / No) empties the collection file at once, except for the saved grid presets; the dialogue log window's *Clear log* (asked Yes / No) empties the log file. |
| `Steam` | On: connects at once. Off: disconnects and stops achievements at once; Steam shows the game as playing until the process exits. |
| `[Paths]`, `[Disc]`, `Aspect`, `[Debug]` (other than `Log`, `Panels`), `[Ui]` | `[Paths]`, `[Disc]` and `[Debug]` are read at boot only. `Aspect` only filters the Resolution list. `[Ui]` is read each time the settings window opens. |

Editing the file by hand while the game runs has no effect: the file is read once at boot and overwritten by the next save.

## 5. Legacy keys read by `load`

| Legacy key | Read as |
|---|---|
| `[Video] Fullscreen` | `1` = `WindowMode=borderless`, used only when `WindowMode` is missing or not one of its three names. |
| `[Video] FilterHD` | `Filter`; read first, so an explicit `Filter` wins over it. |
| `[Video] WideHudEdges` | Nonzero = `WideHud=full`, used only when `WideHud` is empty. |
| `[Video] Ps1Res` | Default for both `Ps1ResGraphics` and `Ps1ResUi`; an explicit new key wins. |
| `[Video] Ps1Res3D` | Default for `Ps1Res`. It is forced off when the ini has `FilterHD` but no `Filter` and `ArtMode` is not `original`. |
| `[Video] Crt` | `1` = `[Shaders] Fullscreen=crt`, used only when `Fullscreen` is missing or not one of its names. |
| `[Enhancements] EnhancedLighting`, `SpellLights` | Either on = `Lighting` default on; an explicit `Lighting` wins. |
| `[Enhancements] SeamBlend` | `0` = `EdgeBlend` off, `1` or `2` = on; an explicit `EdgeBlend` wins. |
| `[Mods] DumpTextures`, `ReplaceTextures` | Skipped (never taken as mod names) and not written back. |
| `[Enhancements] MenuModelsInField` | Ignored and not written back; `[Video] LegacyFieldModels` replaces it. |

None of the legacy keys is written by `save`.
