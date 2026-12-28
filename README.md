<div align="center">
    <img src="./omnilaunch.png" alt="OmniLaunch" width="380" />
    <p>The definitive multi-layout, highly customizable custom HOME menu replacement for Nintendo Switch.</p>
    <p><i>Unifying the runtime architecture and rich services of SwitchU, the signature 3D carousel and presentation engines of sLaunch, and the Cards HOME style of HomeNX.</i></p>
</div>

<p align="center">
  <a rel="LICENSE" href="https://github.com/ncarvalho99/omnilaunch/blob/master/LICENSE">
    <img src="https://img.shields.io/static/v1?label=license&message=GPLV3&labelColor=111111&color=0057da&style=for-the-badge" alt="License">
  </a>
  <a rel="VERSION" href="https://github.com/ncarvalho99/omnilaunch/releases/latest">
    <img src="https://img.shields.io/github/v/release/ncarvalho99/omnilaunch?labelColor=111111&color=06f&style=for-the-badge" alt="Version">
  </a>
  <a rel="BUILD" href="https://github.com/ncarvalho99/omnilaunch/actions">
      <img src="https://img.shields.io/github/actions/workflow/status/ncarvalho99/omnilaunch/switch.yml?branch=master&labelColor=111111&color=06f&style=for-the-badge" alt="Build">
  </a>
</p>

---

## Table of Contents

