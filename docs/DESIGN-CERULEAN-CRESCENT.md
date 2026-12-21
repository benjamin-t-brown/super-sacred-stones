# Cerulean Crescent v2.12 — ROM Audit & Native C Porting Design

This document records the automated audit of `CeruleanCrescent.gba` (patched via `Cerulean Crescent 2.12.ups`) against clean Fire Emblem: The Sacred Stones (USA, Australia), performed with [tools/port/inspect_cc_rom.py](../tools/port/inspect_cc_rom.py). Discovered symbol addresses are exported to [port/data/rom_symbols_cc.txt](../port/data/rom_symbols_cc.txt) (733 symbols in the repository's `<name> <8-hex-lowercase-address>` format).

> **Note:** ROM files and patch files are never committed to the repository. All addresses below are GBA bus addresses (`0x08000000 + file_offset`).

---

## 1. ROM & Patch Identity

| Field | Clean FE8 US | Cerulean Crescent 2.12 |
| --- | --- | --- |
| Filename | `Fire Emblem - The Sacred Stones (USA, Australia).gba` | `CeruleanCrescent.gba` |
| SHA-1 | `c25b145e37456171ada4b0d440bf88a19f4d509f` | `557a16735eaabbf86df553dcb3186f4c5cb3c9f3` |
| Size | `16,777,216` bytes (16 MiB) | `32,800,556` bytes (~31.28 MiB, expanded by `16,023,340` bytes) |
| Header Title | `FIREEMBLEM2E` | `FIREEMBLEM2E` |
| Game Code | `BE8E` | `BE8E` |
| Header Checksum | Valid (`True`) | Valid (`True`) |
| Vanilla Header Changes (`0x04..0xC0`) | — | None |
| Vanilla `.text` Changed Bytes (`< 0x080D74C8`) | — | `10,041` bytes across `1,116` contiguous/grouped regions |

### UPS Verification (`Cerulean Crescent 2.12.ups`)

Verified with `python tools/port/inspect_cc_rom.py <cc.gba> --ups <patch.ups>`:

- **UPS SHA-1:** `d8cfbc627cc17906774f6d94b96ed219d6f21a6a`
- **UPS Size:** `17,819,622` bytes
- **Input CRC32:** `0xA47246AE`
- **Output CRC32:** `0xDC071CC2`
- **Patch CRC32:** `0x2FE4955F`
- **XOR Runs:** `1,145,481`

---

## 2. Memory Layout Observations

Cerulean Crescent stays within the 32 MiB GBA ROM address window (`0x08000000..0x09F47EAC`) and preserves the standard FE8 US fixed-address model:

- **`0x08000000..0x080D74C7` (Vanilla `.text`):** Contains `10,041` modified bytes implementing Thumb/ARM hooks, literal-pool redirects, and inline patches.
- **`0x080E0000..0x08FFFFFF` (Vanilla data / free space):** Houses the bulk of Cerulean Crescent's custom SkillSystem/FEBuilder Thumb routines and dispatch tables—concentrated especially in `0x08B20000..0x08B90000`, `0x080F0000..0x0810FFFF`, `0x08120000..0x0812FFFF`, `0x08CD0000`, and `0x08E40000..0x08E5FFFF`.
- **Vacated Text Region (`0x0815D48C..0x081609BC`):** Because the main text pointer table was repointed to `0x09C8C2F4`, the patch reuses the vacated region for custom code (including item menu callbacks and rooted ASMC handlers at `0x0815D49D`, `0x0815D811`, `0x0815D83D`, `0x0815D88D`).
- **`0x09000000..0x09F47EAC` (Expanded 16–32 MiB region):** Stores repointed tables (classes, items, text, portraits, map assets, battle animations/palettes, menus, sound room, quotes, custom spell animation assets) and bulk game assets. Only 1 of the 828 vanilla `.text` transfer candidates jumps directly into `>= 0x09000000` (`0x09F1xxxx`).

---

## 3. Audited FEBuilder / FE8U Data Tables

Out of **64 audited table slots** (plus resolved `huffman_root_node` = 65 records):
- **51 tables are repointed**
- **13 tables remain at their clean US addresses** (several modified in place)
- **0 table anchors are overwritten**

### 3.1 Repointed Tables (51)

| Table | Clean US Address | CC Address | Notes |
| --- | --- | --- | --- |
| `classes` | `0x08807110` | `0x0925C970` | 3,898 / 10,752 bytes changed in prefix |
| `items` | `0x08809B10` | `0x09262770` | 2,226 / 7,416 bytes changed in prefix |
| `text` | `0x0815D48C` | `0x09C8C2F4` | 11,288 / 13,616 bytes changed in prefix |
| `portraits` | `0x088ACBC4` | `0x0901ABD4` | Record size `0x1C` |
| `map_tilesets_and_palettes` | `0x088B363C` | `0x098262B4` | Split out of shared US table |
| `map_tile_configuration` | `0x088B363C` | `0x098266B4` | Split out of shared US table |
| `map_layouts` | `0x088B363C` | `0x09826AB4` | Split out of shared US table |
| `map_changes` | `0x088B363C` | `0x09826EB4` | Split out of shared US table |
| `map_tile_animation` | `0x088B363C` | `0x098272B4` | Split out of shared US table |
| `chapter_event_groups` | `0x088B363C` | `0x098276B4` | Split out of shared US table |
| `battle_animations` | `0x08C00008` | `0x09258AD0` | Record size `0x20` |
| `battle_animation_palettes` | `0x08EF8008` | `0x09CE32FC` | Record size `0x10` |
| `item_spell_associations` | `0x088AFBD8` | `0x09823DD0` | Record size `0x10` |
| `spell_animation_dispatch` | `0x085D4E60` | `0x09009538` | Slot 72 (`0x01009658`) redirects to `0x0895D7ED` |
| `battle_quotes` | `0x089EC6BC` | `0x09CA3428` | — |
| `defeat_quotes` | `0x089ECD4C` | `0x09CA6438` | — |
| `forced_deployment` | `0x089ED64C` | `0x09EB8FD8` | — |
| `conversation_backgrounds` | `0x0895DD1C` | `0x099DD3F4` | — |
| `item_icons` | `0x085926F4` | `0x09010A70` | — |
| `standing_map_sprites` | `0x088AF880` | `0x09048524` | — |
| `moving_map_sprites` | `0x089A2E00` | `0x09261F70` | — |
| `affinity_bonuses` | `0x088B05F8` | `0x09044EC4` | — |
| `promotion_branches` | `0x0895DFA4` | `0x09261D70` | — |
| `sound_room` | `0x08A20E74` | `0x09C3D018` | — |
| `boss_battle_music` | `0x08758A60` | `0x09E88270` | — |
| `footstep_dispatch` | `0x08078DD8` | `0x09C0CBBC` | — |
| `prep_shop_inventory` | `0x08A188E4` | `0x0997D184` | — |
| `ending_titles` | `0x08A3D1B0` | `0x09E808D0` | — |
| `ending_entries_eirika` | `0x08A3CD68` | `0x09E810D0` | — |
| `unit_menu_items` | `0x0859CA34` | `0x08B601D4` | 46 entries (see Section 5) |
| `map_menu_items` | `0x0859CE6C` | `0x09C958B4` | 8 entries (adds `T. Turns`) |
| `item_menu_items` | `0x0859C5B4` | `0x09482848` | 4 entries (adds item menu entry `0x0505`) |
| `status_help_stats` | `0x08A00BC4` | `0x08B3C2A4` | — |
| `status_help_ranks` | `0x08A00F44` | `0x08A00EB8` | Shifted `-0x8C` |
| `world_map_palette_map` | `0x08A96064` | `0x09A8E69C` | — |
| `misc_ui_graphics` | `0x0859E8E0` | `0x08B2DDC0` | — |
| `battle_backgrounds` | `0x0875A794` | `0x09A17178` | — |
| `summon_config` | `0x0895F5A4` | `0x09D22078` | — |
| `battle_hud_background` | `0x08801C14` | `0x0985A698` | — |
| `battle_hud_left_name` | `0x08801F7C` | `0x0985AAFC` | — |
| `battle_hud_left_item` | `0x08801FF4` | `0x0985ABCC` | — |
| `battle_hud_right_name` | `0x08802044` | `0x0985AC4C` | — |
| `battle_hud_right_item` | `0x088020BC` | `0x0985AD10` | — |
| `ai_staff_dispatch` | `0x080D868C` | `0x09B2A970` | 13 entries |
| `ai_staff_dispatch_first` | `0x080D8690` | `0x09B2A974` | Follows `ai_staff_dispatch` |
| `item_usability_dispatch` | `0x080288B0` | `0x098231D0` | 19 unique handlers |
| `item_effect_dispatch` | `0x0802FC90` | `0x098235D0` | 16 unique handlers |
| `staff_target_dispatch` | `0x08028E8C` | `0x099C7920` | 12 unique handlers |
| `staff_animation_dispatch` | `0x08072594` | `0x099D66BC` | 3 unique handlers |
| `stat_booster_dispatch` | `0x0802F8B8` | `0x098239D0` | 11 unique handlers |
| `guide_chapters` | `0x08B12AE0` | `0x09B8C2FC` | — |

### 3.2 Retained Tables (13) & Huffman Root

| Table | Address | Changed Bytes in Prefix |
| --- | --- | --- |
| `chapters` | `0x088B0890` | `1,664 / 11,692` |
| `characters` | `0x08803D64` | `4,256 / 13,312` |
| `songs` | `0x08224470` | `472 / 8,000` |
| `character_palette_ids` | `0x0895EEA4` | `287 / 1,792` |
| `character_palette_classes` | `0x0895E0A4` | `291 / 1,792` |
| `world_map_begin_events` | `0x088B39EC` | `103 / 236` |
| `world_map_intro_events` | `0x088B3AD8` | `41 / 236` |
| `huffman_tree` | `0x0815A72C` | `0 / 11,612` |
| `huffman_root_pointer` | `0x0815D488` | `0 / 4` (points to `huffman_root_node` at `0x0815D484`) |
| `event_dispatch_low` | `0x08591B28` | `0 / 280` |
| `event_dispatch_world_map` | `0x08591C98` | `0 / 320` |
| `event_list_dispatch` | `0x089E84F4` | `0 / 136` |
| `item_icon_palette` | `0x085996F4` | `0 / 32` |

---

## 4. Custom Dispatch Chains & SkillSystem / Combat Hooks

`inspect_cc_rom.py` resolves four major indirect dispatch structures injected behind vanilla veneers:

1. **Battle Stat Calculation Chain (`battle_stat_chain`)**
   - Hook site: `0x0802A95C`
   - Modifier list: `0x08B60DCC`
   - **109 entries** (mix of vanilla calculation passes and custom SkillSystem / formula modifiers)
2. **Battle Hit Proc Chain (`battle_hit_proc_chain`)**
   - Hook site: `0x0802B3EC`
   - Modifier list: `0x08B514D0`
   - **40 entries** (pre-/post-hit skills, combat arts, and status procs)
3. **Unit Stat Getter Chains (`unit_stat_chains`)**
   - 5 hooked getters with twin-literal dispatcher wrappers:
     - `0x080191B0` → wrapper `0x08B5D900`, list `0x08B5DDA8` (**14 entries**)
     - `0x080191B8` → wrapper `0x08B5DAAC`, list `0x08B5F114` (**12 entries**)
     - `0x080191D0` → wrapper `0x08B5D91C`, list `0x08B5E06C` (**7 entries**)
     - `0x08019210` → wrapper `0x08B5D938`, list `0x08B5E254` (**12 entries**)
     - `0x08019224` → wrapper `0x08B5DA04`, list `0x08B5EC60` (**12 entries**)
4. **Custom Spell Animation Assets (`custom_spell_animation_assets`)**
   - Dispatch entry: `spell_animation_dispatch[72]` → handler `0x0895D7ED`
   - Asset table: `0x09009930` (**36 entries**, 20 bytes per spell)

---

## 5. Menu & UI Extensions

### 5.1 Unit Menu (`0x08B601D4`, 46 entries)

New or redirected entries relative to vanilla FE8 US:

| Action | Index | Text ID | Custom Callbacks |
| --- | --- | --- | --- |
| Escape | 1 | `0x0F06` | `available=0x08B3D925`, `select=0x08B3D95D` |
| Arrive | 2 | `0x0F08` | `available=0x08B3D97D`, `select=0x08B3D9C5` |
| Attack (x2) | 3, 4 | `0x067B` | `select=0x08B4F60D` |
| Lunge | 5 | `0x0E0B` | `available=0x08B4F629`, `select=0x08B4F671` |
| Stun | 6 | `0x0E0D` | `available=0x08B4F6F1`, `select=0x08B4F739` |
| Quick Rain | 7 | `0x0E0F` | `available=0x08B4F68D`, `select=0x08B4F6D5` |
| Capture | 8 | `0x0EDA` | `available=0x08B4BDB1`, `select=0x08B4BEDD` |
| Dance | 13 | `0x067E` | `available=0x08B4F3AD` |
| Summon | 16 | `0x0693` | `available=0x08B4F4FD` |
| Rally | 18 | `0x0E09` | `available=0x08B5AF85`, `select=0x08B5AFB1` |
| Leyline | 19 | `0x0E11` | `available=0x08B39DA9`, `select=0x08B39E05` |
| Stairs | 23 | `0x0EDF` | `available=0x08B3D6F5`, `select=0x08B3D79D` |
| Shove | 30 | `0x0E13` | `available=0x08B4DFE9`, `select=0x08B4E02D` |
| Smite | 31 | `0x0E15` | `available=0x08B4DF79`, `select=0x08B4DFBD` |
| Pivot | 32 | `0x0E17` | `available=0x08B4E059`, `select=0x08B4E09D` |
| Reposition | 33 | `0x0E19` | `available=0x08B4E0C9`, `select=0x08B4E10D` |
| Swap | 34 | `0x0E1B` | `available=0x08B4E139`, `select=0x08B4E17D` |
| Swarp | 35 | `0x0F76` | `available=0x08B4E1A9`, `select=0x08B4E1ED` |
| Supply | 42 | `0x068F` | `available=0x08B4F40D` |
| Special | 43 | `0x0F74` | `available=0x08B8D95D`, `draw=0x08B8DA6D`, `select=0x08B8D9E9` |
| Promote | 44 | `0x0FB6` | `available=0x080F8665`, `select=0x080F8719` |
| AoE | 45 | `0x0F89` | `available=0x0812BD81`, `select=0x0812BDA9` |

### 5.2 Map Menu (`0x09C958B4`, 8 entries)

- Index 7: `T. Turns` (`0x0EDD`) — `available=0x0804F449` (vanilla), `select=0x08103E59` (custom).

### 5.3 Item Menu (`0x09482848`, 4 entries)

- Index 3: Text ID `0x0505` (decodes as `Sword` in Huffman table) — `available=0x0815D7D5`, `draw=0x0815D721`, `select=0x0815D609` (all inside the vacated text region `0x0815D48C+`).

---

## 6. Vanilla `.text` Hook Audit

Summary of the `1,116` changed regions below `0x080D74C8`:

| Category | Region Count |
| --- | --- |
| `transfer_candidate` | `448` |
| `other_text_change` | `516` |
| `table_words` | `152` |

Transfer kinds observed across the `448` hook regions:
- `thumb_b`: `291`
- `thumb_bl`: `203`
- `thumb_literal_bx`: `181`
- `thumb_literal_bl_bx`: `71`
- `thumb_to_arm_literal_bx`: `37`
- `thumb_literal_mov_pc`: `22`
- `thumb_literal_bl_lr`: `22`
- `arm_literal_bx`: `1`

Transfer destinations:
- `vanilla_text` (`< 0x080D74C8`): `501`
- `vanilla_data` (`0x080D74C8..0x08FFFFFF`): `326`
- `expanded` (`>= 0x09000000`): `1`
- **315 unique external transfer targets** (all exported in [port/data/rom_symbols_cc.txt](../port/data/rom_symbols_cc.txt)).

Top 4 KiB vanilla `.text` hook clusters:
- `0x08018000` (21) — Unit helpers / stat accessors
- `0x08028000` (20) — Item usability & staff targeting
- `0x0802A000` (15) — Battle stat calculation (`battle_stat_chain`)
- `0x08016000` (13) — Core unit/item helpers
- `0x0802B000` (13) — Battle hit/combat resolution (`battle_hit_proc_chain`)
- `0x08019000` (12) — Unit stat getters (`unit_stat_chains`)
- `0x0802C000` (11) — Combat follow-up / EXP / level-up
- `0x08022000` (10) — Unit action menus & targeting
- `0x08088000` (10) — Stat screen / UI help
- `0x0809C000` (10) — Prep / menu / map UI

Top 64 KiB external target buckets:
- `0x08B30000` (70), `0x08B40000` (44), `0x080F0000` (42), `0x08B50000` (40), `0x08B80000` (40), `0x08B60000` (25), `0x08100000` (19), `0x08E50000` (10).

---

## 7. Event ASMC Audit

- **Total changed ASMC call sites:** `2,539`
  - Rooted in chapter event scripts: `2,345`
  - Signature candidates (unrooted): `194`
- **Unique rooted ASMC targets:** `75`
  - External (`>= 0x080D74C8`): **`63`** (clusters in `0x080F8xxx..0x080FBxxx`, `0x08103xxx`, `0x0812Cxxx`, `0x0815Dxxx`, `0x08B5Cxxx`, `0x08B88xxx..0x08B8Dxxx`, `0x08CD9xxx`, `0x08E51xxx`)
  - Vanilla `.text` (`< 0x080D74C8`): **`12`**
- **Dynamic event call sites:** `5` (`0x009EE0CC`, `0x009EE73C`, `0x009EE780`, `0x009EE7B8`, `0x009EE810`)
- **Changed `ProcScr_` callbacks in place:** `0`
- **Changed event-list ASM predicates:** `0`

---

## 8. Phased Native C Porting Plan

Because the native port compiles FE8U C code directly against fixed GBA ROM/RAM addresses (`0x08000000`, `FE8_IMAGE_BASE=0x10000000`), porting Cerulean Crescent does **not** require translating every ARM/Thumb instruction blindly. Instead, we can layer native C overrides driven by the repointed ROM tables:

### Phase CC1 — ROM Audit & Symbol Manifest (current)
- [x] `tools/port/inspect_cc_rom.py` validates `CeruleanCrescent.gba` (and optional `.ups`), discovers all 64 table slots, custom dispatch chains, menu hooks, and ASMC calls.
- [x] `port/data/rom_symbols_cc.txt` exports 733 discovered symbols.
- [x] This design document records the baseline.
- [ ] Add a `FE8_ROM_VARIANT=cc` build option / runtime ROM table resolver that reads the 51 repointed table pointers from their anchor slots at startup (instead of assuming clean FE8 US offsets).

### Phase CC2 — Data Tables, Text, Maps & Asset Loading
- Wire repointed tables (`classes`, `items`, `text`, `portraits`, split `map_*` tables, `battle_animations`, `battle_animation_palettes`, `item_spell_associations`, `standing_map_sprites`, `moving_map_sprites`, `promotion_branches`, `sound_room`, `battle_hud_*`, etc.) into the port's ROM data accessors.
- Verify Huffman decoding with `huffman_tree` (`0x0815A72C`), `huffman_root_node` (`0x0815D484`), and repointed `text` (`0x09C8C2F4`).
- Add headless boot + chapter-load scenarios confirming titles, prologue map, units, and text render cleanly.

### Phase CC3 — SkillSystem Core & Combat Formula Engine
- Reimplement the 5 `unit_stat_chains` (`0x080191B0..0x08019224`) as ordered native C modifier lists.
- Reimplement `battle_stat_chain` (109 entries) and `battle_hit_proc_chain` (40 entries) in native C, starting with the core SkillSystem skills actually assigned in CC's character/class/item data.
- Add scenario-harness unit/combat verification comparing battle forecast and combat outcomes against GBA reference traces.

### Phase CC4 — Movement Skills, Custom Unit Actions & Menus
- Port the custom unit menu entries (`Escape`, `Arrive`, `Lunge`, `Stun`, `Quick Rain`, `Capture`, `Rally`, `Leyline`, `Stairs`, `Shove`, `Smite`, `Pivot`, `Reposition`, `Swap`, `Swarp`, `Special`, `Promote`, `AoE`), map menu `T. Turns`, and item menu entry `0x0505`.
- Wire the 6 repointed item/staff dispatch tables (`item_usability`, `item_effect`, `stat_booster`, `staff_target`, `staff_animation`, `ai_staff`).
- Port `custom_spell_animation_assets` (36 records at `0x09009930`) and handler `0x0895D7ED`.

### Phase CC5 — Event ASMCs & Full Playthrough Parity
- Implement native C dispatch for the **63 external rooted ASMC handlers** (and verify the 12 vanilla-text ASMC calls).
- Audit and support the 5 dynamic event call sites (`0x089EE0CC..0x089EE810`).
- Run multi-chapter headless scenario tests through `tools/port/test_harness.py` to confirm chapter transitions, custom events, saves, and combat parity.
