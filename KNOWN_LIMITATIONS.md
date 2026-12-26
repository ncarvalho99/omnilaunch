# Known limitations

- **Tested hardware.** This release was tested on a Nintendo Switch running firmware 23.5.0 with Atmosphère 1.12.2. Other firmware versions and setups are not verified.
- **Memory.** Resilience under memory pressure was improved, but memory-related failures cannot be ruled out, especially after very long sessions or with heavy concurrent activity (Theme Shop previews, wallpaper video and music at the same time). If the menu closes or displays an error, restart the console and check `/config/OmniLaunch/menu.log`.
- **Animated wallpapers.** If the hardware decoder reports repeated errors, OmniLaunch retries a limited number of times and then keeps showing the still image. Older locally installed frame-sequence wallpapers use more memory than video wallpapers.
- **HOME screenshot on return from a game.** If the screenshot cannot be captured, a previous image of the same game may be briefly shown on return.
- **Logos.** A game title is shown as text when no logo is available from the configured artwork provider.
- **Screenshots in game details** depend on screenshots stored on the console.
- **Updating from within the app** updates the menu, daemon and Manager. The loader used by HOME is updated. The separate Homebrew Menu Loader copy and notifier are not updated; the notifier is identical to 1.3.4.
- **In-app release notes** may still show notes from the previous version.
- **Online services** (metadata, artwork gallery, music downloads, Theme Shop) are provided on a best-effort basis and can be temporarily unavailable.
- **Video wallpaper limits:** H.264, 1920x1080 or smaller, 60 fps or lower.

- **Default audio.** Previous Wii U music and effects are not included. Fresh installations may be silent by default; on an upgraded SD card, 1.4.1 removes the original, unmodified Wii U recordings on its first start and keeps files you replaced.
