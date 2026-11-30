# Third-Party Notices and Component Licenses

OmniLaunch is an open-source custom HOME menu replacement for Nintendo Switch.
This distribution bundles and links components under distinct open-source licenses as described below.

---

## 1. Component-Specific Licensing Architecture

OmniLaunch combines software licensed under GNU General Public License version 3.0 (GPL-3.0-or-later) and GNU General Public License version 2.0 (GPL-2.0-only). Both full license texts are included in this distribution: `switch/OmniLaunch/LICENSE.txt` / `LICENSE` (GPLv3) and `switch/OmniLaunch/LICENSE-GPLv2.txt` / `LICENSE-GPLv2.txt` (GPLv2).

### Menu Application (`switch/OmniLaunch/bin/menu/main`)
- **Primary License:** GNU General Public License version 3.0 (GPL-3.0-or-later).
- **Scope:** The user-facing interactive launcher menu running as a Horizon OS application/applet (`010000000000100d`).
- **Bundled Subcomponents:** Includes the vendored `haze` USB MTP responder (`lib/haze`), licensed under GNU General Public License version 2.0 (GPL-2.0-only) from Atmosphère-NX.

### Background Daemon Sysmodule (`atmosphere/contents/0100000000001000/exefs.nsp`)
- **License:** GNU General Public License version 2.0 (GPL-2.0-only).
- **Scope:** The persistent background system module managing process lifecycle, overrides, and hardware events.
- **Lineage:** Links statically against Atmosphère-libs (`libstratosphere.a`, GPL-2.0-only) and derives its Event Content Service (ECS) sysmodule architecture from uLaunch (Xortroll, GPL-2.0-only).

### Process Separation & Aggregation
- Under Horizon OS, the Menu application and the background Daemon sysmodule execute as separate, independent processes in distinct memory spaces, communicating exclusively through operating system Inter-Process Communication (IPC) services.
- Co-distribution of these independent components within this release package constitutes lawful aggregation under GPLv3 Section 5 and GPLv2 Section 2.
- Full corresponding source code and build recipes for all components are provided.

---

## 2. Upstream Projects and Core Lineage

### SwitchU
- **Author:** PoloNX and contributors
- **License:** GNU General Public License v3.0
- **Source:** https://github.com/PoloNX/SwitchU
- **Description:** OmniLaunch is based on SwitchU, retaining its daemon architecture, GridModel, lifecycle authority, and nxui UI engine.

### sLaunch
- **Author:** etonedemid
- **License:** GNU General Public License v3.0 / MIT
- **Source:** https://github.com/etonedemid/slaunch
- **Description:** 3D animated views (Flow, Shelf, XMB geometry) adapted into nxui with native Horizon OS event loop.

### HomeNX (CardsNX)
- **Author:** ad3333m and contributors
- **License:** GNU General Public License v3.0
- **Source:** https://github.com/ad3333m/homenx
- **Description:** Cards view concept, layout mathematics, and associated card icons (`romfs/icons/cards/`).

### uLaunch
- **Author:** Xortroll and contributors
- **License:** GNU General Public License v2.0 (GPL-2.0-only)
- **Source:** https://github.com/Xortroll/uLaunch
- **Description:** Upstream origin of the Atmosphère sysmodule and ECS content-serving architecture inherited via SwitchU.

---

## 3. Bundled Libraries and Toolchain

### Haze MTP Responder (`lib/haze`)
- **Copyright:** (c) 2020-2026 Atmosphère-NX (SciresM and contributors)
- **License:** GNU General Public License version 2.0 (GPL-2.0-only)
- **Source:** https://github.com/Atmosphere-NX/Atmosphere (adapted from `troposphere/haze`, tag 1.11.2)
- **Description:** USB MTP responder vendored for in-menu USB file transfer (`projects/sMenu/source/sl/menu/usb`).

### Atmosphère Libraries (libstratosphere, libvapours)
- **Copyright:** (c) 2018-2026 Atmosphère-NX (SciresM, TuxSH, and contributors)
- **License:** GNU General Public License version 2.0 (GPL-2.0-only)
- **Pinned Revision:** `82f1553c4c7e68364f7e630b1c68f2aee8681dee`
- **Source:** https://github.com/Atmosphere-NX/Atmosphere

### eSpeak NG
- **Copyright:** (c) 2015-2026 Jonathan Duddington and eSpeak NG contributors
- **License:** GNU General Public License version 3.0 (GPL-3.0)
- **Pinned Revision:** `fbe4b3764285c35b1f035cb8d09ad9fc19f71c30`
- **Source:** https://github.com/espeak-ng/espeak-ng

### stb_image
- **Author:** Sean Barrett and contributors
- **License:** Public Domain / MIT
- **Source:** https://github.com/nothings/stb

### deko3d
- **Author:** FinCS, devkitPro contributors
- **Version:** v0.5.0
- **License:** zlib/libpng license
- **Source:** https://github.com/devkitPro/deko3d

### libnx
- **Author:** devkitPro contributors (WinterMute, fincs, yellows8, plutoo, et al.)
- **License:** ISC License / Public Domain / zlib
- **Source:** https://github.com/switchbrew/libnx

---

## 4. Fonts

### DejaVu Sans
- **Copyright:** (c) 2003 Bitstream, Inc. All Rights Reserved. Bitstream Vera is a trademark of Bitstream, Inc.
- **Glyphs Copyright:** (c) 2006 Tavmjong Bah (Arev Fonts). All Rights Reserved.
- **DejaVu Changes:** Public Domain.
- **License:** Bitstream Vera License + Arev License (reproduced in `fonts/DejaVu-LICENSE.txt`).
- **Official site:** https://dejavu-fonts.github.io/

### Noto Emoji
- **Copyright:** (c) 2013 Google LLC
- **License:** SIL Open Font License, Version 1.1 (reproduced in `fonts/NotoEmoji-OFL.txt`).
- **Official site:** https://github.com/googlefonts/noto-emoji

### Switch Icons
- **Copyright:** (c) 2026 PoloNX / SwitchU contributors
- **License:** GNU General Public License v3.0

---

## 5. Data and External Services

### GameTDB (Titles DataBase)
- **Data:** `romfs/data/gametdb.tsv` (offline index of game title IDs and titles)
- **Terms:** Used in accordance with GameTDB developer terms (https://www.gametdb.com/Main/FAQ).
- **Notice:** OmniLaunch uses an offline index of titles for localized game identification and title matching. OmniLaunch does not redistribute third-party game cover art; cover artwork is retrieved on-demand by users from online services or loaded from local SD storage.

### Mozilla Root CA Certificates
- **Path:** `romfs/certs/`
- **Notice:** Bundled root CA certificates (ISRG Root X1/X2, Google Trust Services GTS Root R1/R3/R4, GlobalSign Root R3) sourced from the Mozilla Root Certificate Program and HomeNX. Used only as a fallback for secure HTTPS communication when console system certificates fail.

---

## 6. Media and Assets

### Classic and Metro Icons
- **Copyright:** (c) 2026 Natã Carvalho (`ncarvalho99`)
- **License:** GNU General Public License v3.0

### Animalese Voice Sounds
- **Copyright:** (c) 2026 PoloNX / SwitchU contributors
- **License:** GNU General Public License v3.0

### Audio Clearance Notice
- Confirmed proprietary Nintendo Wii U sound recordings and background tracks have been excluded from this public distribution.
- Audio playback for UI sound effects and background music is optional and customizable: users may place compatible audio tracks in `sdmc:/config/OmniLaunch/music` or install custom sound presets via themes.
