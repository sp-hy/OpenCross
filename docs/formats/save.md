# Save format: `save.dat`, PS1 memory cards, the Chrono Cross save block

This document covers the Steam edition's `save.dat` container (an AES-encrypted ZIP), the two PS1 memory-card images inside it, the 0x2000-byte Chrono Cross save block (header, raw state, bit-packed party/inventory stream), the side file `ext_save.dat`, and how OpenCross reads, writes, creates and auto-saves them. Tools: `tools/py/cc_save.py` (`info slots dump checksum ext`; read-only, stdlib only, pure-Python AES-256), `tools/py/save_check.py <save.dat> [slot]`, and `occ save-info | save-slots | save-roundtrip | save-blank` (`tools/occ_save.cpp`). Code: `src/save/` (`cc_save.*`, `memcard.*`, `encrypted_zip.*`, `crypto.*`, `ext_save.*`, `oc_saves.*`).

Offsets are byte offsets into the 0x2000 block unless stated. All integers are little-endian. Fields marked "unknown" were never decoded; keep them verbatim.

## 1. Container: `save.dat`

A ZIP archive. Every member is deflate (method 8) wrapped in **WinZip AES-256, AE-2**:

| field | value |
|---|---|
| local/central method | 99, extra field `0x9901` = {version 2, vendor "AE", strength 3, real method 8} |
| password | `376c671d-da29-44c7-a158-4a18faa5fed0` (ASCII) |
| member body | salt(16) + password verifier(2) + AES-CTR ciphertext + HMAC-SHA1(10) |
| KDF | PBKDF2-HMAC-SHA1, 1000 iterations, 66 bytes out = AES key(32) + HMAC key(32) + verifier(2) |
| cipher | AES-256-CTR, 16-byte **little-endian** counter starting at **1**, keystream = AES-ECB(counter) |
| HMAC | HMAC-SHA1(hmac key, ciphertext) truncated to 10 bytes |
| CRC-32 | the real CRC-32 for members >= 20 bytes, 0 for the 16-byte `achievement.dat` (libzip's AE-2 small-file rule); integrity comes from the HMAC |
| entry fields | GP flags 3, version made by 0x33F, version needed 20, external attributes 0x81B60000 (Unix 0100666) on every member; OpenCross writes the same |

Members of a real file: `memcard1.mcr` (131072 bytes), `memcard2.mcr` (131072), `rd_save.dat` (1024, all 0x60, owned by the launcher exe, keep verbatim), `achievement.dat` (16), `ext_save.dat` (42548 = 0xA634). Order is creation order; look members up by name. A `save.dat.<8 hex>` sibling is a dead libzip temp file: ignore it.

## 2. Memory card image (`memcardN.mcr`, 0x20000 bytes)

A standard PS1 raw card. Card 1 = `bu00`, card 2 = `bu10`.

| offset | size | content |
|---|---|---|
| 0x0000 | 0x80 | frame 0: `"MC"`, zeros, byte 0x7F = XOR of bytes 0..0x7E |
| 0x0080 * n | 0x80 | directory frame n = 1..15 describes block n (bytes at 0x2000 * n) |
| 0x0980.. | 20 x 0x80 | broken-sector list (0xFFFFFFFF), frames 16..35 |
| 0x2000 * n | 0x2000 | block n = 1..15 |

Directory frame: `u32 state` (0xA0 free, 0x51 first block of a file, 0x52 middle, 0x53 last, 0xA1/0xA2/0xA3 deleted), `u32 size` (file bytes, 0x2000 per block), `u16 next` (0-based index of the file's next directory frame, 0xFFFF = none), `char name[20]` at +0x0A (NUL padded), byte +0x7F = XOR of bytes 0..0x7E.

All Chrono Cross saves are single-block files (`size` 0x2000, `next` 0xFFFF). File names are `BISLPSP02364CHRONO00` .. `BISLPSP02364CHRONO14` ("BI" = Japan region prefix, `SLPSP02364` the product code, `CHRONOnn` the slot number). The RDE build is the Japanese one; the US disc used `BASLUSP01041USCHROnn` (section 15). Slot 00 is the auto-save; 01..14 are manual saves. Always resolve a slot by name, not by directory position (in practice directory entry n+1 holds CHRONOnn).

## 3. The 0x2000 Chrono Cross block

```
0x0000-0x007F  PS1 save header frame      "SC", 0x11 (icon flag: 1 frame), 0x01 (blocks), title[64] at +4
0x0060-0x007F  icon palette (16 x BGR555)
0x0080-0x00FF  icon frame (16x16, 4bpp)
0x0100-0x05AB  raw game state            (section 4)
0x05AC-0x1F20  bit-packed section stream (0x1975 = 6517 bytes, section 5) -> decompresses to the 0xE1F4 image (section 6)
0x1F21-0x1FF7  raw tail (0xD7 bytes; non-zero, content unknown; keep verbatim)
0x1FF8-0x1FFB  u32 save version, 0x106 in every RDE-written block
0x1FFC-0x1FFF  u32 checksum
```

**Checksum.** `u32 at 0x1FFC == (sum of bytes 0x0000..0x1FF7) mod 2^32` when the version is > 0x102. RDE's loader sums only `0x180..0x1FF7` when the version is <= 0x102 (older PS1 saves) and adds the header frame `0x000..0x17F` when it is > 0x102. A block with version 0 is summed without the header, fails the stored all-bytes sum, and RDE reports "data corrupted". So any block RDE must load needs the version stamped and the checksum recomputed after every edit, anywhere in the block. A block that fails the check loads nothing: the slot list still shows its preview (the header), and picking it shows "Save data in Slot n is corrupted." (menu text, per card) until confirm or 120 frames, then the Slot 1 / Slot 2 choice (checked in RDE with one byte of the packed stream flipped). OpenCross: `block_checksum_ok` applies the same rule and `decode_block` sets `SaveSlot::corrupted`; the title Continue grid and the in-game Load refuse such a file with that message (`rules/menus.md` section 10).

**Version gates** after the check: `> 0x100` loads the 44-bit character bitmap of steps 46-47; `> 0x101` the per-character rec+0xA8 bytes (step 48); `>= 0x104` the 16-bit obtained-frames mask (else 0xFF); `>= 0x105` the two innate-colour bytes (else 8); `>= 0x106` the two New Game+ words (steps 52-53, else 0). A step the version lacks is not in the stream (it is not skipped over: the stream simply ends earlier), so an older block decodes the steps it holds (the first 46 to 53) and gives the rest their defaults; steps 46-48 have none (the loader leaves the value in memory; OpenCross decodes 0). RDE loads a block stamped 0x102 (checksum over 0x180..0x1FF7) whose stream holds frames mask 0x3FF, innate colours 3 / 3 and New Game+ words 0x11 / 0x22 with mask 0xFF, colours 8 / 8 and words 0 / 0, exactly what `decode_block` returns. OpenCross always writes 0x106 and all 54 steps.

**Header frame fields** (`encode_block` stamps all of these on every block it writes):

| offset | value |
|---|---|
| 0x00 | `53 43 11 01` = "SC", icon flag 0x11, 1 block |
| 0x04 | title, Shift-JIS `クロノ・クロス　` + fullwidth (slot + 1), NUL padded to 0x24 (`クロノ・クロス　０１` .. `１５`) |
| 0x24 | u32 = 210, the bit count of the summary stream (the reader ignores it) |
| 0x28.. | summary stream (bit-packed LSB first, 210 bits): name 12 bytes, party 3 bytes (0x34), play time u32 (0x37), gold u32 (0x3B), stars u8 (0x3F), location u16 (0x40; the key into the Continue-screen location text table), 2 flag bits (0x42) |
| 0x50 | `01 00 43 52 44 30` = 01 00 "CRD0" marker |
| 0x60 / 0x80 | icon palette / frame: present in manual saves (different per slot), absent (zeros) in RDE's own auto-save |

The 0xD7 tail bytes before the version are uninitialised pack-buffer leftovers in manual saves (identical across slots of one session, not read by the loader). RDE's auto-save zeroes the block first, so zeros are right.

**OpenCross tail record.** Because no loader reads them, OpenCross keeps its own per-save values there (`SaveSlot::tail_entry` / `set_tail_entry`): `"OCX"`, a version byte 1, then entries `{u8 tag, u8 size, size bytes}` up to a tag 0, zeros after it. A tail without the magic (every RDE or PS1 save) has no entries; writing an entry rewrites the record (the other entries kept) and stamps the magic. RDE and the PS1 game load such a block as before. Tags: 1 = party swap's reserve slots (character ids in slot order, 0xFF = empty; `rules/menus.md`, party editor); 2 = the u64 key of the slot's side file (section 16). Removing an entry that is not there leaves the tail untouched, so an RDE or PS1 block keeps its tail bytes through a load and a save.

## 4. Raw state (0x0000-0x05AB)

The first table is the **summary/preview** that the load menu shows without decoding the rest (it lives inside the title area's zero padding).

| off | type | field |
|---|---|---|
| 0x28 | char[12], Shift-JIS | leader name (preview): the leader's name record (section 7) converted to Shift-JIS, so a default name is its kana ("セルジュ") in every language; the auto-save has "オートセーブ". RDE's slot list shows "Serge" for "セルジュ" in English but no name at all for the Latin `Serge`. OpenCross writes it for a character mods add too (`mods.md` 8 `[Characters]`; zero-filled when its name has nothing Shift-JIS can hold), and its slot list maps a default kana name back to that character's name in the game's language |
| 0x34..0x36 | u8 x3 | party faces (preview), written by the save from 0x59C: 0xFF for an empty seat, else the member's record model byte (+0x2D) when it is at most 0x31, else the character id. So Serge in the Lynx body saves 0x31 and Pip in a form his form's face (0x2C..0x30), while Glenn with two swords (model 0x32) saves his id 0x13 and a member Sneff turned into a cat (0x3C..0x3E, zel_a10i) saves his own id: Serge in the Lynx body shows Serge's face then. The Save / Load and Continue lists draw the faces from these bytes (an id above 0x31 shows no face); every other preview field uses 0x59C |
| 0x37 | u32 | play time in 1/60 s frames, preview copy (unaligned; may be 1 frame ahead of 0x588) |
| 0x3B | u32 | gold (preview) |
| 0x3F | u8 | stars (preview) |
| 0x40 | u16 | story progression value (0, 8, 0x10 .. 0x38 in a real file); also the key of the location text. Equals script variable 0 (the whole u16; the last location threshold is 999) |
| 0x42 | u8 | bits 0-1 = script variable 0x7E & 3: 0 normal, 2 a New Game+ / Continue+ game, 3 a cleared save written by the ending. The Continue+ list refuses slots with either bit |

The full state:

| off | type | field |
|---|---|---|
| 0x180..0x187 | 64 bits | key items; bit i = key item i + 1 (Tele-Porter = bit 0). RDE sets bit 61 (Time Shifter) on every new game and every load; OpenCross too. New Game+ sets bits 60 (Relief Charm) and 61; Continue+ also bit 52 (Time Egg) |
| 0x188..0x587 | 0x200 x u16 | script variables 0x000..0x3FE, variable v at `0x188 + 2v`. Variable 0x7E is the New Game+ state (also read by the enemy-HP doubling) |
| 0x18E | u16 | location (room/area) id |
| 0x194/0x196/0x198 | u8 | party ids again (hidden copy) |
| 0x1C2 | u8 | unknown (0x1E, 4, 0 seen) |
| 0x1CC | u8 | window frame: script variable 0x44 = the skin byte 0..14 (FE 1B, leaving Customize, closing the menu); a load reads the skin byte from it, 0 when the options word has Window Frame Default |
| 0x488 / 0x48A | u16 | field position X / Z |
| 0x55C..0x566 | u16 x6 | Pip colour points: green, white, black, red, yellow, blue (variables 0x3D4..0x3DE, the battle's script variables 0x04..0x0E; `rules/battle.md` section 9.1) |
| 0x568..0x587 | u16 x16 | the Dopplegang pool: 256 bits, bit n of word w = creature slot w * 16 + n. Set when Sprigg (or a Forget-me-not Pot wearer's last command) kills the creature |
| 0x588 | u32 | play time in frames (/60 = seconds) |
| 0x58C | u32 | gold |
| 0x590..0x595 | 44 bits | recruited characters, bit i = character id i (Serge = bit 0 ... Pip = byte 0x595 bit 3) |
| 0x598 | u32 | growth progress counter: the number of normal victories counted towards the stat gains of a star (battle rules, growth); 0 after every new game, saved and restored with the slot |
| 0x59C..0x59E | u8 x3 | current party / formation, character ids (0 Serge, 1 Kid, 2 Guile, 10 Korcha) |
| 0x59F | u8 | Relief Charm member (party slot 3; 0xFF none) |
| 0x5A0 | u8 | option bits (low byte of the options word): 0 cursor memory, 1 accuracy selection (auto), 2 sound mono, 3 window frame custom. A new game starts with 0x0002 |
| 0x5A1 | u8 | options high byte: bit 0 controller edit, bit 1 "[button] Pressed" = walk, bit 2 vibration, bit 3 left stick analog |
| 0x5A4 / 0x5A5 | u8 | stars total / current (a PC summon in battle spends one of the current, field op FE 6D sets current = total, a boss star-up raises both) |

Character ids (0..43), the engine order used everywhere: Serge, Kid, Guile, Norris, Nikki, Viper, Riddel, Karsh, Zoah, Marcy, Korcha, Luccia, Poshul, Razzly, Zappa, Orcha, Radius, Fargo, Macha, Glenn, Leena, Miki, Harle, Janice, Draggy, Starky, Sprigg, Mojo, Turnip, NeoFio, Greco, Skelly, Funguy, Irenes, Mel, Leah, Van, Sneff, Steena, Doc, Grobyc, Pierre, Orlha, Pip. Other event/story flags sit in 0x100..0x5AB and the tail without names. The raw head is not a plain copy of game memory at a fixed base.

**Not saved:** the field-monster defeated cache (per-room kill masks), so a loaded game always respawns field monsters (OpenCross keeps the cache in session memory only); the field script's room-state tables (ops 75-78 flag table, the pair table).

## 5. Bit-packed section stream

Input: bytes 0x05AC..0x1F20 (6517 bytes = 52136 bits, consumed exactly by the 54 steps below; there is no padding or end marker). Bits are read **LSB first**: bit k of the stream is `(byte[k>>3] >> (k&7)) & 1`; an n-bit value is assembled little-endian (first bit read = value bit 0). Output: a zeroed 0xE1F4-byte image (section 6). The step table is `STEPS` in `cc_save.py`; the codec is in `src/save/cc_save.cpp`.

Modes (per step; stored width: 32 bits -> u32, more than 8 -> u16, else u8, little-endian):

| mode | meaning |
|---|---|
| 0 | `count` values of `length` bits; value i stored at `offset + i * stride` |
| 1 | for char c < `count`, j < 0x30: a 3-bit value into a nibble at `offset + c*0x18 + (j>>1)`, low nibble for even j |
| 2 | for char c < `count`, 0x30 values of `length` bits stored as u16 at `offset + c*0xCC + 2k` |
| 3 | for char c < `count`, 8 values of `length` bits stored as u16 at `offset + c*0x10 + 2k` |
| 4 | names: for char c < `count`, 6 symbols of 11 bits each (section 7); record `offset + c*0x10`, NUL after the last symbol |

Step table (`bits` = value width; `count` = number of values read; `stride` = bytes between values; image offsets in hex; 44 = 0x2C characters):

| # | mode | bits | count | stride | image off | stream bit | field |
|---|---|---|---|---|---|---|---|
| 0 | 0 | 9 | 384 | 2 | D13C | 0 | item ids (u16) |
| 1 | 0 | 7 | 384 | 1 | D43C | 3456 | item quantities (u8, 0-99) |
| 2 | 0 | 9 | 192 | 2 | D5BC | 6144 | element ids (u16) |
| 3 | 0 | 7 | 192 | 1 | D73C | 7872 | element quantities |
| 4 | 1 | 3 | 2112 | 48 | DD98 | 9216 | equipped-element quantity nibbles (0x18 B/char) |
| 5 | 0 | 8 | 44 | 204 | AAD4 | 15552 | status bits (rec+0xB0) |
| 6 | 0 | 8 | 44 | 204 | AA26 | 15904 | rec+0x02 (unknown) |
| 7 | 2 | 9 | 2112 | 2 | AA64 | 16256 | grid cells, 48 x u16 per char (rec+0x40) |
| 8-10 | 0 | 7 | 44 | 204 | AA3C, AAE4, AAE5 | 35264.. | ATK, ATK extra A, B |
| 11-13 | 0 | 7 | 44 | 204 | AA3E, AAE6, AAE7 | 36188.. | HIT, extra A, B |
| 14-16 | 0 | 7 | 44 | 204 | AA3D, AAE8, AAE9 | 37112.. | DEF, extra A, B |
| 17-19 | 0 | 7 | 44 | 204 | AA3F, AAEA, AAEB | 38036.. | EVD, extra A, B |
| 20-22 | 0 | 7 | 44 | 204 | AA40, AAEC, AAED | 38960.. | MAG, extra A, B |
| 23 | 0 | 7 | 44 | 204 | AA41 | 39884 | MDEF |
| 24 | 3 | 10 | 352 | 0 | DAD8 | 40192 | unlocked-element-level masks, 8 x u16 per char (0x10 B/char) |
| 25 | 0 | 10 | 44 | 204 | AADC | 43712 | current HP (u16) |
| 26 | 0 | 10 | 44 | 204 | AA3A | 44152 | max HP (u16) |
| 27 | 0 | 10 | 44 | 204 | AAE0 | 44592 | max-HP extra (u16) |
| 28-32 | 0 | 9 | 44 | 204 | AA44, AA46, AA48, AA4A, AA4C | 45032.. | weapon, armour, accessory 1-3 (u16 item ids) |
| 33 | 0 | 9 | 44 | 204 | AA51 | 47012 | model / character id (u16 slot, < 0x200) = record +0x2D: the field and battle model. Pip (43) holds his form 0x2B..0x30 here, written by the battle at a form change |
| 34 | 0 | 10 | 44 | 204 | AAE2 | 47408 | rec+0xBE (u16, unknown) |
| 35-36 | 0 | 7 | 44 | 204 | AAEE, AAEF | 47848.. | MDEF extra A, B |
| 37 | 4 | 11 | 264 | 0 | D80C | 48464 | character names |
| 38-41 | 0 | 32 | 1 | 1 | E1B8, E1BC, E1C0, E1C4 | 51368.. | party lock bitmap (bit c = character c cannot leave its party-screen slot; new game = 1, Serge) and party-screen exclusion bitmap (script ops FE 5D / FE 60). Real slot 0: lock 1, excluded 2 (Kid) |
| 42-45 | 0 | 32 | 1 | 1 | 0000, 0004, 0008, 000C | 51496.. | button config: field, battle, field analog, battle analog (nibble per button, section 6) |
| 46-47 | 0 | 32 | 1 | 1 | E1E0, E1E4 | 51624.. | 44-bit character bitmap tested by field ops E5 / E6; zeroed at a new game, no op sets it |
| 48 | 0 | 8 | 44 | 204 | AACC | 51688 | rec+0xA8 (unknown) |
| 49 | 0 | 16 | 1 | 1 | E1E8 | 52040 | obtained Frames bitfield (15 named frames, bit 15 unused) |
| 50 | 0 | 8 | 1 | 1 | AA25 | 52056 | innate colour bit of character 0 (value 8 = Serge) |
| 51 | 0 | 8 | 1 | 1 | CC69 | 52064 | innate colour bit of character 43 (Pip) |
| 52-53 | 0 | 32 | 1 | 1 | E1EC, E1F0 | 52072.. | New Game+ carry-over bitmap (cleared-save bitmap, OR cleared recruited, OR the E5/E6 bitmap), test-and-cleared by field op E8; zeroed by a new game; loaded only from version >= 0x106 |

The 7-bit stat fields hold 0..127; larger values cannot be stored. Element ids (steps 2 and 7) are 9 bits: an element id past 511 (a mod's record) is written as an empty stack or cell and kept in the side file (section 16); grid words are written as their id bits, without the in-memory flags 0x4000 / 0x8000. New-game values: the nibbles of step 4 are 5 in every cell; the "extra A, B" pairs of steps 8-22 / 35-36 and steps 27 / 34 are the growth snapshot and pending values (+0xBC max HP, +0xBE pending HP, +0xC0/C1 ATK, C2/C3 HIT, C4/C5 DEF, C6/C7 EVD, C8/C9 MAG, CA/CB MDEF); step 24's masks start at {0x40, 0x40, 0x40, 0, ...} plus the star unlocks. The button-config defaults are 0x76543210 / 0x76543210 / 0x3210 / 0x3210; image offsets 0x0000.. are only the placement used by this layout. Re-packing a decoded image reproduces the original 6517 bytes bit-exactly for all real slots.

## 6. Decompressed image map (0xE1F4 bytes)

The image mirrors the game's working memory; only the stepped fields are non-zero. Character records start at 0xAA24.

| image off | size | content |
|---|---|---|
| 0x0000..0x000F | 4 x u32 | button config: field, battle, field analog, battle analog. Face words (default `76543210`): nibble f is the physical button that triggers function f; functions and buttons share one order, 0 confirm (Circle), 1 cancel (Cross), 2 key items (Square), 3 menu (Triangle), 4 L1 (= confirm), 5 R1 (= cancel), 6 L2, 7 R2. Analog words (default `3210`): nibbles 0 and 1 are the left and right stick functions (nibble 0 = 1 puts the left stick on the right one), nibble 2 other than 2 swaps the stick clicks (L3 / R3; on RDE the game never sees the clicks, so it has no effect). Read only while Customize > Controller is Custom (options bit 0x100); see `rules/menus.md` section 2 |
| 0xAA24 + 0xCC * i | 0xCC | **character record i** (i < 44) |
| 0xD13C | 384 x u16 | inventory item ids (0 = empty); quantities at 0xD43C (384 x u8) |
| 0xD5BC | 192 x u16 | element inventory ids; quantities at 0xD73C |
| 0xD80C + 0x10 * i | 16 | name i (section 7) |
| 0xDAD8 + 0x10 * i | 8 x u16 | per grid row (element level) the mask of unlocked cells, bit = column (Serge `480 480 192 64 0 0 0 0` at 8 stars). In every slot the original writes, every one of the 44 records, recruited or not, holds at least `{0x40, 0x40, 0x40, 0, ...}` plus the `el_mask` cells of stars 0 to the stars total (the record's growth column) that exist in its grid; the menu and the battle open exactly these cells |
| 0xDD98 + 0x18 * i | 48 x 4 bit | quantity left of the element equipped in grid cell k (5 seen) |
| 0xE1B8..0xE1F0 | | the bitmaps of steps 38-41 and 46-53; 0xE1E8 u16 = obtained-frame bits (0x203 = 3 frames in a real slot) |

**Character record** (0xCC bytes). The first 0xB0 bytes are the `char*.bin` stat record of `docs/formats/battle_data.md` with the same offsets (max HP +0x16, ATK +0x18 .. MDEF +0x1D, equipment +0x20.., model id +0x2D, grid cells +0x40). Not saved (rebuilt from character data at load): +0x00, +0x03, +0x04, +0x14..+0x15, level masks +0x30..+0x3F, +0x2B..+0x2C, +0x2E..+0x2F, +0xA0..+0xAF except +0xA8. The extension 0xB0..0xCB holds the dynamic state:

| rec off | size | field |
|---|---|---|
| +0x01 | u8 | innate colour bit; only characters 0 and 43 are saved |
| +0x02 | u8 | unknown, saved for all |
| +0x16 | u16 | max HP |
| +0x18..+0x1D | u8 x6 | ATK, DEF, HIT, EVD, MAG, MDEF |
| +0x20 / +0x22 / +0x24 / +0x26 / +0x28 | u16 | weapon, armour, accessory 1..3 |
| +0x2D | u8 | character/model id (Serge 0 / Lynx 0x31 in slot 0; Pip evolutions 0x2B..0x30) |
| +0x40 | 48 x u16 | element grid: element id placed in cell k (0 = empty) |
| +0xA8 | u8 | equip status byte: every equip change rebuilds the record word as its old 0x400400 bits ORed with the gear's +0x14 status words (the resist masks do not count); a load does not rebuild it, and a battle starts each PC from it ORed with the gear words. Every status test ORs it with +0xB0. No gear sets a field status bit (poison, burn, sprain, flu) through it, and the saved byte is 0 in every reachable state |
| +0xB0 | u8 | status condition bits: 0 poison, 3 burns, 4 sprain, 5 flu (others unknown); set by script op FE 3D, cleared by FE 3E. A battle starts each PC's `lo` word from the whole byte and writes back `lo & 0x39` |
| +0xB8 | u16 | current HP |
| +0xBC | u16 | "max HP related" (equals max HP in real files; likely the HP the star-up bonus accumulates on) |
| +0xBE | u16 | unknown (0 seen) |
| +0xC0..+0xCB | u8 x12 | pairs A,B per stat in the order ATK, HIT, DEF, EVD, MAG, MDEF (Serge `13 00 / 55 00 / 0e 01 / 08 00 / 0d 01 / 09 00`); likely the fractional/bonus accumulators of star-up and level-up growth |

## 7. Name encoding

In the image a name is up to 6 symbols in a 16-byte record. A record is never empty: the boot state fills all 44 from the Japanese column of `sysmes` category 1 in the game font, and RDE's name entry validates that record instead of the typed name, so an empty record refuses every name. OpenCross writes the same defaults (byte-identical to a real save for every character) and fills a record it loads empty. A longer name (the RDE Latin keyboard allows 12 characters) does not fit: RDE keeps the full name only in `ext_save.dat` (section 9) and leaves the record as it was; OpenCross stores the first 6 encodable symbols in the record and the full name in `ext_save.dat` (cards) or the page file (section 13), and a load prefers the full name. A confirmed name equal to the language's default stores nothing and puts the default record back, and a record equal to the default names nobody on load, so such a character has no `ext_save.dat` name, as in RDE. In the stream each symbol is 11 bits: if the byte is >= 0xF8 the symbol is `((byte - 0xF7) << 8) | next_byte`, else the byte itself. Decoding: if `(v & 0x700) != 0` emit `((v & 0x700) >> 8) + 0xF7` then `v & 0xFF`. In short, **bytes 0xF8..0xFE are a 2-byte-code prefix** (the same as the message font, `docs/formats/text.md`). JP font table:

- single bytes: 0x75 space, 0x76.. hiragana in gojuon order (あいうえお かきくけこ ... ん, then voiced が..ぽ, small ぁぃぅぇぉっゃゅょ), 0xC6 。, 0xC7 「, 0xC8 」, 0xC9 #, 0xCA ー, 0xCB ~, 0xCC ⋯, 0xCD ?, 0xCE !, 0xCF •, 0xD0-0xD9 digits, 0xDA-0xF3 A-Z, 0xF5 、;
- `F8 00`.. = a-z then katakana ア.. ヴ (F8 1A ア, F8 20 キ, F8 27 セ, F8 42 ル ...), a few kanji at F8 6C/6D 蛇骨, F8 73-77 星子夫改良, F8 8E/8F 龍種.

Examples: Serge `F827 F842 F84E F868` = セルジュ, Kid `F820 F866 F856` = キッド, Pip's default ツマル. The US build uses a different single-byte font (0x20 space, 0x28-0x31 digits, 0x32-0x4B A-Z, 0x4C-0x65 a-z). The preview name (block 0x28) and the directory title are **standard Shift-JIS** (`83 5A 83 8B 83 57 83 85` = セルジュ), not the game font. `ext_save.dat` custom names are UTF-8.

## 8. Writing a block (export rule, OpenCross -> RDE)

1. Start from a real 0x2000 block of the target card (keeps header frame, icon, raw head, tail).
2. Edit raw fields in place (section 4) and/or the 0xE1F4 image (section 6).
3. `packed = compress(image)` (exactly the 54 steps, same bit order); write it to bytes 0x05AC..0x1F20 (always 0x1975 bytes).
4. Keep 0x1F21..0x1FFB unchanged unless you know the field; set `u32 at 0x1FFC = sum(block[0:0x1FF8]) & 0xFFFFFFFF`.
5. Put the block at `0x2000 * n` and make the directory frame valid: state 0x51, size 0x2000, next 0xFFFF, name `BISLPSP02364CHRONOnn`, XOR byte at +0x7F (frame 0 untouched). An existing file of that slot number is rewritten in place under its own name, the US `BASLUSP01041USCHROnn` included; a new slot uses the first free (0xA0) frame. The card stays exactly 0x20000 bytes.
6. Keep the preview in sync (0x28 name as Shift-JIS, 0x34..0x36 party, 0x37 time, 0x3B gold, 0x3F stars, 0x40 progression, 0x588/0x58C/0x59C/0x5A4) so the load menu matches; the header title carries the slot number.
7. Rewrite `save.dat`: replace only `memcardN.mcr` (deflate level 9 + AES-256 AE-2, fresh random 16-byte salt, same password), keep `rd_save.dat`, `achievement.dat`, `ext_save.dat`; write to `save.dat.<hex>` and rename over it. Do this only when the game is not running.
8. `ext_save.dat`: the record for slot `(card-1)*15 + n` carries language, battle counter, custom names and the form byte (section 9). A block imported without a record leaves it default (zero record, valid flag 0).

Values wider than the field width (item counts above 127, stats above 127, HP above 1023, ids above 511) cannot be stored: they are clamped to the field's largest value. Level masks and name glyphs are bit fields and keep their low bits. RDE loads OpenCross-written saves: a fresh new-game auto-save appears in the Continue list with portraits, time and location text, and loads into the right room with the right party, with no "data corrupted".

## 9. `ext_save.dat`, `achievement.dat`, `rd_save.dat`

`ext_save.dat` (0xA634 bytes): `"EXT\0"`, u32 version 0x104, 30 slot records of 0x588 bytes at `8 + s*0x588`, then 30 x {u8 form byte, u8 valid} at 0xA5F8. Slot `s = 15*(card-1) + slot number`. Record: u32 language (0 en, 1 fr, 2 it, 3 de, 4 es, 5 jp), u32 battle counter, 44 x 32-byte UTF-8 custom names (NUL padded, at most 31 bytes). A real file usually populates only slot 0 (language 0, counter 0, form/valid = {3, 1}).

`achievement.dat` (16 bytes): `41 43 48 00` ("ACH\0"), u32 version 0x100, then a 38-bit little-endian bitfield at +8..+0xC (achievement i = byte i/8, bit i%8), rest zero. RDE rewrites it on every new unlock and never reads it back: at start-up the bits are rebuilt from Steam, which is the source of truth, so keep the member verbatim. What earns each achievement is in `docs/rules/achievements.md`. OpenCross leaves the unlocks to Steam (`platform::SteamClient`) and preserves the member unchanged. `rd_save.dat`: 1024 bytes of 0x60, unused by the game; keep.

### 9.1 How RDE uses `ext_save.dat`

1. **Read** (before every save and load): start from an empty buffer (`"EXT\0"`, version 0x104). The member is accepted only when it is 0xA634 bytes with version 0x104 (copied whole) or 0xA5F8 bytes with version 0x103 (copied, version bumped to 0x104, pair table zero). A size below 4 or a wrong magic is skipped; any other size/version leaves the defaults. A damaged file therefore silently becomes an empty one and the next write replaces it.
2. **Write** (Save menu and auto-save): read as above, then for slot `s`: set `language` to the game language, `battles` to the battle counter, the pair to `(form byte, 1)`; clear the 0x580 name bytes and copy each character's custom name (UTF-8, at most 31 bytes + NUL) from the host name map; rewrite the whole archive (temp + rename). Other slots' records are untouched.
3. **Load**: the battle counter becomes `record.battles` (always, 0 for an empty record). The form byte is `pair.form` when it is 3..6, else it is derived from the story byte (0x2B..0x30 -> 3..6). A pair with valid == 0 is set valid after the load (in memory; the file changes at the next save); for a story byte (Pip's record +0x2D) in 0x2C..0x30 Pip's stat sync runs first: with 99 stars it gives him his form's `lv99para.bin` record (max HP, HP snapshot, the six stats and their snapshots; current HP moved by the change of max HP, clamped 0..max HP; pending words and unlock masks unchanged), below 99 stars it does nothing (`rules/battle.md` section 9.1, which also has the same sync after a fight that changes his form at 99 stars). A Continue+ load does not run it. RDE captures (Pip 0x2C, 500 HP, ATK 7, 99 stars): pair (0, 0) loads 780 HP and 84 / 80 / 90 / 25 / 44 / 36; pair (0, 1) loads 500 / 7 as saved; 0x30 at 50 stars and 0x2B at 99 stars load as saved. The PS1 has no such step; this RDE behaviour is followed on purpose. The custom-name map is **cleared**, then **only if `record.language` equals the current language** every non-empty cell is inserted as that character's name. A language mismatch therefore loads no custom names at all (defaults from sysmes), and the block's PS1 name bytes stay the default kana names.
4. The battle counter is raised (cap 0xFFFF) when a battle ends with result 0 or 3 (win); an achievement fires at 500.

OpenCross: `ExtFile` (`src/save/ext_save.*`) parses by rule 1 and offers `slot(i)` / `set_slot(i, ExtSlot)` with UTF-8 <-> UTF-32 and the 31-byte cut at a code point. `SaveDat::ext()`, `set_ext()`, `write_ext(card, n)` and `read_ext(card, n, language)` use `ExtHost {language, battles, names*}`, set once at boot (`SaveDat::set_ext_host`); without a host (tools, tests) writing does nothing. `write_ext` runs after `write_slot` in the Save menu (for the chosen card, 1 or 2) and in the auto-save (card 1, slot 0). The pair written is `(0, 1)`: form 0 (so RDE derives it from its own story byte) and valid 1, as every RDE save does. Reading: `GameFlow::tick_fade` calls `read_ext(entry.card, entry.slot, language)` (card 1 or 2; an OpenCross-page entry reads its own file's record instead, section 13) before `FlowMachine::on_load`; a card record whose pair is not valid (or a file without `ext_save.dat`) makes `on_load` run Pip's stat sync of rule 3 (`FlowMachine::set_ext_form_sync`, `newgame::pip_form_stats`; page files are always OpenCross-written and count as valid); the ext names override the record names (RDE-saved slots hold default kana names that `usable_name` drops outside JP), and `read_ext` restores the battle counter. Custom names that the non-JP font cannot show (kana) are dropped on load. The counter rises by one in `App::finish_field_battle` for result 0 / 3 (cap 0xFFFF); OpenCross has no achievements. `save_check.py` ends with an `ext_save.dat` block (size/version/magic verdict, one line per populated slot, and `PROBLEM:` lines for a language above 5, a counter above 0xFFFF, a pair outside {0, 3..6} x {0, 1}, names without a NUL, bytes after it or invalid UTF-8).

## 10. What OpenCross writes into a slot

`FieldWorld::capture_state` + `write_slot`: script variables 0x000..0x3FF at `0x188 + 2*id`; location word 0x18E = the script room id of the disc in use; **head 0x40 = the scenario flag (variable 0, u16)**; preview stars 0x3F; preview leader name 0x28 (the leader's name record as Shift-JIS, section 4; not the name shown in the game's language); party at 0x59C and 0x34; recruited bits; key items 0x180; header title `クロノ・クロス　` + fullwidth (slot + 1). Script item ids split as: ids < 0x200 search the 0x180 item slots, 0x200.. the 0xC0 element slots (id - 0x200), 0x400.. key-item bit (id - 0x401), 0x1000.. the element slots again for any element record (id - 0x1000, one copy; OpenCross only, for a mod's records past 511).

**Continue.** Loading a slot restores the party/inventory block, the script variables and the room/entrance, so scripts resume exactly as a retail Continue. The entrance (room parameter) is **script variable 0x3A**: room init sets 0x3A to the entrance and save events overwrite it (for example `gal_b09i` saves inside its wake-up event with 0x3A = 4 and Continue resumes that event). The room is variable 6. The saved leader position (variables 0x12 / 0x14) is not read: the entrance alone places the party. The slot codec is bit-exact (round-trip tested); element ids past 511 come back from the side file (section 16).

**Star-up repair on load (OpenCross only).** A record that missed its star-up growth is raised on load. On every load from 8 stars up (not in the dream), each record is scored: per stat that grows, (stat - char.bin start) / (typical - char.bin start), averaged, where typical is the mean of 256 simulated star-up histories at the save's star count (`battle::typical_star_growth`; Pip in a form from that form's record). A record that never fought grows only at star-ups and still scores at least 0.40 from 8 stars up (220,000 simulated histories; real RDE saves at 8 to 99 stars score 0.49 or more), so a score below 0.35 can only come from the missed star-ups: its seven stats are raised to typical (never lowered), the HP and stat snapshots take the new values, the current HP gains what max HP gained and the pending words stay. Below 8 stars real growth is too uneven to tell, and nothing changes. `newgame::repair_missed_star_ups`, called from `FlowMachine::on_load`; the log line `load: N character record(s) ...` names the count.

Route check: `tests/routes/run_save.ps1` (scratch copy with `occ save-blank`, `cc_save.py dump`, `tests/routes/check_save_dump.py`).

## 11. RDE auto-save (card 1 slot 0, `BISLPSP02364CHRONO00`)

Evaluated once per field tick:

1. **Load latch.** After a save is loaded, the next evaluation only records "last location = current, last allowed = 1", clears the latch and returns.
2. **Trigger.** "Saving allowed" is true (OpenCross: `FieldWorld::can_save()` = script variable 0x3C == 1; using the debug tools does not change it) **and** (last allowed was false **or** the location differs from the last location). So it also fires when "allowed" turns on while the location is unchanged (after a cutscene).
3. **Skips** (map id = the field map, entrance = the room parameter of the last room load; only maps 0xFA-0xFD): 0xFA entrances 0x13-0x16; 0xFB 0x13-0x17; 0xFC 0x10-0x15, 0x18, 0x19, 0x1A, 0x1D; 0xFD 0x10-0x15, 0x17-0x1A, 0x1D. A skipped call still records last location / allowed.
4. **Write.** The block is built exactly like a manual save (header, state, version 0x106, checksum) and goes to card 1 file `BISLPSP02364CHRONO00` (existing entry reused, else the first free directory frame). The frame title is the normal `クロノ・クロス　０１`; the **summary leader-name field (0x28, 12 bytes) is "オートセーブ"** (`83 49 81 5B 83 67 83 5A 81 5B 83 75`), which is what the slot list shows; the icon flag stays 0x11. Then `ext_save.dat` slot 0 is stored.
5. The manual save menu refuses slot 0.

OpenCross: `game::Autosave` (`src/game/autosave.*`): `update(Field)` implements rules 1-3 and `write(SaveDat&, SaveSlot)` rule 4 through `write_slot(card 1, 0)`. `main.cpp` calls it after `world.update` while the field runs, then `FieldWorld::capture_state()` + `SaveDat::save(save_path)` (the same file and temp + rename path as the Save menu). The trigger can come on the tick a room loads, before the room has run a frame; the capture therefore writes the leader's position and the world map's slot entities and scroll (variables 0x300..0x332, `fieldscript.md` FE 4F) from the room as it stands, so a Continue from an auto-save taken on world-map entry starts at that entrance (route `autosave_world`). `[Game] AutoSave=1` (default on; RDE has no switch) turns it off. A completed write shows the "AUTO SAVE" strip. Targets are chosen as in section 13. The play-time counter is the tick count of the whole main loop (field, battle, results, menus; not movies or the title scene), added at the top of `advance` in `main.cpp`; the auto-save runs before that increment, so an auto-save on tick 1 shows 0:00:00. Test: `test_autosave`.

## 12. Where `save.dat` lives and how it is created

**RDE.**
1. **Folder.** `<Documents>\My Games\CHRONO CROSS  THE RADICAL DREAMERS EDITION\Steam\<id64>\`, where `<id64>` is the logged-in Steam user's 64-bit id. The folder is created at first boot; there is no other source of the id and no fallback folder. The file is `<folder>\save.dat`.
2. **At boot** RDE reads `memcard1.mcr` then `memcard2.mcr`. When a member is missing or not 0x20000 bytes, it formats a card and writes it (libzip create/overwrite, deflate level 9, AES-256 with the fixed password, temp + rename). So the **first boot creates `save.dat` with exactly two members, `memcard1.mcr` then `memcard2.mcr`**, both formatted empty. A save.dat that libzip cannot open is not replaced.
3. **Formatted card**, byte for byte: all zero except frame 0 = `"MC"` with byte 0x7F = 0x0E (the XOR); directory frames 1..15 = u32 0xA0, next 0xFFFF at +8, XOR 0xA0 at +0x7F; frames 16..35 = u32 0xFFFFFFFF, next 0xFFFF, XOR 0. A real never-used `memcard2.mcr` is this image (CRC-32 0x7B2751FD, 207-byte deflate stream).
4. Later members are appended in creation order: `ext_save.dat` on the first save (manual or auto), `achievement.dat` on the first achievement, `rd_save.dat` only by the launcher exe.

**OpenCross** (`platform::find_save_dir` in `src/platform/paths.cpp`, boot block in `src/app/app_boot.cpp`, `SaveDat::create_empty()` / `ensure_cards()`):

| case | folder | at boot |
|---|---|---|
| `[Paths] SaveDir` set | that folder (created when missing; relative = to the working dir) | as below |
| an RDE `Steam\<id>` folder has save.dat | the one with the newest save.dat (never another user's folder while one has a save) | loaded; a missing or wrong-size card member is formatted and the file saved (RDE rule 2) |
| no save.dat in any `Steam\<id>` | the current Steam user, found without the Steam API: `HKCU\Software\Valve\Steam\ActiveProcess\ActiveUser` (account id, 0 when Steam is not running), else the `MostRecent "1"` entry of `<SteamPath>\config\loginusers.vdf`; id64 = 76561197960265728 + account id; failing that, the newest existing `Steam\<id>` folder | folder created, save.dat created by `create_empty()` (two formatted cards, the same deflate + AE-2 entries as RDE) |
| no Steam user / no Documents | `saves\` next to opencross.exe | same |

`[Paths] SaveFile` renames the file. The log says which rule picked the folder (`save dir: <path> (<rule>)`). Continue stays greyed until a slot exists. The first save appends `ext_save.dat`; OpenCross never writes `achievement.dat` or `rd_save.dat`. A save.dat that does not open is left untouched and saving stays off (as RDE). Checks: `test_save` (`test_create_empty` compares the card, member order and every ZIP entry field with the real file; `loginusers.vdf` parsing) and route `tests/routes/run_save_fresh.ps1`.

## 13. OpenCross save page (`OpenCross\*.ocsav`)

OpenCross only; RDE never reads it. A third save target next to the two memory cards, listed first on the save choice ("OpenCross" / "Slot 1" / "Slot 2").

* **Folder:** `<save dir>\OpenCross\` for `save.dat`; for another `[Paths] SaveFile`, `<save dir>\<file stem>_OpenCross\`. Created on the first write. Files: `auto.ocsav` (the page's auto-save, number 0) and `001.ocsav` .. `100.ocsav`; the subfolder `wide\` holds the side files of every slot written, card or page (section 16).
* **File** (version 2, 9680 bytes): `"OCSV"`, u32 version 2, u32 language index, u32 battle counter, 44 x 32-byte UTF-8 custom names (the ext_save record without the pair table), then the 0x2000 slot block exactly as `encode_block` writes it to a card (version 0x106, checksum; the title is not stamped), then 64 bytes: the stem of the mod room the save was made in, NUL padded (empty for a game room; mod room ids are each mod's own, `mods.md` section 8, so Continue finds a mod room by this name and not by the location word). Version 1 files (9616 bytes, no room field) still load. A load takes the names only when the language matches, and always the battle counter (the ext_save rule). Written as `<name>.tmp` + rename; a file with a bad size, magic, version or checksum, or a room field without its final NUL, is skipped at boot with a warning.
* **Auto-save** (`game::Autosave::targets`): on every trigger the state goes to card 1 slot 0 when either memory card holds a save, and to `auto.ocsav` when the page holds a file; with no save anywhere, to the page only. Its leader-name field is the katakana auto-save caption, as on the card.
* **Choice and slots.** Continue and Save first ask for the target: OpenCross, Slot 1 (card 1) or Slot 2 (card 2); the choice starts on OpenCross when the page holds a file, else on Slot 1. A card shows its 15 CHRONOnn slots (slot 00 = the RDE auto-save, not writable from the menu); the page shows its auto-save plus a scrolling list of 100 files. An empty target shows "No save data". The ext_save record of a card slot is `(card-1)*15 + n` (section 9); a page file carries its own record.
* Code: `save::OcSaves` (`src/save/oc_saves.*`), `ui::SlotList`, `MainMenu`; test `test_autosave` (`test_page`, `test_targets`).

### 13.1 Collection file (`OpenCross\collection.dat`)

OpenCross only. What the record pages of the OpenCross menu row show (`[Game] OpenCrossMenu`, `docs/rules/menus.md` section 17) and what the Extras pages have unlocked (section 17.8 there): one file for the player, filled from every game and every save played, never part of a save. It lives in the OpenCross save folder above (so `[Paths] SaveDir` and `SaveFile` move it with the saves).

* **Layout** (little-endian): `"OCCL"`, u32 version (1), u32 chunk count, then each chunk: a four-byte ASCII tag, a u32 payload size and the payload; then a u32 CRC-32 (the zip polynomial) of every byte before it. A feature keeps its data in a chunk of its own; a chunk this build does not know is kept and written back as it was, so a newer build's chunks survive an older one. A version above 1 is not read.
* **`ENMY`** (enemies): one byte per `monster.bin` record id (`formats/battle_data.md` section 3), the payload as long as the highest record marked + 1. Bit 0x01 met, 0x02 beaten, 0x04 / 0x08 / 0x10 / 0x20 = drop-row slot 0..3 received from that record (the kill drop common / rare, the steal common / rare, section 7 of `battle_data.md`).
* **`GRID`** (element grid presets, `[Game] GridPresets`, `docs/rules/menus.md` section 5): u8 version (1), u16 preset count, then per preset u8 character id (0..47; characters mods add have no presets: the editor refuses them), u8 slot (0..2), u8 cell count and per cell u8 row (0..7, the element level - 1), u8 column (0..15), u16 element id, u8 copies (a stack cell's count 1..5, else 1). Each (character, slot) occurs once; a slot with no cells is not stored. A payload that is short, of another version, out of range or repeats a slot is read as no presets and replaced by the next write.
* **`SONG`, `MOVI`, `FACE`** (the Extras pages): bit sets, bit i = bit (i & 7) of payload byte i >> 3, the payload as long as its highest set bit needs (at most 256 bits). `SONG`: song ids (the song table's numbers, `formats/audio.md` section 2.1; the remastered and the original music count as the same song). `MOVI`: movie keys, (disc - 1) * 32 + the movie number of the disc's movie records (`formats/movies.md` section 2). `FACE`: dialogue face ids 0..91 (the 2021 and the 1999 portrait of a face are one bit). Code: `save/extras_unlocks.*`; test `test_extras`.
* **`CHAR`, `ELEM`, `KEYI`** (what some save of the player had): one byte per id, the payload as long as the highest id marked + 1; bit 0x01 = had. `CHAR`: character ids 0..43 recruited (head 0x590 bitmap). `ELEM`: element ids 1..0x7F in the element stock (a stack with copies) or in a grid cell of a recruited character (the cell's id, bits 0-8). `KEYI`: key item ids 1..64 held (head 0x180, bit `id - 1`). Marked from the open game after it is loaded (Continue, Load, Continue+), after the menu's Save wrote it and after an auto-save (`Collection::record_slot`, `App::record_slot`).
* **`ELPL`** (where enemies were met, written while CrossWalk is on, `crosswalk.md`): repeated entries of u16 `monster.bin` record id, u16 length and that many bytes of UTF-8 place name.
* **Writes.** Rewritten whole (`collection.dat.tmp`, then a rename) whenever a field battle, a load or a save, or an Extras unlock changes it, or a grid preset is saved, and by the Chronicle's Reset (its Options page, `docs/rules/menus.md` 17.9), which empties it except for the `GRID` chunk. A `--config` run reads it and records in memory only. A file with a bad size, magic, version, chunk table or checksum is renamed `collection.dat.bad` with a warning and the collection starts empty.
* Code: `save::Collection` (`src/save/collection.*`), `save::GridPresets` (`src/save/grid_preset.*`), `app/app_collection.cpp`; tests `test_collection`, `test_records`.

### 13.2 Dialogue log file (`OpenCross\dialogue_log.txt`)

OpenCross only. The dialogue log (`[Game] OpenCrossMenu`, `docs/rules/menus.md` section 17.7): the messages read in every game, newest last, in the OpenCross save folder above, never part of a save.

* **Layout.** UTF-8 text, LF line ends (a CR before an LF is ignored). The first line is `OpenCross dialogue log 1`. Then one entry per line, its fields separated by tabs; inside a field a backslash escapes a tab (`\t`), a line feed (`\n`), a carriage return (`\r`) and itself (`\\`), and any other character after a backslash stands for itself.
  * `L` face speaker text choice [voice ...]: a message. face = the portrait's RDE face id (decimal, -1 none); speaker = the name the text leads with (else the portrait's character, empty unknown); text = the text as the window showed it, its lines and pages separated by line feeds; choice = the option picked (empty: not a choice); then one field per voice file its pages played, a path below a `voices` folder (`formats/mods.md` section 5), in page order.
  * `D` seconds area: a loaded game; seconds = its play time, area = the first line of the save's location caption.
  * A line of another kind or with a bad number is skipped.
* **Size.** The newest 1,000 entries are kept. A new entry is appended to the file; once the file would hold 2,000 entry lines it is rewritten with the newest 1,000 (`dialogue_log.txt.tmp`, then a rename). A load keeps the newest 1,000. The log window's *Clear log* (asked Yes / No) rewrites it with no entry.
* **Writes.** Only a run with the player's own ini writes it; a `--config` run reads it and logs in memory. A file whose first line is not the header is renamed `dialogue_log.txt.bad` with a warning and the log starts empty.
* Code: `save::DialogueLog` (`src/save/dialogue_log.*`), `app/app_dialogue_log.cpp`; test `test_dialogue_log`.

## 14. New Game+ and Continue+

State transforms in `game::ngplus` (`src/game/new_game_plus.*`) over the slot image; variable 0x7E carries the state (section 4, head 0x42).

* **Cleared save.** The ending's save prompt first returns, for every recruited character (or one in the E5/E6 bitmap), the elements of its grid (stacks with their copies; a cell's count is the equipped nibble when the element table flags it as counted, else 1; each cell then keeps only bits 14-15 and its nibble, indexed with the 48-cell stride, is cleared) and its five gear words to the stock (ids < 0x200 one item; 0x200..0x3FF an element, five copies for 0x261..0x26B else one; 0x400..0x43F sets that key-item bit; 0x1000.. one copy of element id - 0x1000), then sets variable 0x7E = 3. Loading such a save re-enters the ending room, whose title list offers *New Game +* and *Continue +*. The Continue+ list refuses a slot whose head 0x42 bit 0 is set ("completed") or bit 1 is set (already a + game).
* **Carry-over** (`carry_over`, onto the fresh new game or onto the loaded save): per character record (all 44) the dynamic state of section 6 (rec +0x02, +0xA8, max / current HP, HP extra and pending, the six stats, the growth bonus bytes, unlocked-level masks and the names of characters neither recruited nor in the E5/E6 bitmap of the target) while the target keeps its innate colour bit, gear, model byte and grid; status byte cleared. Items and elements are added into the target's stock (cap 99 per stack), except items 0x26, 0x3F, 0x40, 0xC0, 0xC1, 0x3D, 0xD6, 0xEC, 0xDA, 0xFD, 0x58 (the unique weapons, medals and keepsakes) and the elements that are summons or of no kind (`battle_data.md` section 5, `data::element_kind`: in the game's records 0x25..0x30, the 12 summons, and every id from 0x7E up); a mod's element record is carried unless it is a summon or of no kind. Gold is added (cap 9,999,999). Stars total / current are copied (preview stars = total) and the star unlocks of stars 0..total-1 are ORed into the masks. Obtained-frames bits are ORed. The carry-over bitmaps (steps 52-53) become `cleared carry-over bitmaps | cleared recruited | cleared E5/E6 bitmap (steps 46-47)` (the second word masked to 12 bits). Variables 0x3E0..0x3FF (the Dopplegang pool) are ORed. Variable 0x7E = 2 (head 0x42 bits 0-1 = 2). Key items gain Relief Charm and Time Shifter; Continue+ also gains the Time Egg (bit 52).
* **New Game+ start.** A normal new game plus the carry-over: Serge alone recruited and in the party, gold 100 + carried, play time 0, frames 0x203, the debug-mode variable 0x34 kept. The ending room's script then names Serge and builds the dream party. FE 3F (Serge's room at the real start) resets the party to {Serge, -, -}; with variable 0x7E != 0 it keeps the carried state and ensures Relief Charm + Time Shifter, with 0x7E == 0 it builds a fresh game.

### 14.1 New game state

`game::newgame` (`src/game/new_game.*`) builds the two states of a new game as transforms on the slot image.

* **Opening (title, field op FE 2F).** Records from `char20.bin` (the dream set; `dream_records` set), default names, every record at full HP with growth bytes 0, unlock masks `{0x40, 0x40, 0x40, 0, 0, 0, 0, 0}`, every grid cell's equipped nibble 5, items and elements emptied, gold 100, 20 stars (total, current and preview), then the star unlocks of stars 0..19. Options word 2 (Accuracy Selection = Auto; the other three bytes 0), the default pad tables, play time 0, party `{Serge, -, -}`, relief member 0xFF, only Serge recruited, key items = Time Shifter only, frames 0x203, variables 0..0x3CF = 0 and variable 0x42 = 0. Variables 0x3D0..0x3FE are re-seeded: 0x3D2 = 0x3F, and 0x3E0, 0x3E2, 0x3E6, 0x3E8, 0x3F0 = 0x40A, 0x404, 0x2060, 0x80, 0x2000 (0x3E0..0x3FE are the 256-bit Dopplegang pool, so these are the creatures it starts with); the rest are 0.
* **Real start (FE 3F, normal branch).** The same, but records from `char.bin` with names kept, 0 stars and no star unlocks. A New Game+ skips this and keeps the carried state (section 14).
* **Growth snapshot.** Per record, with `star` = the total star count: `hp_extra` := max HP and `bonus[2k]` := the current stat (attack, hit, defence, evade, magic, magic defence); pending gains are `bonus[2k+1]` and the HP pending word, each `growth_roll(gap, star)` with gap = the `lv99para.bin` value minus the current value. `growth_roll` draws `rnd(1, 999)` and returns `round(2 * roll * gap / ((101 - star) * 1000))`, a fraction of .5 or more rounding up; the HP roll gets +2 and is clamped to 0..999. One RNG serves all records in order; per record the rolls go HP, attack, hit, defence, evade, magic, magic defence.
* **Key items.** The Time Shifter (key item 62) is granted by every new game (`reset_party`) and by every load (`ensure_time_shifter`). The Relief Charm (key item 61) is granted only by the New Game+ branch of FE 3F and by the carry-over; a normal new game does not have it.
* **Pip on Continue+ (RDE; differs from the PS1 on purpose).** The carry-over above copies Pip's stats, growth words and masks from the cleared game whether they are better or worse than the loaded save's, and the loaded save keeps its own form byte. RDE captures (cleared game at 60 stars, loaded save at 10): a cleared Demonic Beast at 900 HP / ATK 90 over a base Pip at 300 / 20 gives a base Pip (0x2B) at 900 / 90 with the cleared masks 3fc 3fc 1f8 1f8 1f0 e0 c0 c0; a cleared base Pip at 300 / 20 over one at 900 / 90 gives 300 / 20; Kid at 200 HP / ATK 20 in the cleared game replaces 500 / 60. A later evolution and star-up then opens the new form's levels on top of the carried ones (`rules/battle.md` section 8.3: the star-up ORs every star's cell of the form's column; captured: carried column-4 masks 3fc 3fc 1f8 1f8 1f0 e0 c0 c0, Divine Beast star-up at 51 stars, 3fc 3fc 1f8 1f8 1f8 1f8 f0 f0). When Pip (record 43) is in a form (model byte 0x2B..0x30), `rde_playinit_end` re-rolls his seven pending growth values against the `char.bin` / `lv99para.bin` record of that form: with stars < 99, pending = `rand() % ((target - snapshot) / (99 - stars) + 1)`, 0 when the snapshot is not below the target; with 99 stars all 0; the snapshot read is the carried growth snapshot (captured: carried snapshots 7 / 85 / 7 / 20 / 8 / 7 against record 43 at 60 stars gave pending 0 or 1). The unlock masks of the cleared save are then ORed into Pip's. The PS1 has no re-roll; its Pip keeps the carried pending words.

## 15. USA build saves

The USA discs (SLUS-01041, SLUS-01080) write the same single-block file with the same 0x2000-byte layout. Their save and load code is the Japanese build's, recompiled: every block offset, bit width, step order, the image map, the version 0x106 stamp and the checksum rule of sections 3 to 6 are identical, so a block decodes and re-packs with the same codec. What differs:

| field | Japanese build (RDE) | USA build |
|---|---|---|
| card file name | `BISLPSP02364CHRONOnn` | `BASLUSP01041USCHROnn` (`BA` = America region prefix) |
| header title (0x04) | `クロノ・クロス　` + fullwidth (slot + 1) | `ＣＨＲＯＮＯ　ＣＲＯＳＳ　` + fullwidth (slot + 1), Shift-JIS, 30 bytes, NUL to 0x24 |
| preview leader name (0x28, 12 bytes) | Serge's name converted to Shift-JIS | the first 12 bytes of Serge's name record as stored, in the USA game font |
| name records (image 0xD80C, stream step 37) | Japanese game font | USA game font: 0x20 space, 0x28..0x31 digits, 0x32..0x4B A-Z, 0x4C..0x65 a-z; the 11-bit symbol coding is unchanged |

The default names a USA new game puts in the 44 records are the English names of the character list in section 4 (`Serge` ... `Pip`). Item, element, character and room numbering, script variables, the key-item bits and the party bytes have the same meaning in both builds.

**Converting a Japanese block for the USA build** (`tools/py/cc_save_forge.py --region usa`): rewrite the title, replace the 44 name records with the USA defaults (a Japanese name has no USA font form), copy the preview leader name from record 0, rename the directory frame (XOR recomputed) and recompute the checksum. Everything else is carried over byte for byte. Checked on the USA disc in the emulator: a converted slot of a real RDE save loads into the saved room with the saved party, gold, key items, item and element stock, names, unlock masks and character records (HP, stats, gear, model, grid) all equal to the block. After the load the game itself marks the grid cells beyond a character's unlocked levels (bit 14 of the cell word), as it does on the Japanese build. Custom names (`ext_save.dat`, RDE only) are not carried over.

## 16. The side file (`wide\<key>.ocx`)

OpenCross only. What the block's stream has no room for goes into a side file in the `wide` subfolder of the OpenCross page's folder (section 13), for every slot write (memory card, auto-save, page). A block read without its file is a plain save; RDE and the PS1 game read it as such. Code: `save::set_wide_store`, `encode_block` / `decode_block` (`src/save/cc_save.*`); test `test_save`.

* **Link:** the block's tail record (section 3) holds entry 2, the u64 key of the side file: the FNV-1a hash (64-bit) of the file's content, so the file name `<key as 16 lowercase hex digits>.ocx` follows the content and an older block keeps pointing at its own file. No side data = no entry and no file. Without a save folder the side data is dropped with a warning; a missing file is logged and the slot loads as the block has it.
* **File:** `"OCXD"`, u32 version 1, then sections `{u16 tag, u32 size, size bytes}` to the end of the file; a reader skips a tag it does not know. More state the block cannot hold gets a tag of its own here.
* **Section 1, element ids past 511:** `u16 n` + n x `{u16 stock slot, u16 id, u8 qty}`, then `u16 m` + m x `{u8 character, u8 grid cell, u16 id}`. The stream holds these stacks and cells as empty; a load lays them back over the decoded slot.
* **Section 3, the names of those elements:** `u16 n` + n x `{u16 id, u8 length, length bytes}`, for each id of section 1 that is a record mods add by name (`docs/formats/mods.md` 1.3). Their ids follow the mods enabled, so a load gives every stack and cell of a saved name the id that name has now, and empties those of a name no mod adds any more (`save::set_element_names`).
* **Section 4, the variables mods add:** `u16 n` + n x `{u8 length, length bytes of name, u16 value}`, in name order, for every mod variable that is not 0 (`docs/formats/mods.md` 8, `[Variables]`; `SaveSlot::mod_vars`). Names no enabled mod has are written back as they were read.
* **Section 5, item ids past 255:** `u16 n` + n x `{u16 item slot, u16 id, u8 qty}`, then `u16 m` + m x `{u8 character, u8 equipment slot (0 weapon, 1 armour, 2..4 accessories), u16 id}`. The game's item tables end at 255, so the stream holds these stacks and equipment slots as empty; a load lays them back.
* **Section 6, the names of those items:** as section 3, for the ids of section 5 that are items mods add by name (`docs/formats/mods.md` 1.3, `[Items]`); a load gives every stack and slot of a saved name the id it has now and empties those of a name no mod adds any more (`save::set_item_names`).
* **Section 7, key items past 64:** `u16 n` + n x `u16 id`, the owned key items mods add (`docs/formats/mods.md` 8, `[KeyItems]`; `SaveSlot::key_items_wide`). The block's 64 bits hold only the game's.
* **Section 8, the names of those key items:** as section 3; a load gives each saved name the id it has now, and a name no mod adds any more is no longer owned (`save::set_key_item_names`).
* **Section 9, characters mods add by name** (`docs/formats/mods.md` 8, `[Characters]`): `u16 n` + n x {`u16 id`, `u8 length`, the name, 219 bytes of state}: every added character's whole record (`SaveSlot::chars` past the block's 44: the bytes colour, rec +0x02, rec +0xA8, status, ATK, DEF, HIT, EVD, MAG, MDEF, flags; the u16 words max HP, current HP, HP extra, pending, weapon, armour, the three accessories, model byte; the 12 growth bonus bytes; 48 grid words in full; 8 unlocked-level masks; 48 equipped nibbles one per byte; the 16-byte name record). Its flags byte holds what the head and image bitmaps hold for the game's 44 (`save::CharFlag`: recruited, party lock, party-screen exclusion, the FE 6F roster, the New Game+ carry-over). A load gives each name the id it has now; a name no mod adds any more drops its character (`save::set_character_names`, which also sizes `SaveSlot::chars` to the characters the mods add).
* **Section 10, the seats those characters hold:** 3 x `u16` (the party seats: an id of section 9, a game character's id 0..43, 0xFFFE empty, 0xFFFF the block's seat), `u16` (the Relief Charm member), `u16 n` + n x `u16` (the reserve slots), each an id of section 9 or 0xFFFF. The relief byte 0x59F and the tail record's reserve hold 0xFF where an added character sits. The block's party (bytes 0x59C..0x59E, their copy in variables 0x0C..0x10 and the summary's 0x34..0x36) shows a seat holding one as empty, and when one leads, the party's game characters move up (Serge alone when it has none): RDE does not play a save whose leader seat is empty (nobody moves in the field and the main menu never opens; checked in RDE). The party is read back from this section; a seat whose character is gone is empty.