- [Overview](#overview)
- [Key Features](#key-features)
  - [Two HOME Styles: Classic and Cards](#two-home-styles-classic-and-cards)
  - [Cards HOME Style](#cards-home-style)
  - [Redesigned Game Details, Dossier & Artwork Gallery](#redesigned-game-details-dossier--artwork-gallery)
  - [Game Ports & Original Platform Picker](#game-ports--original-platform-picker)
  - [Rebuilt Theme Shop, Icon Store & Music Experience](#rebuilt-theme-shop-icon-store--music-experience)
  - [Homebrew from HOME](#homebrew-from-home)
  - [Discord, News & Network](#discord-news--network)
  - [9 Selectable Launcher View Modes](#9-selectable-launcher-view-modes)
  - [Hardware NVDEC Video Wallpapers](#hardware-nvdec-video-wallpapers)
  - [Integrated USB MTP File Transfer](#integrated-usb-mtp-file-transfer)
  - [Full SteamGridDB Artwork Integration](#full-steamgriddb-artwork-integration)
  - [WaraWara Plaza & Miiverse Experience](#warawara-plaza--miiverse-experience)
  - [Audio & Multimedia Center](#audio--multimedia-center)
  - [Folders, Custom Widgets & Live Tiles](#folders-custom-widgets--live-tiles)
  - [Built-In System Settings & On-Screen Keyboard](#built-in-system-settings--on-screen-keyboard)
  - [Activity Log & Playtime Tracker](#activity-log--playtime-tracker)
  - [Cheats & Mods Manager](#cheats--mods-manager)
  - [Auto-Update & Self-Uninstall Engine](#auto-update--self-uninstall-engine)
  - [Classic Additions](#classic-additions)
  - [System Stability, Memory & GPU Resilience](#system-stability-memory--gpu-resilience)
  - [Accessibility & Multi-Language Support](#accessibility--multi-language-support)
- [Screenshots](#screenshots)
  - [OmniLaunch 1.4.0 Features](#omnilaunch-140-features)
  - [Classic and Cards Interface Gallery](#classic-and-cards-interface-gallery)
- [Installation & Upgrades](#installation--upgrades)
  - [Recommended: In-App Automatic Updater](#recommended-in-app-automatic-updater)
  - [Fresh Installation](#fresh-installation)
  - [Manual SD Card Upgrade & Rollback](#manual-sd-card-upgrade--rollback)
  - [Audio Notice for Fresh Installations](#audio-notice-for-fresh-installations)
- [Installing Themes Manually](#installing-themes-manually)
  - [Option A: a theme package (a folder with theme.json)](#option-a-a-theme-package-a-folder-with-themejson)
  - [Option B: a single video file](#option-b-a-single-video-file)
  - [Applying the theme](#applying-the-theme)
  - [Removing a theme & Safe Mode Recovery](#removing-a-theme--safe-mode-recovery)
  - [Before you copy a video](#before-you-copy-a-video)
- [Building from Source](#building-from-source)
  - [Prerequisites](#prerequisites)
  - [Community Build (Without Official Keys)](#community-build-without-official-keys)
  - [Production Sysmodule Build](#production-sysmodule-build)
  - [Reproducible Build with Docker](#reproducible-build-with-docker)
- [Support & Bug Reporting](#support--bug-reporting)
- [Credits & Acknowledgements](#credits--acknowledgements)
- [License & Third-Party Notices](#license--third-party-notices)

---

## Overview

**OmniLaunch** is a complete, feature-rich replacement for the stock Nintendo Switch `qlaunch` HOME Menu. It merges the rock-solid daemon lifecycle, application handoff authority, folder hierarchy, widgets, and offline/online services of the **SwitchU** ecosystem with the presentation prowess, hardware-accelerated 3D carousel views, and aesthetic minimalism of **sLaunch**, and adds a second HOME style, **Cards**, based on the CardsNX view of **HomeNX**.

Games and applets launch through a persistent, low-overhead daemon (`0100000000001000`), meaning HOME returns to it seamlessly, suspended titles can be resumed instantly, and sleep, shutdown, and reboot are natively managed. The interactive launcher menu runs as an independent application/applet process (`010000000000100d`).

---

## Key Features

### Two HOME Styles: Classic and Cards
- **Classic** is the Wii U-style HOME with the view modes below; **Cards** is a horizontal card row inspired by CardsNX. Classic stays the default.
- Hold **Minus (−)** for about half a second to switch between them live, in either direction, without restarting. Music, settings, users and the suspended game are shared, so nothing restarts on the switch.

### Cards HOME Style
- Card row with **Games**, **Homebrew**, **Nintendo** and **Media** pages (ZL/ZR), page dots, Move mode, sorting, per-page order and visibility.
- Card options per software type (rename, move page, delete with confirmation, art choices), achievements, and a welcome tour.
- Art sources: GameTDB box art, SteamGridDB pickers for cover, hero and logo, and batch download.
- Sheets for the music player (vinyl, playlist, 16-band spectrum), News, notifications, users, quick settings, a four-tile power menu with restart to Hekate, and a ten-section Settings sheet.
- Glass styles, accent colours, haze and background motion, lock screen with optional password.
- Settings also cover background picture and shuffle, TV resolution, vibration, input test, date and time zone, and Bluetooth audio devices; the panel button cycles None, News or a pinned app.
- **Touch Navigation Overhaul:** Touch handling distinguishes intentional gestures from accidental launches, cancels dragged or stale touches safely, and supports controller confirmation during active touch.

### Redesigned Game Details, Dossier & Artwork Gallery
- **Cinematic Hero Layout:** A full-screen dossier page brings the title hero banner, metadata card, screenshots, launch count, and playtime records together.
- **Dedicated Child Screens:** Direct sub-screens for **Gallery**, **Artwork**, **Mods**, **Cheats**, and **Platform Picker**, with dedicated navigation and controller hints.
- **Interactive Artwork Gallery:** Browse and apply official covers, backgrounds, and hero banners. Candidate previews decode asynchronously in the background. Manually selected artwork is preserved and never overwritten by automatic scrapes.
- **Transactional Metadata:** Game metadata and artwork are written to disk using transactional staging, ensuring interrupted updates never leave corrupted or incomplete cache files.

### Game Ports & Original Platform Picker
- **Original Platform Selection:** Mark and manage game ports with an interactive picker covering **14 platforms**: Arcade, Dreamcast, GameCube, Nintendo 64, Nintendo DS, NES, PlayStation, PlayStation 2, PlayStation 3, PSP, PS Vita, SNES, Xbox, and Xbox 360.
- **Dedicated Port Badges & Metadata:** Displays authentic original platform badges across launcher views. Matching algorithms use canonical title identification, stripping regional tags, bracketed suffixes, and trademarks for accurate metadata matching.
- **Port Management:** Cleanly remove port files from the SD card when uninstalling, and recover suspended homebrew titles safely.

### Rebuilt Theme Shop, Icon Store & Music Experience
- **Refreshed Theme Shop:** Redesigned interface, intuitive tab navigation, sorting, brand artwork, and bounded offline-first banner caching (`banners.json`).
- **Icon Pack Store:** Browse and download custom icon packs directly within the Theme Shop. Built-in icon previews load locally from packaged assets without network latency, and installed packs display update notifications.
- **Revamped Music Tab:** Distinct collections (Playlist, Themes, and Downloaded Tracks) with unified audio player controls. Music searches are faster, missing queue items are automatically pruned, and downloaded music stays out of the automatic HOME navigation queue.

### Homebrew from HOME
- `.nro` apps open in full application mode through the OmniLaunch Loader, from both Cards and Classic. Your own `hbmenu.nro` is kept aside while a homebrew runs and is put back afterwards (and on uninstall).
- Homebrew updater: lists updates from the Homebrew App Store and GitHub releases and installs them with validation and recovery.
- **BrowseNX** web browser: a Browser button beside the music button in Classic and a Media card in Cards download it on first use (with progress and Cancel) and then open or resume it.

### Discord, News & Network
- **Discord** client: sign in with a QR code or token, servers, channels, direct messages, calls, link previews, attachments and notifications; available from the Classic sidebar and the Cards top bar.
- **In-game Discord messages (experimental, off by default)**: while a game runs, a small system module shows new direct messages as Ultrahand notifications, checked every 2 to 4 minutes. Requires Ultrahand with notifications on; uses your account token.
- **News** from the console's own news service, with read tracking.
- Network layer with HTTPS (bundled root certificates as a fallback), WebSocket, a connection and speed test, and **Nextendo** player counts.

### 9 Selectable Launcher View Modes
Cycle between the Classic layout modes with a short press of the view button (R or Minus) or via the Settings / Theme Shop menu. **ThemeShop → OmniLaunch** sets the icon size (80–130 %) for grid, line and Flow, the size of the side buttons, and the sidebar order:
1. **Grid Mode:** Traditional Wii U-style layout with configurable columns (3–8) and rows (2–5), page transitions, drag-and-drop reordering, and expandable tiles.
2. **Dynamic Line:** Fast horizontal carousel with a single focused hero tile and proximity-scaled neighbors.
3. **Flow (3D Coverflow):** Authentic 3D coverflow carousel with watertight case geometry, physical Nintendo Switch game-case red spine, dynamic perspective tilt, real-time ground reflection, proximity lighting, and 2:3 vertical cover art.
4. **Shelf:** 3D perspective shelf view featuring vertical spine and front case art.
5. **Deck:** Clean angled card deck with physical depth cues.
6. **Cover:** Focused large-format single cover presentation.
7. **XMB:** PlayStation-inspired Cross-Media Bar featuring vertical categorical navigation (Users, Settings, Games, Media, Homebrew).
8. **Metro (Live Tiles):** Windows Phone / Xbox-inspired Live Tiles grid with customizable 1×1, 2×1 (wide), and 2×2 (expanded) live animated tiles, SteamGridDB hero banners, high-resolution vector glyphs, and a dedicated top-bar control cluster.
9. **List (Niagara):** High-speed vertical carousel with dynamic cursor easing, proximity pill highlighting, and a dedicated hero detail card displaying synopsis, play records, publisher, and size badges.

### Hardware NVDEC Video Wallpapers
- Plays video directly as an animated theme wallpaper using the Tegra X1 **NVDEC hardware video accelerator** (`nvtegra` via FFmpeg).
- Decodes on a dedicated Horizon OS worker thread, so the UI stays responsive.
- **Decoder Resilience:** Automatically handles transient decoder errors by reusing video frame buffers to reduce memory churn. If video decoding fails repeatedly, the system safely leaves the still image in place instead of crashing.
- Includes a safety guard that refuses unsupported clips before they reach the GPU (see the requirements below).

#### Video wallpaper requirements

| Requirement | Limit |
| --- | --- |
| Video codec | **H.264 (AVC) only** |
| Container | **`.mp4`** (recommended). `.mkv`, `.mov` and `.webm` files are only accepted when the stream inside is H.264 |
| Resolution | **1920x1080 or smaller** (the picture is scaled to 1280x720) |
| Frame rate | **60 fps or lower** (a stream with an unknown frame rate is refused) |

**Videos outside these limits are not accepted.** OmniLaunch refuses them and the video is not shown; the refusal is written to the menu log (`[video] rejected ...`). Do not try to get around the guard: VP9, AV1 and HEVC streams, 4K clips and anything above 60 fps are not supported by the console's video path and can crash the menu. If the menu fails repeatedly during start-up, the boot guard is designed to retry with the built-in theme, without deleting your files (see the manual-install guide below).

Large files are slow to read from the SD card. A 1280x720, 30 fps H.264 clip of 10-60 seconds is the safest choice.

To convert a clip with [FFmpeg](https://ffmpeg.org/):

```bash
ffmpeg -i input.mkv -an -c:v libx264 -preset slow -crf 22 -pix_fmt yuv420p -vf "scale=1280:720" -r 30 -movflags +faststart video.mp4
```

### Integrated USB MTP File Transfer
- Built-in background USB MTP responder (adapted from Atmosphère's `haze` and sLaunch).
- Plug the console directly into Windows, macOS, or Linux (KDE Dolphin / GNOME Files) to drag and drop files directly onto the microSD card without rebooting into payload mode or removing the card.
- On KDE, open the console from Dolphin's sidebar (**Devices**). The Plasma "Disks & Devices" popup's **Open in File Manager** button can show `Malformed URL mtp:udi=...`; that is a known KDE `kio-extras` bug that also affects phones and is not specific to OmniLaunch.

### Full SteamGridDB Artwork Integration
- Automatic and manual SteamGridDB artwork search for all installed titles and homebrew applications.
- **Language Preference:** Supports custom search language preferences, querying localized titles and artwork descriptions with automatic fallback in both Classic and Cards.
- In-menu artwork picker with live candidate preview: apply high-res 600×900 vertical covers, 920×430 wide grid banners, 460×215 hero banners, and transparent PNG logos.
- Pre-decoded raw cache (`.1280x720.rgba-cache`) accelerates manual background loading to under 10ms.

### WaraWara Plaza & Miiverse Experience
- Full-screen interactive WaraWara Plaza with console user accounts and bundled guest Mii avatars.
- Dialogue engine with game tips, community news, and classic Miiverse-style speech bubbles.
- Procedural **Animalese voice synthesizer** powered by eSpeak NG for interactive dialogue blips.

### Audio & Multimedia Center
- Dedicated Multimedia Center for local MP3, OGG, and WAV soundtrack playback.
- Background BGM playback during menu navigation with shuffle and volume controls.
- Integrated YouTube-DL audio streaming bridge client (`ytdl.nclabs.dev`).
- *Note:* Proprietary Wii U audio recordings are excluded by default in this release; fresh installations start silently until custom tracks are placed in `sdmc:/config/OmniLaunch/music` or an audio theme is installed. Tutorial voice synthesis remains operational.

### Folders, Custom Widgets & Live Tiles
- Full folder hierarchy support: group games into folders with customizable color tint, live 9-item mini-previews, and smooth opening animations.
- Interactive widgets: Live Digital Clock, Console & Controller Battery rings (Joy-Con L/R/Pro), Recently Played game hero card, Recent Playtime, Random Screenshot, and Image Pin widgets (supporting static pictures and animated GIFs).

### Built-In System Settings & On-Screen Keyboard
- **System Settings:** Firmware info, Atmosphère version, EmuNAND status, timezone, clock sync, and language selector.
- **Hardware Controls:** Bluetooth pairing and connection manager, display brightness, audio output, sleep timers, and storage manager with improved Nexus Manager USB storage workflows.
- **Controller Test:** Live visual diagnostics for Joy-Cons, Pro Controllers, stick deadzones, buttons, and touch screen calibration.
- **Custom Virtual Keyboard:** Full on-screen keyboard with accented letters, symbols, word prediction, and **fluid selection cursor animation** with smooth easing between keys.

### Activity Log & Playtime Tracker
- Accurate per-title playtime tracker logging total hours, minutes, launch counts, and first/last played timestamps.
- Daily, monthly, and yearly activity bar charts.

### Cheats & Mods Manager
- Built-in game cheats toggle reading Atmosphere cheat databases directly from the SD card.
- RomFS LayeredFS mod toggles per game, with improved mod entry classification (unidentified ExeFS entries labelled accurately) and secure search text handling.

### Auto-Update & Self-Uninstall Engine
- Self-updater fetching stable releases and assets from GitHub API (`ncarvalho99/omnilaunch`).
- The in-menu updater checks the published ZIP's size and SHA-256 digest before staging it; an update without a published digest is refused. The daemon applies staged files at boot using an append-only transaction journal and backup tree (`switchu::install_txn`), rolling back automatically if an extraction fails or is interrupted by power loss.
- **Start-up Crash Guard:** If a newly installed version crash-loops at boot, the start-up crash guard automatically restores the previous working installation and restarts.
- **Clean Self-Uninstall:** Permanently purges OmniLaunch files from `atmosphere/contents/`, `switch/`, and `config/`, rebooting cleanly into the original stock Nintendo HOME Menu.

### Classic Additions
- Notification bell, users picker and Social screen in the top bar; SteamGridDB switches per view.
- **Minimal neutral** 3D icon pack, including a battery with live charge level and charging bolt and a new notification bell.
- **ThemeShop → OmniLaunch** holds settings shared with Cards: Ask who's playing, repeat song, USB file transfer, lock screen (with optional password), music on the lock screen, lock now, **1080p on the TV** (docked, optional) and in-game Discord messages.
- **Homebrew** and **System** launcher widgets: list, open, update and delete `.nro` apps, and launch console applets.

### System Stability, Memory & GPU Resilience
- **GPU Readback Lifetime Bounds:** Stricter synchronization boundaries to ensure memory and texture readbacks cannot be freed or accessed while the GPU is still active.
- **Deferred Startup Routines:** Heavy configuration backups and non-critical storage writes are deferred off the critical start-up path, significantly speeding up boot time and return to HOME.
- **Game Launch Reliability:** Failed or delayed HOME screen thumbnail captures no longer block or abort the game launch sequence.
- **Safe Mode Style Switching:** Safe mode state is reliably preserved when toggling between Classic and Cards styles.

### Accessibility & Multi-Language Support
- Full text-to-speech voice guidance via eSpeak NG with adjustable speed.
- Native localization in 8 languages: English, Portuguese (Brasil), Spanish, French, German, Italian, Dutch, and Russian.

---

## Screenshots

### OmniLaunch 1.4.0 Features

<div align="center">
  <img src="./screenshots/1.4.0/game-cover-gallery.jpg" width="48%" alt="Game cover selection in the artwork gallery" />
  <img src="./screenshots/1.4.0/game-mod-manager.jpg" width="48%" alt="Game mod manager with controls" />
</div>
<div align="center">
  <img src="./screenshots/1.4.0/original-platform-picker.jpg" width="48%" alt="Original platform picker covering 14 platforms" />
  <img src="./screenshots/1.4.0/icon-pack-store.jpg" width="48%" alt="Theme Shop icon pack store" />
</div>
<div align="center">
  <img src="./screenshots/1.4.0/home-and-audio-options.jpg" width="48%" alt="HOME and audio options" />
  <img src="./screenshots/1.4.0/window-appearance-options.jpg" width="48%" alt="Window appearance and theme customization" />
</div>

### Classic and Cards Interface Gallery

<div align="center">
  <img src="./screenshots/2026100222051600-DB1426D1DFD034027CECDE9C2DD914B8.jpg" width="48%" />
  <img src="./screenshots/2026100222110700-DB1426D1DFD034027CECDE9C2DD914B8.jpg" width="48%" />
</div>
<div align="center">
  <img src="./screenshots/2026100222112300-DB1426D1DFD034027CECDE9C2DD914B8.jpg" width="48%" />
  <img src="./screenshots/2026100222112800-DB1426D1DFD034027CECDE9C2DD914B8.jpg" width="48%" />
</div>
<div align="center">
  <img src="./screenshots/2026100222113700-DB1426D1DFD034027CECDE9C2DD914B8.jpg" width="48%" />
  <img src="./screenshots/2026100222114300-DB1426D1DFD034027CECDE9C2DD914B8.jpg" width="48%" />
</div>
<div align="center">
  <img src="./screenshots/2026100222115100-DB1426D1DFD034027CECDE9C2DD914B8.jpg" width="48%" />
  <img src="./screenshots/2026100222115600-DB1426D1DFD034027CECDE9C2DD914B8.jpg" width="48%" />
</div>
<div align="center">
  <img src="./screenshots/2026100222123900-DB1426D1DFD034027CECDE9C2DD914B8.jpg" width="48%" />
  <img src="./screenshots/2026111312114700-DB1426D1DFD034027CECDE9C2DD914B8.jpg" width="48%" />
</div>

<details>
  <summary><b>View More Screenshots</b></summary>
  <br>
  <div align="center">
    <img src="./screenshots/2026100222052600-DB1426D1DFD034027CECDE9C2DD914B8.jpg" width="48%" />
    <img src="./screenshots/2026100222053000-DB1426D1DFD034027CECDE9C2DD914B8.jpg" width="48%" />
  </div>
  <div align="center">
    <img src="./screenshots/2026100222053400-DB1426D1DFD034027CECDE9C2DD914B8.jpg" width="48%" />
    <img src="./screenshots/2026100222053800-DB1426D1DFD034027CECDE9C2DD914B8.jpg" width="48%" />
  </div>
  <div align="center">
    <img src="./screenshots/2026100222054000-DB1426D1DFD034027CECDE9C2DD914B8.jpg" width="48%" />
    <img src="./screenshots/2026100222054300-DB1426D1DFD034027CECDE9C2DD914B8.jpg" width="48%" />
  </div>
  <div align="center">
    <img src="./screenshots/2026100222054800-DB1426D1DFD034027CECDE9C2DD914B8.jpg" width="48%" />
    <img src="./screenshots/2026100222061300-DB1426D1DFD034027CECDE9C2DD914B8.jpg" width="48%" />
  </div>
  <div align="center">
    <img src="./screenshots/2026100222061800-DB1426D1DFD034027CECDE9C2DD914B8.jpg" width="48%" />
    <img src="./screenshots/2026100222064000-DB1426D1DFD034027CECDE9C2DD914B8.jpg" width="48%" />
  </div>
  <div align="center">
    <img src="./screenshots/2026100222064300-DB1426D1DFD034027CECDE9C2DD914B8.jpg" width="48%" />
    <img src="./screenshots/2026100222065200-DB1426D1DFD034027CECDE9C2DD914B8.jpg" width="48%" />
  </div>
  <div align="center">
    <img src="./screenshots/2026100222065800-DB1426D1DFD034027CECDE9C2DD914B8.jpg" width="48%" />
    <img src="./screenshots/2026100222070100-DB1426D1DFD034027CECDE9C2DD914B8.jpg" width="48%" />
  </div>
  <div align="center">
    <img src="./screenshots/2026100222072800-DB1426D1DFD034027CECDE9C2DD914B8.jpg" width="48%" />
    <img src="./screenshots/2026100222073200-DB1426D1DFD034027CECDE9C2DD914B8.jpg" width="48%" />
  </div>
  <div align="center">
    <img src="./screenshots/2026100222074100-DB1426D1DFD034027CECDE9C2DD914B8.jpg" width="48%" />
    <img src="./screenshots/2026100222074400-DB1426D1DFD034027CECDE9C2DD914B8.jpg" width="48%" />
  </div>
  <div align="center">
    <img src="./screenshots/2026100222074700-DB1426D1DFD034027CECDE9C2DD914B8.jpg" width="48%" />
    <img src="./screenshots/2026100222083300-DB1426D1DFD034027CECDE9C2DD914B8.jpg" width="48%" />
  </div>
  <div align="center">
    <img src="./screenshots/2026100222084100-DB1426D1DFD034027CECDE9C2DD914B8.jpg" width="48%" />
    <img src="./screenshots/2026100222104600-DB1426D1DFD034027CECDE9C2DD914B8.jpg" width="48%" />
  </div>
</details>

---

## Installation & Upgrades

OmniLaunch 1.4.0 was verified on a Nintendo Switch running **firmware 23.5.0 with Atmosphère 1.12.2**.

### Recommended: In-App Automatic Updater
For existing OmniLaunch installations, the built-in updater is the easiest and safest update path:
1. Ensure your console is connected to the internet.
2. Open **System Settings** (or the Settings sheet in Cards) → **Update**.
3. Select **Check for Updates**. OmniLaunch discovers the latest release, fetches the publication digest, and validates the archive size and SHA-256 before staging.
4. Select **Install Update**. The update is staged using an append-only transaction journal (`switchu::install_txn`) and safely applied at the next reboot. If any crash occurs during start-up, the crash guard automatically rolls back to the previous working installation.
5. *Note:* The in-app updater refreshes the menu, background daemon, and primary loader. To perform a full standalone refresh of secondary tools (such as the standalone Homebrew Menu loader copy), use the manual SD card archive method.

### Fresh Installation
1. Download the latest `OmniLaunch-1.4.1.zip` from the [Releases](https://github.com/ncarvalho99/omnilaunch/releases) page and verify its SHA-256 checksum against `SHA256SUMS.txt`.
2. Power off your Nintendo Switch and insert your microSD card into your computer.
3. Extract the contents of `OmniLaunch-1.4.1.zip` directly to the root of your microSD card, merging folders and overwriting existing files when prompted:
   - `atmosphere/contents/0100000000001000/exefs.nsp` (Background daemon sysmodule)
   - `atmosphere/contents/0100000000001E00/exefs.nsp` (In-game notification module)
   - `switch/OmniLaunch/` (Launcher binaries, assets, fonts, and licenses)
   - `switch/OmniLaunch-Loader/` (Loader executable)
   - `switch/OmniLaunch-Manager/OmniLaunch-Manager.nro` (Standalone manager applet)
4. If upgrading from **SwitchU**, no manual data conversion is required: on first boot, OmniLaunch automatically migrates your existing `config/SwitchU/` and `switch/SwitchU/` settings, themes, and saves to `config/OmniLaunch/`.
5. Return the card to your console and boot Atmosphère.

### Manual SD Card Upgrade & Rollback
1. **Back up** `sdmc:/config/OmniLaunch` and `sdmc:/atmosphere/contents/0100000000001000` to your PC before upgrading.
2. Extract the `OmniLaunch-1.4.1.zip` archive to the SD card root, allowing files to overwrite. The archive does not delete user configuration, custom music, or downloaded themes.
3. **Rollback:** If you ever need to revert to a previous release, restore your backed up `atmosphere/contents/0100000000001000` folder and extract the previous release archive over the SD card root.

### Audio Notice for Fresh Installations
The former proprietary Wii U sound recordings have been excluded from public distribution. On a fresh installation, the menu runs silently by default. Tutorial voice synthesis blips remain fully operational. To add background music or sound effects, simply copy your own audio tracks into `sdmc:/config/OmniLaunch/music` or apply an audio-enabled theme from the Theme Shop.

---

## Installing Themes Manually

You do not need the in-app Theme Store to use a theme. OmniLaunch reads every theme folder it finds in:

```
sdmc:/config/OmniLaunch/themes/
```

On the SD card that is `config/OmniLaunch/themes/` (the legacy `switchu/themes/` and `slaunch/themes/` folders are also scanned).

### Option A: a theme package (a folder with `theme.json`)

1. Extract the theme so it becomes one folder directly inside `config/OmniLaunch/themes/`:

   ```
   config/OmniLaunch/themes/my-theme/
   ├── theme.json            <- required
   └── media/
       └── video.mp4         <- optional wallpaper (see Video wallpaper requirements)
   ```

2. `theme.json` must sit at the top of that folder, not inside a second nested folder. If it ends up in `my-theme/my-theme/theme.json`, move it up one level.
3. Keep the folder name short, lowercase, with no spaces; it becomes the theme id.

A minimal video theme looks like this:

```json
{
  "id": "my-theme",
  "name": "My Theme",
  "author": "you",
  "version": "1.0.0",
  "theme": {
    "mode": "dark",
    "background": {
      "video": "media/video.mp4",
      "count": 1,
      "opacity": 0.0,
      "imageOpacity": 1.0
    }
  }
}
```

`video` is a path relative to the theme folder. Other keys (colours, shapes, image, audio) are optional.

### Option B: a single video file

Create a folder and drop one video in it. OmniLaunch builds the theme for you, using the folder name:

```
config/OmniLaunch/themes/my-video/my-video.mp4
```

### Applying the theme

1. Power the console off and on, or reopen the menu, so the theme list is rescanned.
2. Open **Theme Shop → Installed** and select the theme to apply it.

### Removing a theme & Safe Mode Recovery

From **Theme Shop → Installed**, select and delete the unwanted theme. If the menu closes repeatedly at start-up, the daemon is designed to enter **Safe mode** after three start-up failures. Safe mode uses the built-in theme without video wallpaper or music and shows a notice with a **Stay in safe mode** or **Leave safe mode (restart)** choice. Remove or replace the bad theme while still in safe mode; leaving safe mode immediately without doing so may recreate the crash. After two further start-up failures in safe mode, the daemon is designed to disable its qlaunch override and reboot to the stock HOME Menu. If recovery fails, power off and use a PC to change `"themePreset"` in `config/OmniLaunch/config.json` to `"Default Dark"`, or disable the launcher through its Manager when available. Do not remove unrelated folders or bootloader files.

### Before you copy a video

Check it against the **Video wallpaper requirements** above: H.264 only, 1920x1080 or smaller, 60 fps or lower. Anything else is refused and must not be forced onto the console.

---

## Building from Source

### Prerequisites
- [devkitPro](https://devkitpro.org/) with `devkitA64` toolchain and Switch portlibs.
- [xmake](https://xmake.io/) build utility.

### Community Build (Without Official Keys)
To compile an independent community build without official service credentials:
```bash
xmake f -p cross -a aarch64 --toolchain=devkita64 -m release --allow_no_client_key=y
xmake -j$(nproc)
```
Community builds compile all launcher targets, layouts, and offline functionality. Features that require official request signing or official server credentials will not authenticate against official endpoints unless custom service endpoints and credentials are configured.

### Production Sysmodule Build
If official credentials (`SWITCHU_CLIENT_KEY`) are configured in your build environment:
```bash
xmake f -p cross -a aarch64 --toolchain=devkita64 -m release --homebrew=n --backend=deko3d
xmake -j$(nproc)
```

### Reproducible Build with Docker
Build scripts use the approved build wrapper and container:
```powershell
powershell -NoProfile -ExecutionPolicy Bypass -File .\tools\build-image.ps1 -PullBase
powershell -NoProfile -ExecutionPolicy Bypass -File .\tools\build-local.ps1 -Mode release -Variant sysmodule -SkipConsoleDeploy
```
The compiled package is output under `artifacts/OmniLaunch-1.4.1.zip`.

---

## Support & Bug Reporting

OmniLaunch is an active project following a comprehensive process of implementations and refinements. While rigorously tested, unexpected edge cases and bugs may still occur.

**GitHub Issues is the only official support and bug-report channel:** [https://github.com/ncarvalho99/omnilaunch/issues](https://github.com/ncarvalho99/omnilaunch/issues).

When opening an issue, use the provided template and include:
- OmniLaunch version, Horizon OS firmware version and Atmosphère version.
- Steps to reproduce, expected behavior and observed behavior.
- Relevant logs when available: `menu.log` and `daemon.log` (and rotations) under `sdmc:/config/OmniLaunch/`, `manager.log` under `sdmc:/switch/OmniLaunch-Manager/`, and the matching crash report from `sdmc:/atmosphere/crash_reports/` when a crash produces one. Not every problem produces logs; include the logs you have.

**Before posting logs, screenshots or videos, remove tokens, credentials and personal data.**

---

## Credits & Acknowledgements

- **[PoloNX](https://github.com/PoloNX):** Creator of [SwitchU](https://github.com/PoloNX/SwitchU).
- **[etonedemid](https://github.com/etonedemid):** Creator of [sLaunch](https://github.com/etonedemid/slaunch).
- **[ad3333m](https://github.com/ad3333m):** Creator of [HomeNX / CardsNX](https://github.com/ad3333m/homenx), the base of the Cards HOME style, and of [BrowseNX](https://github.com/ad3333m/browsenx).
- **[Xortroll](https://github.com/Xortroll):** Creator of [uLaunch](https://github.com/Xortroll/uLaunch).
- **[ncarvalho99](https://github.com/ncarvalho99):** Architecture, integration engineering, optimization, and maintenance of OmniLaunch.

---

## License & Third-Party Notices

OmniLaunch combines components licensed under distinct open source licenses:
- **Menu Application (`switch/OmniLaunch/bin/menu/main`):** Licensed under [GNU General Public License v3.0 (GPL-3.0-or-later)](LICENSE). Incorporates the vendored `haze` USB MTP responder (`lib/haze`, GPL-2.0-only from Atmosphère-NX).
- **Background Daemon Sysmodule (`atmosphere/contents/0100000000001000/exefs.nsp`):** Licensed under [GNU General Public License v2.0 (GPL-2.0-only)](LICENSE-GPLv2.txt). Links statically against Atmosphère-libs (`libstratosphere.a`) and derives from uLaunch.
- **Process Isolation & Aggregation:** The Menu and Daemon run as independent processes communicating over Horizon OS IPC. Co-distribution on the release media constitutes lawful aggregation under GPLv3 Section 5 and GPLv2 Section 2.
- For complete component attributions, font licenses (DejaVu, Noto Emoji), and library details, please refer to [THIRD_PARTY_NOTICES.md](THIRD_PARTY_NOTICES.md).
