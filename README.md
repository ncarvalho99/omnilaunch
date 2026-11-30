# OmniLaunch

OmniLaunch is a customizable HOME Menu replacement for Nintendo Switch running Atmosphère. It combines the Classic interface with the Cards HOME style, artwork tools, themes, music and homebrew integration.

[Releases](https://github.com/ncarvalho99/omnilaunch/releases) · [Changelog](CHANGELOG.md) · [Installation and upgrade](INSTALLATION_UPGRADE_GUIDE.md) · [Known limitations](KNOWN_LIMITATIONS.md) · [Report a problem](https://github.com/ncarvalho99/omnilaunch/issues)

## Highlights

- **Classic and Cards:** switch HOME styles, organize titles and choose from several launcher views.
- **Game details:** view information, artwork and screenshots, choose covers and backgrounds, and manage supported mods and cheats.
- **Game Ports:** mark supported ports and select their original platform, including Xbox and Xbox 360, for improved metadata and artwork matching.
- **Theme Shop and icons:** browse themes and icon packs, customize the menu appearance, and use supported animated wallpapers.
- **Music and homebrew:** manage music collections and launch homebrew from HOME. Online features depend on their services and network availability.
- **Accessibility:** multiple interface languages and eSpeak NG voice guidance.

## Screenshots

<details>
<summary>View OmniLaunch 1.4.0 screenshots</summary>

![Game cover selection in the artwork gallery](screenshots/1.4.0/game-cover-gallery.jpg)

Game cover gallery.

![Game mod manager with enabled entries and controls](screenshots/1.4.0/game-mod-manager.jpg)

Game mod manager.

![Original platform picker for a game port](screenshots/1.4.0/original-platform-picker.jpg)

Original platform picker.

![Icon pack catalog](screenshots/1.4.0/icon-pack-store.jpg)

Icon pack store.

![HOME and audio options](screenshots/1.4.0/home-and-audio-options.jpg)

HOME and audio options.

![Window appearance and corner options](screenshots/1.4.0/window-appearance-options.jpg)

Window appearance options.

</details>

Screenshots show example third-party game titles, artwork and marks in context; these belong to their respective owners.

## Compatibility and installation

Version 1.4.0 was tested on Nintendo Switch firmware **23.5.0** with **Atmosphère 1.12.2**. Other combinations have not been verified.

1. Back up your SD card, including `config/OmniLaunch` and the existing launcher content directory.
2. Download the release ZIP and verify its SHA-256 against the accompanying checksum.
3. Power off the console, extract the ZIP to the root of the SD card, and merge and overwrite the files when prompted.
4. Return the card to the console and boot Atmosphère. Keep your backup for rollback.

See the [installation and upgrade guide](INSTALLATION_UPGRADE_GUIDE.md) for details. The in-app updater does not refresh the separate Homebrew Menu Loader copy or notifier; use the full archive for a complete manual upgrade. This release excludes the former Wii U music and sound effects; a fresh installation may be silent until you supply your own music or a theme with audio.

## Video wallpapers

Use H.264 video at up to 1920×1080 and 60 fps. MP4 is recommended. If a decoder error persists, the menu can fall back to a still image. See [known limitations](KNOWN_LIMITATIONS.md).

## Building from source

The source requires devkitPro/devkitA64, Switch portlibs, and xmake.

### Community build (without official service keys)
To compile an independent community build without official service credentials:
```bash
xmake f -p cross -a aarch64 --toolchain=devkita64 -m release --allow_no_client_key=y
xmake -j$(nproc)
```
Community builds compile all launcher targets, layouts, and offline functionality. Features that require official request signing or official server credentials will not authenticate against official endpoints unless custom service endpoints and credentials are configured.

## Support

Report issues at [GitHub Issues](https://github.com/ncarvalho99/omnilaunch/issues). Include relevant console logs after reviewing them for personal information: `sdmc:/config/OmniLaunch/menu.log` and, when relevant, the Atmosphère crash report.

## Credits and licenses

OmniLaunch builds on work by [PoloNX and SwitchU contributors](https://github.com/PoloNX/SwitchU), [etonedemid and sLaunch](https://github.com/etonedemid/slaunch), [ad3333m and HomeNX / CardsNX](https://github.com/ad3333m/homenx), [Xortroll and uLaunch](https://github.com/Xortroll/uLaunch), Atmosphère contributors and other third-party authors. See [THIRD_PARTY_NOTICES.md](THIRD_PARTY_NOTICES.md) for details and attribution.

OmniLaunch bundles components under GNU GPLv3 and GNU GPLv2 (including Atmosphère's libstratosphere and haze MTP responder). Both license texts are provided: see [LICENSE](LICENSE) (GPLv3), [LICENSE-GPLv2.txt](LICENSE-GPLv2.txt) (GPLv2), and [THIRD_PARTY_NOTICES.md](THIRD_PARTY_NOTICES.md).
