# CrossWalk

CrossWalk lets a companion program on the same machine show the game's state on a second screen and send commands back. The engine is the host; the companion is a separate program and is not part of OpenCross. Code: `src/crosswalk/`, `src/app/app_crosswalk.cpp`, `src/app/crosswalk_features.h`. Test: `test_crosswalk`.

## 1. Feature and settings

The host is the addon `DualScreenCompanion` (`mods.md` section 8), off by default. Its settings apply at once.

| Setting | Values | Meaning |
|---|---|---|
| `Enabled` | 0, 1 | On: the host publishes the game and takes commands. Off: the host is in standby. |
| `BattleUi` | 0 both, 1 top, 2 bottom | With 2, the top screen's battle HUD is hidden except the cast plate, the target cursors, the headline and in-battle dialogue. |
| `DualScreenAstralFmv` | 0, 1 | Splits the Astral Amulet movie (`a08hanyo`, `b08hanyo`) across both screens (section 5). |

`[CrossWalk]` in `opencross.ini` holds the port, the publish interval and the handshake flag (`config.md` 2.6.3).

A run with the player's ini opens the listener at launch. A `--config` run opens it only with `[CrossWalk] Enabled=1`. If the port cannot be bound, the game goes on without CrossWalk.

## 2. Transport

HTTP/1.1 on `127.0.0.1` only. A request whose `Host` is not loopback, or whose `Origin` is a web page from anywhere but loopback, gets 403. File pages (`Origin: null`) and loopback pages are accepted.

| Endpoint | Answer |
|---|---|
| `GET /api/v1/health` | `protocolVersion`, `health`, `enabled`, `sequence`, `bind` |
| `GET /api/v1/info` | `protocolVersion`, `server`, `engineVersion`, `engineCommit`, `capabilities`, `commands`, `bind` |
| `GET /api/v1/state` | The newest snapshot. |
| `GET /api/v1/events` | Server-sent events: `snapshot` for each new snapshot, `ping` every 15 seconds. |
| `POST /api/v1/command` | Queues one JSON command (section 4). |
| `GET /api/v1/assets/<name>?...` | An image or JSON drawn from the loaded game data (section 6). 503 in standby. |

A companion counts as connected while it holds an `/events` stream or within 2.5 seconds of a `/state` or `/command` request.

## 3. Snapshot

`crosswalk::CompanionSnapshot` (`src/crosswalk/snapshot.h`), written by `snapshot_json`. It is a copy taken on the game thread every `IntervalMs`, and sooner when the mode, the room, the battle menu or the Astral FMV changes.

* In standby the snapshot has `mode` `standby` and only the handshake fields.
* `mode`: `booting`, `noData`, `title`, `menu`, `field`, `battle`, `results`, `movie`. `titlePhase` follows the title screen.
* The rest carries the location, the party and roster with their stats, equipment and element grids, the stock, key items, options, cheats, audio levels, the player features, the dialogue log, and in battle the units, the command menu, the field effect and the results.
* Every player feature of the build's feature table is listed with its switch. `app/crosswalk_features.h` picks the settings listed under a feature and holds the adapters for features whose code CrossWalk calls; each adapter has a fallback for a build without that feature.

## 4. Commands

A JSON object with `op` and the fields that op uses. The worker thread queues it; the game thread runs it through the same code the game's own menus use. Unknown or refused commands are ignored.

| Group | Ops |
|---|---|
| Power | `dual_screen_power` (the only op read in standby), `dual_screen_handshake` |
| Elements | `place`, `remove`, `swap`, `clear`, `fill`, `autofill`, `use_element` |
| Equipment and party | `equip`, `unequip_accessories`, `party_swap`, `roster_swap`, `use_key_item` |
| Settings | `set_option`, `set_skin`, `set_feature`, `set_cheat`, `toggle_cheat`, `set_audio`, `set_element_symbols` |
| Battle | `select_pc`, `press_row`, `set_target`, `menu_back`, `attack`, `defend`, `run`, `element_cast`, `battle_swap`, `focus`, `element_menu`, `form`, `engage`, `end_turn` |
| Other | `play_sfx`, `open_dialogue_log`, `close_dialogue_log`, `quick_save`, `play_fmv`, `pause_fmv`, `stop_fmv`, `astral_config` |

Settings changed by a command are stored under the same ini keys the settings window uses.

## 5. Dual Screen Astral FMV

With `DualScreenAstralFmv` on and a companion connected, the Astral Amulet movie plays on the top screen up to the handoff (8 seconds by default). After that the top screen draws nothing while the decoder and the audio go on, and the companion shows the rest. The snapshot's Astral FMV block carries the clock and whether the movie is paused. A preview started by `play_fmv` runs like the Extras theatre and never replaces the story's own movie.

## 6. Assets

`/api/v1/assets/` serves PNGs made from the player's game data: `face`, `keyitem`, `item`, `equip-icon`, `colour`, `symbol`, `plate`, `menuelem`, `parchment`, `menu-bg`, `window`, `font`, `status-mark`, `feature-icon`, `title-kid`, `status-model`, `enemy`, `battle-backdrop`, `field-backdrop` and `fmv`. `element-info` and `equip-preview` answer JSON. Nothing is written to disk. `fmv?raw=1` serves a loose `<movie>.cw.mp4` or `.cw.mkv` from `mods/crosswalk-astral/movie/` or the game folder when one is there.
