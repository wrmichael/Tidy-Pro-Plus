# Merging this fork back into Charles's repo

> **Decision (2026-12-25): not planned.** The fork moves forward on its own.
> This note is kept as a record of where the two stood, in case that changes.

This fork is wrmichael/Tidy-Pro-Plus (AC9HP). The original is
hardwaremack-prog/Tidy-Pro-Plus (Charles, KD8WKY). This note says where the
two stand and what a merge would take. Status as of 2026-12-25.

## Where things stand

| | Charles's `main` | This fork |
|---|---|---|
| Last change | 2026-12-16 (TidyOS Pro 3.6.25) | 2026-12-25 (3.6.88 / Shelf 1.22.62, plus `p4-fixes`) |
| Commits since the shared start | 48 | 198 (`main`) plus 7 (`p4-fixes`) |
| Files changed since the shared start | 175 | 376 |

- **The shared start** is upstream commit `9bf579b` (3.6.8, 2026-12-08).
- **Same code, separate history.** On 2026-12-19 the fork took in Charles's
  3.6.25 as a file upload (commits `68ae1a4`..`c923ea0`, "upstream 3.6.25 +
  SMB…"), not as a git merge. Git therefore sees two separate histories.
  - Of the 175 files Charles changed, 87 are byte-identical in the fork.
  - The other 36 differ only by the fork's own later changes on top.
  - The fork's `main` holds all of Charles's 3.6.25 code.
- **Files Charles has that the fork lacks:** 45 files, all of them media or
  docs, no code:
  - `docs/p4-songs/*.mid`
  - `tools/seed/Music/*.mid` and `tools/seed/Pictures/*`
  - `docs/oled-inline-tidypro-xiao.png`
- **Charles's other branches** (`esp32-p4`, `xiao-esp32s3-vga`,
  `fix/3.6.17-files-music`) are older. None has anything that isn't already
  in his `main`.

## Trial merge (`git merge upstream/main` into `p4-fixes`)

- 26 files conflict:
  - 5 binaries (`.bin` / `.gz`).
  - Manifests and JSON: `manifest-pro-p4*.json`, `parts.json`,
    `shelf/ota/shelf-p4-dual.json`.
  - `build.sh`, `index.html`, `tools/package.py`.
  - The Shelf: `board.h`, `main.cpp`, `p4_lcd.h`, `p4_seriallog.cpp`,
    `p4_speaker.cpp/.h`, `p4_touchui.cpp`.
  - `TidyBoot/boot.cpp`, `TidyBoot/p4_lcd.h`, `TidyOSPro/config.h`,
    `TidyOSPro/p4_seriallog.cpp`.
  - Two SQLite library files.
- In every conflict, the fork's side is Charles's 3.6.25 plus later changes.
  The right answer is always the fork's version.
- 45 files merge in from Charles with no conflict: the MIDI songs and
  pictures above.

## Step 1 (cheap, do this first): join the two histories

Merge Charles's `main` into the fork once. Git then knows the fork already
contains his work, and later merges in either direction become normal.

```sh
git remote add upstream https://github.com/hardwaremack-prog/Tidy-Pro-Plus.git   # once
git fetch upstream
git checkout main                     # after p4-fixes is merged into main
git merge upstream/main               # conflicts: keep ours
git checkout --ours -- .              # every conflicted file: the fork's version
git add -A
git commit                            # the MIDI/picture files arrive as new files
```

Check before committing:
- `git status` should show the 45 new media files.
- `tools/build-p4.sh all` should build.

The fork's code doesn't change, so nothing needs reflashing.

## Step 2: get the work to Charles

He can take it in one of two ways. The choice is his.

### A. Take the fork as the new baseline: one big pull request

After step 1, open a PR from `wrmichael:main` to `hardwaremack-prog:main`. It
will merge with no conflicts, because his `main` is an ancestor. Before
opening it, settle these:

- **Fork-specific names and addresses.** Decide with Charles which stay:
  - `ota.cpp`: `SHELF_OTA_BASE` points at `wrmichael.github.io`. The Shelf's
    own updater would pull from the fork.
  - `index.html` and `README.md` link to the fork. So do `MANUAL.md`, the
    flasher page, and the Builder Studio link.
  - The User-Agent strings in `api_tools.cpp`, `p4_books.cpp` and
    `p4_eqsl.cpp` say "AC9HP". The KiwiSDR relay (`kiwi_relay_py.h`) logs in
    as AC9HP.
  - The AC9HP / KD8WKY splash screens, games and visualizer credits are
    features. They are probably fine; ask.
- **Version numbers.** Both sides used 3.6.x for different code. Charles
  stopped at 3.6.25; the fork's 3.6.26–3.6.88 never existed upstream. If he
  takes the fork as is, his next release continues from 3.6.88.
- **Other boards were not tested.** The fork changed shared code that the
  Heltec V3/V4, V4-R8, V4-MMC and XIAO builds also use. Those builds were
  repackaged by `tools/package.py` but never run on hardware here. Examples:
  - `api_tools.cpp`, `ota.cpp`, `thumb_import.cpp`.
  - The task memory-leak fix (`1b8a3fe`).
  - The TLS and low-memory guards.

  Run a full `build.sh` (all boards) and ask Charles to test a V4.
- **Size.** About 210,000 lines added. Most of that is vendored libraries
  (Opus, ft8lib, fonts, SQLite), MIDI files and firmware binaries.

### B. Pick only the fixes he wants: small pull requests

Each PR starts from Charles's `main` and carries one fix. These apply to his
code with little or no change, and also help his other boards:

| Fix | Fork commit | Files |
|---|---|---|
| Background tasks leaked their locals (`vTaskDelete(nullptr)` inside the body) | `1b8a3fe`, `16a3ddb` | api_tools, ota, thumb_import (shared); p4_* (P4 only) |
| TLS (mbedTLS) memory in PSRAM on the P4 | `0434ef8` | main.cpp, TidyOSPro/core.cpp (`#if SHELF_P4 / TIDYOS_P4`) |
| millis() wraparound fixes, Windows/macOS build fix | `8010bc5` | several |
| `GAME_PIGHOP` missing from p4_games.h | `4525506` | P4 only, fork-only code |

The P4 Shelf features don't exist upstream at all, so they can't be split
off this way. They need option A. Examples:
- Radio, SWL, KiwiSDR.
- LibriVox and Read aloud.
- eQSL, Ham Clock, APRS, the games and the visualizers.

## Rules that keep this mergeable

- Don't delete or restructure code for the other boards. Put P4 work in
  `p4_*` files or inside `#if defined(SHELF_P4)` / `#ifdef TIDYOS_P4`.
- A shared fix (one that helps every board) goes in a commit of its own, so
  it can be cherry-picked.
- Some files are duplicated between `source/TidyBoot`, `source/TidyOSPro` and
  `source/ShelfDual/ShelfV4` (`p4_font.h`, `p4_lcd.h`, `p4_es8311.*`,
  `p4_seriallog.*`). They must stay identical; `build.sh` and
  `tools/build-p4.sh` refuse to build if they differ.
