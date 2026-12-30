# Tidy Pro Plus — ESP32-P4 7″ Touch Board Manual

**Version covered: TidyOS Pro 3.6.93 / The Shelf 1.22.67**

> **By Charles KD8WKY** — original Tidy Pro Plus / TidyOS Pro / The Shelf.
> **Additional enhancements by AC9HP** — the P4 Shelf expansion described here
> (radio, ham tools, games, visualizers, media shelves, and more), built with
> Charles's permission.

This manual covers only the **Waveshare ESP32-P4-WIFI6-Touch-LCD-7B** build.
Other boards (Heltec V3/V4, Seeed XIAO) are covered in the main
[README](README.md).

*Screenshots in this manual are clean renders matching the Shelf UI
layout, colours and text.*

---

## Contents

1. [Hardware](#1-hardware)
2. [Installing / flashing](#2-installing--flashing)
3. [Boot menu](#3-boot-menu)
4. [Wi-Fi setup](#4-wi-fi-setup)
5. [The web interface](#5-the-web-interface)
6. [SD card layout](#6-sd-card-layout)
7. [The Shelf — home screen](#7-the-shelf--home-screen)
8. [Music, radio and audio](#8-music-radio-and-audio)
9. [Photos, video and eQSL](#9-photos-video-and-eqsl)
10. [Books and read-aloud](#10-books-and-read-aloud)
11. [Weather, news and daily cards](#11-weather-news-and-daily-cards)
12. [Ham Tools](#12-ham-tools)
13. [Games](#13-games)
14. [Visualizers](#14-visualizers)
15. [Settings, themes and resets](#15-settings-themes-and-resets)
16. [Updating (OTA)](#16-updating-ota)
17. [Troubleshooting](#17-troubleshooting)
18. [Known limits](#18-known-limits)
19. [Credits](#19-credits)

---

## 1. Hardware

| Item | Detail |
|---|---|
| Board | Waveshare **ESP32-P4-WIFI6-Touch-LCD-7B** |
| Chip | ESP32-P4 (RISC-V, dual core), 32 MB flash, 32 MB PSRAM |
| Display | 7″ 1024×600 IPS, MIPI-DSI (EK79007), capacitive touch (GT911) |
| Wi-Fi | ESP32-C6 co-processor over SDIO (Wi-Fi 6). **No Bluetooth** on this board build |
| Audio | ES8311 codec + amplifier + speaker header; ES7210 microphone (clap commands, voice visualizers) |
| Storage | microSD slot (4-bit SD/MMC) — strongly recommended, most media lives there |
| USB | USB-C **UART** port (flashing/serial), USB-C native port, USB-A host ports (keyboard/mouse in TidyOS Pro) |

Notes:

- There is **no LoRa radio, GPS, or 900 MHz field tools** on the P4 board —
  those belong to the Heltec builds.
- Use a good **USB data cable** and a power supply that can hold 5 V under
  load; marginal power causes random reboots that look like software bugs.
- A microSD card (FAT32) is effectively required for The Shelf's media,
  maps, radio channel list and logs.

## 2. Installing / flashing

You have three ways in. All install the same dual-boot image
(boot menu + TidyOS Pro + The Shelf).

### 2.1 Web flasher (easiest)

1. Open **https://wrmichael.github.io/Tidy-Pro-Plus/** in **Chrome or Edge**
   on a computer (Web Serial is required; it does not work in Safari/Firefox
   or on iPhone/iPad).
2. Plug the board into the computer using the USB-C port marked **UART**.
3. Find the **ESP32-P4 7″ touch** card, choose **dual boot**, click
   **Install**, and pick the board's serial port when Chrome asks.
4. First install: ticking *Erase the whole board first* is recommended.
   Erasing wipes on-board files/settings, **not** the microSD card.

If no port appears or it can't connect: **hold BOOT, tap RST, release BOOT**,
then click Install again. That puts the chip in download mode.

### 2.2 Firmware zip + flash.bat (Windows)

Release zips contain `flash.bat` beside the `.bin` files.

1. Unzip somewhere simple (e.g. Downloads).
2. Plug in the UART USB-C port; note the COM port in Device Manager
   (e.g. COM3).
3. In **PowerShell**, from the unzipped folder:

   ```powershell
   .\flash.bat 3
   ```

   Replace `3` with your COM number (`.\flash.bat COM3` also works).
   **In PowerShell the `.\` is required** — plain `flash 3` fails with
   "not recognized". In classic `cmd.exe`, `flash 3` works.
4. If it won't connect, hold **BOOT**, tap **RST**, release **BOOT**, retry.

The script checks the four files exist, flashes at the right offsets, and
tells you what to look for on screen.

### 2.3 Any OS (esptool)

Advanced users can flash the four binaries in `firmware/` with esptool at the
offsets in `manifest-pro-p4-dual.json`. The web flasher and zip already do
this correctly; prefer them.

## 3. Boot menu

On power-up the boot menu shows three tiles:

- **TidyOS Pro** — the desktop-style system (apps, Builder, files).
- **The Shelf** — the media/ham/games system this manual mostly covers.
- **Safe Mode (no settings)** — The Shelf with defaults only: no saved
  settings or Wi-Fi credentials are used (nothing is erased), it starts its
  own hotspot, and it skips weather/news fetching. Use this to recover from
  a bad setting or a reboot loop (see [Troubleshooting](#17-troubleshooting)).

Tap a tile, or wait and it boots the last one used. First start may ask for
a quick **touch calibration** (tap the targets); it times out after a few
seconds if untouched. Calibration is saved.

## 4. Wi-Fi setup

The Shelf needs Wi-Fi for radio, weather, ham data, books, eQSL and updates.

- **First boot / no saved network:** The Shelf starts its own hotspot and
  shows the network name and web address on screen. Join that hotspot with a
  phone/computer, open the address, and enter your home Wi-Fi in the web
  interface — or use **Settings → Wi-Fi** on the device (on-screen keyboard).
- **Already connected:** the home screen shows signal strength and the
  device's IP address. The **Web address** button shows the URL to open.
- Credentials are stored in NVS on the device only. They are never uploaded
  anywhere. SMB/eQSL passwords likewise stay on the device.
- The clock sets itself from NTP once online (local time + UTC are both
  shown). If times look wrong, check Wi-Fi first.

## 5. The web interface

Open the address shown on the device (e.g. `http://192.168.x.x/`) from any
browser on the same network. From there you can:

- **Browse shelves:** Music, MIDI, Opus, Pictures, Videos, eQSL, Books and
  other folders on the SD card.
- **Upload files**, including **folder upload** (drag a folder; Artist/Album
  structure is preserved, existing files are skipped, uploads are
  CRC-verified and resumable in chunks — a dropped upload can be retried and
  only missing/damaged files re-send).
- **Play in the browser**, download, rename and delete files.
- **Delete All** per shelf (web only): shows a count and requires typing
  `DELETE` to confirm. It deletes recursively, including subfolders.
- **Convert on upload:**
  - **Photos** are scaled to fit **1024×600** (never upscaled, JPEG quality
    ~0.85) for fast on-device display. eQSL cards are exempt (kept up to
    1600 px so they stay readable). A **Shrink / Convert** batch button fixes
    existing large or AVIF/WebP/HEIC photos in place — the P4 cannot decode
    AVIF, so convert those to JPEG.
  - **Video** (MP4/MOV/WebM etc.) is converted in your browser to
    1008×584 @ 15 fps MJPEG + WAV sidecar, which the P4 can play (it has no
    H.264/HEVC decoder). For iPhone HEVC originals, use Safari for the
    conversion. Turning the Shrink/convert toggle off uploads the original
    untouched (it may not play on-device).
  - **Music** uploads as-is (MP3/WAV/FLAC/Opus/MIDI). Damaged files get a
    ⚠ badge in listings — re-upload only those.
- **Settings pages** for Wi-Fi, SMB shares, eQSL, DX cluster, visualizers
  and more; a **log page** (`/log`, raw `/api/log`, `?prev=1` for the previous run) shows the SD serial/IDF log including the crash report and end of the last run; `/screenshot` returns the current 1024×600 screen as a BMP image for checking screens remotely.
- **Update page** (`/update`) for firmware updates (see §16).
- **Radio, books and reading** (links under *Tools* in the side menu):
  - **`/radio`:** the same lists as the Radio/SWL screen (Channels from the
    SD card, Shortwave, Popular, News, … and name search). Each station
    plays **on the board** speaker or **here** in your browser. Pause/play,
    Stop and the volume control work the board speaker. *Update channels*
    downloads the latest channels list to the SD card.
  - **`/books`:** search LibriVox and Project Gutenberg, download to the
    SD card, play audiobooks on the board (they resume), and *Read*
    Gutenberg texts.
  - **`/read`:** reads Gutenberg books in the browser, page by page. The
    page is shared with the board's reader. *Read aloud* has two modes:
    - **On the board speaker:** the same voice as the touch screen, with a
      choice of US, British, Australian or Indian English. The spoken line
      is highlighted and pages turn by themselves.
    - **In this browser:** your device's own voices, with a speed control.

    Stop reading remembers the sentence; *Read aloud* continues from it.
    *Restart* (tap twice) goes back to the start of the book.
  - **`/speaker`** (speaker on/off, volume) and **`/websdr`** (KiwiSDR
    relay setup).

Large libraries: give uploads time, and prefer folder upload over thousands
of single files. If the web page seems stuck, wait — the device reaps idle
streams and recovers; a reboot also restores it.

## 6. SD card layout

The Shelf creates what it needs. The important folders:

| Folder | Contents |
|---|---|
| `/Music` | MP3/WAV/FLAC music (Artist/Album subfolders fine) |
| `/MIDI` | `.mid` files for the built-in synth |
| `/Opus` | Opus music (plays on device and web) |
| `/Pictures` | Photos (JPEG/PNG; scaled to 1024×600 on web upload) |
| `/Videos` | Converted MJPEG + WAV pairs |
| `/eQSL` | eQSL cards only (kept separate from Pictures) |
| `/Books` | Downloaded books |
| `/Radio/channels.json` | Internet-radio channel list (downloaded/updated from GitHub; hundreds of channels) |
| `/Maps/` | Map tiles for APRS/Satellites (`osm_*`), downloaded to SD |
| `/Radar/` | Weather-radar basemap tiles |
| `/Logs` | Serial log copies, one file per start, kept ~7 days |
| visualizer presets | `.viz` preset files downloaded from GitHub to SD |

Design rule: **big content lives on SD, downloaded from GitHub — not in
firmware** (visualizer presets, map tiles, radio channels). This keeps the
firmware small and lets content update without reflashing.

## 7. The Shelf — home screen

![The Shelf home screen — clock/calendar card, Apps rail and music bar](docs/images/home-clock.png)

*Home screen: rotating card, Apps rail on the right, music bar along the bottom.*

- A **card carousel** rotates through pages: clock/calendar, weather,
  temperature (outside temp big, CPU die temp small and labelled
  approximate), **Ham Clock** (UTC + band-condition tiles; tap for full
  screen), **Color of the Day** (the card is themed in that day's color with
  readable contrast text), history/joke/comic and more.
- **Next page / Hold page** buttons control rotation; tapping most cards
  holds/nexts, tapping the Ham Clock card opens Ham Clock.
- Right side: **Apps** launcher (Media / Ham Tools / Daily / Games /
  Settings submenus), Web address, Screen off, Visualizer, Photo Slide.
- Bottom: the **music bar** — Songs, Prev, Play/Pause, Next, Stop, Vol −/+,
  Shuffle, plus a level meter and **SPK ON/OFF** indicator. If there's no
  sound, check SPK first — tap it to unmute.
- **Clap commands** (microphone): 1 clap = next track, 2 claps =
  play/pause. No speech recognition.

## 8. Music, radio and audio

![Internet Radio with analog signal meter](docs/images/radio.png)

*Internet Radio channel list with the analog signal meter.*

### Songs
Lists Music + MIDI + Opus recursively; browse All / Artists / Albums /
Search with an A–Z rail. Speaker plays MP3, WAV, MIDI (synth) and Opus.
Play All/Shuffle skip anything unplayable and say why. If a track errors,
the bar shows the reason (e.g. can't open, damaged) instead of hanging;
repeated failures stop rather than skip forever.

### Internet Radio
Apps → **Radio** → **Radio** (internet stations), **SWL** (shortwave
stations), **SDR** (KiwiSDR + digi decoder), or **Local Stations**
(FM reference list).
Over 1,250 curated channels in `/Radio/channels.json`: Indiana FM/AM
streams first, then news/talk, public radio/NPR, ham radio, shortwave,
weather, sports and music by genre (classical, jazz, rock, country,
oldies, 70s/80s/90s, dance, ambient, folk, bluegrass, Christian, Latin,
world and more), plus every SomaFM channel and BBC. The list is built
from the public Radio Browser directory and SomaFM
(`tools/make_radio_channels.py`). **Update Channels** downloads the
current list from GitHub to the SD card (small hand-edited lists are also
probe-pruned for dead stations). The **Category** button cycles live
Radio Browser categories (Indiana, Ham Radio, Shortwave, Weather, genres,
SomaFM, BBC, …) with up to 300 stations each, and **Search** finds
stations by name in the full 50,000+ station directory. Streams auto-retry with backoff and rotate mirrors
(e.g. SomaFM ice1/ice2/ice3, with plain-http fallback); a stuck stream
recovers by itself. The Radio screen has an old-style **analog signal
meter** (styles in Settings → Display).

### Local Stations (FM reference)
Apps → **Radio** → **Local Stations** lists over-the-air FM stations for
the Clarksville, IN / Louisville, KY area — frequency, callsign, format
and city of license (28 stations, e.g. WTFX 93.1 Clarksville, WFPL 89.3
NPR, WSFR 107.7 Corydon). Reference only: the Shelf has no FM tuner
hardware, so tapping a station does not play it. The list lives in
`/Radio/local-fm.json` on the SD card (edit it for another area);
**Update list** downloads the current version from GitHub
(`radio/local-fm.json` in the repo). A built-in copy shows until then.

### SWL / KiwiSDR
Direct KiwiSDR client on the device: pick a receiver, tune frequency/mode
(AM/SSB/CW), band button cycles 160–10 m. Audio comes through the speaker.
(WebSDR.org is browser-only and not included.)

### Windows / SMB shares
Browse and play music from a Windows/Samba share, **read-only**. Enter
server/share/credentials in the web interface; credentials are stored in
NVS on the device only. Host-tested against Samba; see Known limits.

### Spotify
**Not included** in this version. (A Spotify Connect receiver would need a
Premium account and is being considered; nothing to configure today.)

## 9. Photos, video and eQSL

- **Photo Slide / Photo Frame:** photos only, from `/Pictures` (JPEG/PNG).
  Videos and eQSL cards never appear here.
- **Videos:** converted MJPEG files from `/Videos` only.
- **eQSL:** enter your eQSL.cc callsign/password (and optional QTH nickname)
  in Settings; download your inbox cards to `/eQSL`, browse them, and run
  **eQSL Frame** (cards only). Bad/incomplete cards are validated and can be
  re-downloaded. Large inboxes are fetched in per-year windows. Passwords
  stay in NVS on the device.
- Corner **Close** buttons accept taps anywhere in the corner area.

## 10. Books and read-aloud

- **LibriVox** audiobooks and **Project Gutenberg** ebooks: search and
  download on-device (Gutenberg via its OPDS catalogue).
- **Read aloud** (Gutenberg texts in the reader). Online text-to-speech reads
  the page through the speaker; no PC relay is needed.
  - The line being spoken is highlighted, and pages turn by themselves.
  - **Stop reading** remembers the sentence; **Continue** carries on from it.
  - **Restart** (tap twice: *Sure?*) reads from the beginning.
  - Each book keeps its own place, also across restarts.
  - **Settings → Audio → Read aloud voice:** US, British, Australian or
    Indian English. The online voice has no speed setting; the web page's
    browser mode does (see §5, `/read`).
- **On the web:** `/books` and `/read` (§5) do the same from a phone or PC.

## 11. Weather, news and daily cards

![Temperature card](docs/images/temperature.png)

*Temperature card: outside temperature from the weather service, CPU die temperature small and labelled approximate.*

- **Weather:** outside temperature and forecast from Open-Meteo (set your
  **Weather ZIP** in Settings), animated radar (tiles cached in `/Radar/`),
  NOAA weather-radio stream, and NWS severe-weather alerts with an alarm
  (can be ignored in Settings).
- **Temperature card:** outside temp (from weather) big; CPU die temp small
  — the ESP32-P4 die sensor is for thermal protection, not room temperature,
  so treat it as approximate. A calibration offset is in Settings → Display.
- **AP news** headlines with category excludes; **Today in History**,
  **Today Is**, joke and comic screens under Daily.
- Fetch failures show an error code on the card and retry automatically;
  Ham Clock keeps the last good data if a refresh fails.

## 12. Ham Tools

Apps → **Ham Tools**:

![Ham Clock home-screen card](docs/images/ham-clock-card.png)

*Ham Clock also appears as a home-screen card — tap it for the full propagation screen.*

- **Ham Clock / Propagation:** UTC clock, solar indices and a graphical
  green/yellow/red band-conditions table (NOAA SWPC). Also a home-screen
  card; tap it for full screen.
- **DX Spots:** live spot table, auto-updating, configurable telnet cluster
  (set host/port/callsign in Settings), DX Summit fallback.
- **POTA / SOTA:** structured spot tables.
- **APRS:** nearby stations (map + list) using SD map tiles in `/Maps/`.
- **Satellites:** ISS and other passes, map + list.
- **ADIF Logbook:** view QSOs from an ADIF file on SD.
- **Morse Trainer:** RigDeck-style CW practice (callsign copy and more);
  audio stops when you close it. Check SPK is on if silent.
- **Digi decoder:** with KiwiSDR audio — CW, RTTY, PSK31, plus FT8/FT4
  with spectrum/waterfall and LDPC decode. CW pitch/passband are handled
  automatically. See Known limits for FT8 status.

## 13. Games

![Games menu](docs/images/games.png)

*Games menu — 32 games over two pages; most support hold-and-drag steering.*

Apps → **Games**: 32 games over two pages, each with drawn icons, score and
best-score saved. Snake, Breakout, 2048, Minesweeper, Memory Pairs,
Callsign Copy (Morse), Maze Muncher, Asteroids, Deep Delve (dungeon crawler
by AC9HP: gold splash screen with Greensleeves, New Game/Continue/Scores/
Quit, Hobbit/Ranger/Balrog difficulty, fog of war, torches/lanterns,
stats/XP/levels, inventory with potions, equip popup for found weapons/armor/necklaces/rings (compare vs worn, Equip/Keep in bag/Leave it; doors sit in room walls between rooms and corridors), magic
(Heal/Fireball/Lightning with MP), named monsters with HP bars and a
combat log so you can see every hit, three save slots and a scoreboard
on the SD card in `/Games/delve/` — both off if there's no card; death
shows an end screen with Try Again/Quit),
Invaders, Pong, Simon Says, Falling Blocks, Frog Hop (with an "AI plays"
mode), Missile Cmd, Blackjack, Lunar Lander, Lights Out, Connect Four,
Whack-a-Pig, Centipede, Star Defender, Sokoban, Reversi, Tic-Tac-Toe,
Dice Yahtzee, Hangman, Flappy, Bomber, Doodle Hop, Pig Hop (flying pig:
road, a safe REST break, then the river to the sty pens; 2 flights per
level skip ahead 3 rows, but hawks swoop at a flying pig — steer clear),
Truck Haul (armed top-down semi, Spy-Hunter style: hold a finger to
steer, Gear +/− shifts 1–5 up to 115 mph, FIRE twin guns, MSL homing
missiles; black bandit cars chase you from behind — OIL slicks spin
them out, SMOKE screens blind them so they drop back, and gears 4–5
outrun them; near misses +25, kills +150/+250, ammo reloads as your
score climbs, three crashes end the haul; its own original spy-haul
riff downloads to SD and plays. SAVE HAUL keeps your score, lives,
gear and ammo — CONTINUE on the splash screen resumes it, NEW HAUL
starts over; closing the game mid-haul saves automatically).

Every game opens on a **splash screen** (title, artwork, how to play,
best score, Play / Scores / Close), ends on a **game-over screen**
(score, NEW BEST when you beat it, Play Again / Scores / Menu), and
keeps a **top-5 scoreboard on the SD card** in `/Games/scores/`
(best score also kept on-device with no card). Deep Delve has its own
richer splash/scores/end screens.

Controls: tap pads, and **hold-and-drag / swipe steering** in games where it
makes sense (Maze Muncher, Snake, Asteroids, Deep Delve, etc.). Games act on
finger-down for responsiveness. Audio games show an **Unmute** button if the
speaker is off.

**Game music & sound effects:** opening a game starts classical MIDI tunes
(Ode to Joy, Für Elise, Canon in D, Moonlight Sonata, Gymnopédie, Turkish
March, Greensleeves, Minuet in G, Eine kleine Nachtmusik, Vivaldi's Spring)
looping through the speaker at the speaker volume, with arcade sound
effects (coin on scoring, zap when firing, win/lose jingles) mixed over
the top. The tunes live on the SD card in `/Games/music/` — they download
from GitHub automatically the first time (like visualizer presets), so
they cost no firmware space; you can also drop your own `.mid` files in
that folder. No card / no download: sound effects fall back to built-in
beeps. The **Music: ON/OFF** button in each game toggles it (saved);
Callsign Copy and Simon Says stay music-free so their tones are clear.
Music stops when you close the game.

## 14. Visualizers

![Roller Coaster visualizer](docs/images/roller-coaster.png)

*Roller Coaster visualizer with SomaFM playing; the fps counter is top-left.*

Music-synced and voice visualizers, including Aurora Ribbons, Spectrum Wave,
Particle Flow, Radial Spectrum, Time Vortex, Roller Coaster, AC9HP Cube,
Lava Flow, Kaleidoscope, Matrix, and voice modes (Scope / Spectrum / Pulse /
Particles / Wave) driven by the microphone.

- **Controls overlay** (Controls button): Sensitivity / Speed / Smoothing
  sliders and a palette knob, RigDeck-style; settings persist.
- **Settings → Display** picks visualizer palette, radio-meter style, and
  which controls show, with a live preview.
- Presets (`.viz`) live on SD and download from GitHub — new presets don't
  need a firmware update.
- An fps counter is shown; heavy modes run slower than light ones (see
  Known limits). Audio apps can auto-start the visualizer (never in the
  digi decoder).

## 15. Settings, themes and resets

![Settings — System](docs/images/settings-system.png)

*Settings → System: Reboot, Reset settings, Master Reset, and update check/install.*

Settings is categorized (Wi-Fi, Display, Audio, Ham, System, …):

- **Themes:** several colour themes; visualizer/meter styles under Display.
- **Weather ZIP, eQSL, SMB, DX cluster, Kiwi callsign:** entered on device
  or web; stored in NVS only.
- **Reboot:** restart only; settings and files kept.
- **Reset settings:** erases Wi-Fi, themes, passwords and callsigns, then
  restarts. **SD files are kept.**
- **Master Reset:** erases settings **AND all SD files**, behind three
  warnings. There is no undo. Back up the card first if in doubt.

## 16. Updating (OTA)

The Shelf updates itself from this repository:

- **On device:** Settings → System → **Check for update**, then
  **Install update** (tap again to confirm; same-version reinstall also
  works). It downloads, verifies exact sizes, installs and restarts.
- **Web:** the `/update` page on the device's web interface.
- Update feed: `https://wrmichael.github.io/Tidy-Pro-Plus/shelf/ota/shelf-p4-dual.json`

Notes:

- Builds **≤ 3.6.30** point at the old upstream feed — flash 3.6.31 or newer
  once via web flasher/zip, after which OTA pulls from here.
- If OTA won't start or fails, the **zip + `.\flash.bat`** route always
  works and keeps your SD card and settings.
- After updating, confirm the version on the boot/home screen before
  assuming it took.

## 17. Troubleshooting

**No sound**
Check **SPK ON** on the music bar (tap to unmute) and volume. This is the
#1 cause. Audio games have an Unmute button when muted.

**Reboot loop / stuck rebooting**
1. At the boot menu, tap **Safe Mode (no settings)**. It ignores saved
   settings/credentials (erases nothing), starts its own hotspot, and lets
   you reach the web interface to fix Wi-Fi/settings or update.
2. A boot-loop guard also drops into safe mode automatically after repeated
   rapid reboots; it clears after ~60 s of healthy running.
3. If it still loops, USB-flash the latest zip (`.\flash.bat 3`, BOOT+RST if
   needed). Erasing NVS is a last resort — it loses settings, credentials
   and touch calibration.

**Getting a serial log**
Logs are copied to `/Logs` on the SD card automatically. For live logs,
plug in the UART USB-C port and run (Windows example, COM3):

```powershell
python -m esp_idf_monitor -p COM3 -b 115200
```

(`pip install pyserial esp-idf-monitor` if needed. `idf.py monitor` needs a
project folder — use `esp_idf_monitor` directly.) Tap RST, let it boot and
fail once, copy the output. `Ctrl+]` exits. The native USB port resets on
reboot; the UART port stays alive — use UART.

**Stream stuck / "stream didn't answer"**
Streams now retry mirrors automatically. If one station never plays, try
another (dead stations are pruned by Update Channels), and check Wi-Fi
signal. HTTPS streams can be slow to open on a busy network.

**Weather / Ham Clock "couldn't get…"**
Check Wi-Fi and Weather ZIP. The card shows an error code; it retries in
about a minute and Ham Clock keeps last-good data. Fetching competes with
streaming radio for memory — pausing radio can help a first fetch succeed.

**Web interface not responding**
Wait a minute (idle streams are reaped), try the IP address directly, or
reboot the device. Your files/settings are not affected.

**Photos not showing**
AVIF/WebP/HEIC photos can't display — use web Pictures **Convert/Shrink**
to make JPEGs. Very large photos display slowly; web upload scales to
1024×600 automatically.

**Songs missing / ⚠ damaged**
Songs scans `/Music`, `/MIDI`, `/Opus` recursively. ⚠ means a bad audio
header — re-upload just those files (folder upload skips good ones and
verifies CRC).

**Touch feels off**
Re-run touch calibration from Settings; make sure nothing is pressing the
screen edges at boot.

## 18. Known limits

Honest status as of 3.6.93 / Shelf 1.22.67:

- **SMB shares** are host-tested against Samba; **real Windows shares are
  not yet confirmed** on hardware. Read-only only.
- **FT8/FT4 decode** is host-verified with synthetic signals; **on-air
  hardware decode is not yet confirmed**.
- **Visualizer frame rates** vary by mode; the heaviest (Aurora, Spectrum
  Wave, Lava) are well under 30 fps. Light modes are smoothest.
- **OTA** occasionally fails to start on some builds; zip flashing is the
  reliable fallback.
- **Spotify** is not included (see §8).
- No Bluetooth, no LoRa/GPS on this board; deep sleep wakes with RST.
- The firmware partition is ~94% full; big new features may need content
  moved to SD or other trade-offs.

## 19. Credits

- **Charles KD8WKY** — Tidy Pro Plus, TidyOS Pro and The Shelf
  ([hardwaremack-prog/Tidy-Pro-Plus](https://github.com/hardwaremack-prog/Tidy-Pro-Plus)).
  This fork exists with his permission; please credit him first.
- **AC9HP (Wayne)** — P4 Shelf enhancements in this fork: radio/SWL/KiwiSDR,
  SMB, media shelves and upload pipeline, eQSL, books/TTS, weather and daily
  cards, Ham Tools, Morse Trainer, digi decoder, 32 games, visualizers and
  controls, Color of the Day, Ham Clock card, safe mode and recovery work.
- Upstream libraries and data sources are credited in the source tree
  (Open-Meteo, NOAA SWPC, Radio Browser, RainViewer, LibriVox, Project
  Gutenberg, eQSL.cc, SomaFM and the stations themselves).

*Manual for TidyOS Pro 3.6.93 / The Shelf 1.22.67 on the Waveshare
ESP32-P4-WIFI6-Touch-LCD-7B. If the device disagrees with this manual,
believe the device and file an issue.*
