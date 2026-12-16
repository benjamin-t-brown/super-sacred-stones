# T7-03 EU campaign sweep

The sweep uses the verified European ROM (SHA-1 `51b166dcca231369d7f98000766746dd4b98839c`) with a fresh Normal save, automatic recruitment, and turn-one victories. Coverage includes the main-story chapter openings and endings, world map transitions, and the credits through `campaign_end`.

Each route covers 24 playable maps. The shared sequence is Prologue, Chapters 1–5, Chapter 5x, and Chapters 6–8. Each route then covers its own Chapters 9–20 and both Endgame maps. The trace also records three interlude visits in order, Castle Frelia (`0x38`), the Chapter 8 Serafew flashback (`0x06`), and Castle Frelia again.

| Route | Chapter IDs in order |
| --- | --- |
| Eirika | 0, 1, 2, 3, 4, 6, 5, 7, 8, 9, 10, 11, 61, 12, 13, 14, 15, 16, 17, 18, 19, 20, 21, 22 |
| Ephraim | 0, 1, 2, 3, 4, 6, 5, 7, 8, 9, 23, 24, 62, 25, 26, 27, 28, 29, 30, 31, 32, 33, 34, 35 |

All ten route and language combinations reached `campaign_end` and exited successfully. Each run recorded 24 victories and 100 event starts. Eirika's route recorded 26 popups and Ephraim's recorded 28 in each language.

| Language | Eirika final frame | Ephraim final frame |
| --- | ---: | ---: |
| English | 294,310 | 295,901 |
| German | 326,936 | 329,983 |
| French | 310,246 | 313,150 |
| Spanish | 290,333 | 291,638 |
| Italian | 296,897 | 301,825 |

## Focused regressions

| Scenario | Verified behavior |
| --- | --- |
| `eu-battle-popup-it.json` | Chapter 2 completes a fully animated battle through the weapon-rank and weapon-break popups. The previous sprite script was cleared during native startup and ran past its end. The replacement uses a read-only script, a native sprite pointer, and the corrected EU popup tilemap. The Italian weapon-break text and both message IDs are asserted. |
| `eu-item-popups-it.json` | A Chapter 4 village reward with a full inventory shows *As. ferro ottenuta.* and *As. ferro inviata ai Riforn.* with the EU feminine message IDs. |
| `eu-stat-booster-popup.json` | Using an Energy Ring in Chapter 4 displays *Strength increased.* |
| `eu-juna-fruit-popup.json` | Using Juna Fruit in Chapter 4 displays the ROM's *3 Level lost.* message with one count. |

A 240 × 160 capture at frame 4460 of the Chapter 2 replay confirmed the popup border, icon, and Italian text. Both Windows EU builds passed with the executable image at `0x10000000` and dynamic base and high-entropy VA disabled.

Run the English campaign with `python3 tools/port/test_harness.py --exe build-headless-eu/fe8_headless.exe --rom $rom --campaign --jobs 2 --gdb gdb --out build-headless-eu/sweep`, where `$rom` points to the verified EU ROM. For another language, copy `tools/port/scenarios/campaign.json` into the build directory, set `start.language` to `de`, `fr`, `es`, or `it`, and pass the copy with `--scenario`. The focused scenarios in the table are under `tools/port/scenarios/` and also use `--scenario`.
