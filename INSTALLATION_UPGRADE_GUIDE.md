# Installation and upgrade guide

## Requirements
- Nintendo Switch with Atmosphère custom firmware.
- Tested on firmware 23.5.0 with Atmosphère 1.12.2; other versions are not verified.
- An SD card with free space for the package (about 55 MB) plus your game artwork and music.

## Verify the download
Compare the SHA-256 of `OmniLaunch-1.4.0.zip` with the value on the release page (`SHA256SUMS.txt`):
```powershell
Get-FileHash .\OmniLaunch-1.4.0.zip -Algorithm SHA256
```
```bash
sha256sum -c SHA256SUMS.txt
```

## Fresh installation
1. Power off the console and put the SD card in your PC.
2. Extract the ZIP at the **root** of the SD card, merging with existing folders. It adds `atmosphere/contents/0100000000001000`, `atmosphere/contents/0100000000001E00`, `switch/OmniLaunch`, `switch/OmniLaunch-Manager` and `switch/OmniLaunch-Loader`.
3. Put the card back and reboot into Atmosphère.

## Upgrading from 1.3.x
1. **Back up** `sd:/config/OmniLaunch` and `sd:/atmosphere/contents/0100000000001000` to your PC.
2. Extract the ZIP at the SD card root and allow overwriting. The archive does not delete old files; it does not remove previously installed audio. Your themes, icon packs, music, artwork, Game Ports and settings are stored in `config/OmniLaunch` and are not part of the package.
3. Reboot. The in-app updater refreshes the loader used by HOME, but not the separate Homebrew Menu Loader copy or the notifier. The notifier is unchanged from 1.3.4.
4. Installations that still use the legacy `config/SwitchU` folder are migrated on first start. Keep a backup of that folder as well.

## Rollback
1. Power off, put the SD card in your PC.
2. Extract the previous 1.3.4 release ZIP at the SD card root. Restore your backed-up `config/OmniLaunch` as needed. Do not delete product folders unless you have verified a complete replacement and backup.
3. Restore your `config/OmniLaunch` backup if anything looks wrong after the rollback.

## Troubleshooting
- **Menu does not appear / closes:** restart the console and collect `sd:/config/OmniLaunch/menu.log` and `sd:/atmosphere/crash_reports`; review the log for personal data before attaching it to a public issue.
- **Wallpaper shows a still image:** the video was rejected or the decoder failed repeatedly; check the video limits (H.264, up to 1920x1080, up to 60 fps).
- **No logo or artwork for a game:** artwork may not have been acquired; pick artwork manually in game details.
- **Metadata or music not loading:** online services may be temporarily unavailable; try again later.

## Audio on a fresh install

The former Wii U music and sound effects are not included in this release. A fresh installation may be silent until you add your own music or use a theme with audio. Upgrading does not automatically remove older files already on the SD card.
