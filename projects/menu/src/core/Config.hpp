#include <mutex>
#include <memory>
#pragma once
#include "core/AppLayoutMode.hpp"
#include "home/HomeStyle.hpp"
#include <algorithm>
#include <cstdint>
#include <limits>
#include <utility>
#include <vector>
#include <string>

bool isGamePortPlatform(const std::string& platform);
#include <unordered_map>

struct AppConfig {
    bool  musicEnabled = true;
    bool  themeMusicEnabled = true;
    bool  customBgmEnabled = false;
    bool  customBgmShuffle = true;
    bool  bgmRepeat = false; // repeat the current song (Cards music sheet / settings)
    // Legacy library-ordering value kept only so older builds can still read a
    // config written by this one. It never selects the automatic HOME queue:
    // since audio policy version 2 that queue is theme/preset music only, and
    // downloaded songs play only after an explicit user selection.
    std::string audioSourcePreference = "theme_only";
    // A new install starts migrated (2). load() sets 0 when the file has no
    // marker, i.e. it was written before the source split.
    int audioPolicyVersion = 2;
    // The user's pre-migration choice, kept only so a downgrade can restore it.
    std::string legacyAudioSourcePreference;
    // Levels asked for after people used the menu on real hardware: the music
    // sits under the game audio rather than competing with it, and the effects
    // stay audible above it. Both were louder before and were turned down by
    // nearly everyone who was asked.
    float musicVolume  = 0.15f;
    float sfxVolume    = 0.25f;
    int   gridColumns  = 5;
    int   gridRows     = 3;
    // Classic icon size, percent of the layout's own size (grid, line, flow).
    int   iconScalePercent = 100;
    // Classic side button columns (left/right of the grid), percent of 70 px.
    int   sidebarScalePercent = 100;
    bool  dynamicPages = true;
    AppLayoutMode appLayoutMode = AppLayoutMode::Grid;
    std::string viewSwitchButton = "R";
    std::string actionHintStyle = "capsules";
    std::vector<int> sidebarOrder = {0, 1, 2, 3, 4, 5, 6, 7, 8, 9};
    std::string uiLanguageOverride = "auto";
    // USB file transfer (MTP) while HOME is open; off releases the USB port.
    bool mtpEnabled = true;
    std::string soundPreset = "wiiu";
    // Icon pack from the icon store (folder id under icon-packs); empty = built-in icons.
    std::string iconPack;
    bool  defaultProfileEnabled = false;
    std::string defaultProfileUid;
    bool  tutorialCompleted = false;
    // HOME frontend (HomeNX C7). Saved as "classic"/"cards"; Classic default.
    home::HomeStyle homeStyle = home::HomeStyle::Classic;
    // Cards HOME row order (HomeNX D1c), separate from Classic's sortMode:
    // 0 = last opened (default), 1 = title A-Z, 2 = most played,
    // 3 = my order (Move mode, HomeNX E2).
    int cardsSort = 0;
    static constexpr int kCardsSortCount = 4;
    // Cards launch animation style (HomeNX D4, C-UI-17 partial):
    // 0 = simple fade (default), 1 = card zoom ("Salto do cartão").
    int cardsLaunchStyle = 0;
    static constexpr int kCardsLaunchStyleCount = 2;
    // Ask who's playing before launching a title in Cards (HomeNX D4).
    bool cardsAskUser = false;
    // Cards-only preferences (HomeNX E1-E11), saved as one "cards" object.
    // Settings shared with Classic (volumes, music, language) stay top level.
    struct CardsPrefs {
        // Page ids: 0 Games, 1 Homebrew (Part F; not listed until F3),
        // 2 Nintendo, 3 Media. The first shown page is where Cards opens.
        static constexpr int kGames = 0;
        static constexpr int kHomebrew = 1;
        static constexpr int kNintendo = 2;
        static constexpr int kMedia = 3;
        std::vector<int> pageOrder = {kGames, kHomebrew, kNintendo, kMedia};
        std::vector<int> hiddenPages;
        std::vector<std::uint64_t> gamesOrder;  // "My order" on Games
        std::vector<std::uint64_t> mediaOrder;  // order on Media
        std::vector<std::uint64_t> mediaTitles; // moved to Media by hand
        std::vector<std::string> settingsOrder; // settings section keys
        bool tutorialDone = false;
        bool panelButtonEnabled = true; // right panel button enabled (default News, or pinned app)
        std::uint64_t panelTitleId = 0; // right panel shortcut, 0 = News default, >0 = pinned title
        std::vector<std::uint64_t> iconTitles; // use the installed icon, not a cover
        std::vector<std::uint64_t> coverBackgroundTitles; // cover instead of hero
        std::vector<std::uint64_t> plainBackgroundTitles; // no game background
        std::vector<std::uint64_t> logoTitles; // local title logo when available
        // Appearance (HomeNX E8, C-SK-6/8).
        int accent = 1;       // 0 White, 1 Blue, 2 Green, 3 Pink, 4 Orange, 5 Purple, 6 Gold
        int glass = 1;        // 0 Clear, 1 Frosted, 2 Dark
        int haze = 45;        // 0..80 %, background art softness
        bool bgMotion = true; // background zoom/pan drift
        bool motion = true;   // UI animations enabled
        // Picture preferences (HomeNX G2, C-NET-4).
        bool boxArt = true;   // prefer box covers over eShop banners
        bool titlePics = true;// enable title logos (SteamGridDB)
        // Nextendo (HomeNX H3, C-NET-3).
        bool showNextendo = true; // show Nextendo online count in top status pill
        // HomeNX E7 rows (C-ST): status pill items, lock screen, sound, perf log.
        bool showFree = true;     // free SD space in the status pill
        bool showTemp = true;     // SoC temperature in the status pill
        bool lockScreen = true;   // lock on sleep/wake (a set password always locks)
        bool lockMusic = false;   // HOME music keeps playing on the lock screen
        bool shuffle = false;     // HOME music in random order
        bool sounds = true;       // interface sound effects
        bool perfLog = true;      // sdmc:/config/OmniLaunch/perf.log
        // Background (HomeNX "Background" / "Shuffle background"): one picture
        // from sdmc:/config/OmniLaunch/backgrounds behind everything (empty =
        // each game's art); shuffleWall picks another one at every Cards start.
        std::string wallpaper;
        bool shuffleWall = false;

        bool pageHidden(int page) const {
            for (int h : hiddenPages)
                if (h == page) return true;
            return false;
        }
        bool isMedia(std::uint64_t titleId) const {
            for (auto id : mediaTitles)
                if (id == titleId) return true;
            return false;
        }
        /// Keeps pageOrder a permutation of the listed pages and at least one
        /// page shown. Called after load and after every edit.
        void normalize();
    } cards;
    // Day number of the last update check, so the console asks GitHub once a
    // day rather than on every return from a game.
    int   lastUpdateCheckDay = 0;
    std::string nextendoPath = "sdmc:/switch/prelude.nro";
    bool  clockUse12Hour = false;
    bool  accessibilityEnabled = true;
    bool  accessibilitySpeakHints = true;
    bool  accessibilitySpeakContextEveryFocus = false;
    bool  accessibilitySpeakPosition = true;
    int   accessibilitySpeechRate = 190;
    bool  steamGridDbEnabled = true;
    float steamGridDbOpacity = 0.50f;
    // Where the artwork shows (HomeNX parity): grid, single-row carousel, folders.
    bool  steamGridDbShowInGrid = true;
    bool  steamGridDbShowInDynamicLine = true;
    bool  steamGridDbShowInFolders = true;
    std::string steamGridDbApiKey;
    std::string steamGridDbLanguage = "auto";
    std::string ytdlBackendUrl;
    std::vector<uint64_t> steamGridDbKnownTitles;
    std::unordered_map<std::uint64_t, std::pair<int, int>> metroTileSpans;

    // Softens the wallpaper and the shapes drifting over it.
    // This was zero on the argument that the blur costs half the wallpaper's
    // resolution and 0.05 bought an invisible smudge in return. That argument
    // was made before the blur curve was reworked: the threshold that swallowed
    // the first 15% is gone and the low end is now a gentle, visible softening.
    // Users looked at the result on hardware and asked for it on by default.
    float backgroundBlur = 0.05f;

    // How sharply the scene reads through the glass panels. Capturing that
    // scene at full resolution made it sharper than it had ever been, which
    // helps a light theme and is too much on a dark one. 0.4 reproduces the
    // half-resolution look this replaced, and is the default for that reason.
    float glassSharpness = 0.4f;

    // Classic appearance overrides (Theme Shop > OmniLaunch). Off by default,
    // so a theme looks exactly as its author made it until the player asks.
    // solidPanels swaps every glass window for one flat panelColor fill, which
    // skips the scene capture and blur the glass needs. Colours are "#RRGGBBAA".
    bool        solidPanels = false;
    std::string panelColor = "#000000FF";
    // 1 keeps every corner at its designed radius, 0 makes them square.
    float       cornerRoundness = 1.f;
    // Issue 6: text that is hard to read over a theme's glass.
    bool        customTextColor = false;
    std::string textColor = "#FFFFFFFF";

    // Pace of the drifting shapes, as a slider position: 0 stops them, 0.5 is
    // the speed the theme asked for, 1 doubles it. Below centre by default --
    // the theme's own pace read as restless behind a menu people sit in.
    float backgroundSpeed = 0.35f;

    // Whether the slider above was ever moved by hand. An animated theme runs
    // at the speed of its clip until it was, because 0.35 is a default chosen
    // for shapes and would be a wrong answer for footage rather than a taste.
    bool backgroundSpeedChosen = false;

    // Dark by default. The light preset was the one that shipped, and the
    // request to change it came with a reason: the interface reads better
    // dark, and a first boot into white is a jolt on a handheld.
    // A title from the page the menu was last on. Returning from a suspended
    // game already jumps to it, but closing a game outright, or opening an
    // applet, suspends nothing -- and the menu came back on page one every
    // time. Stored as a title rather than a page number because the grid can
    // be rebuilt with a different width between the two moments.
    std::uint64_t lastPageTitleId = 0;

    // 0 = the arrangement the owner made by hand, which stays the default:
    // somebody who dragged their icons into an order did not do that to have
    // it thrown away. 1 = A to Z. 2 = most recently opened first. 3 = most
    // played first, by the play time the system records (see playtime below).
    int sortMode = 0;
    // Existing mode 3 is Favorites; the fork's Most played mode extends it as
    // mode 4 rather than renumbering persisted user preferences.
    static constexpr int kSortModeCount = 5;

    // Total play time per title id, in nanoseconds, as pdm last reported it.
    // A cache, not a record of our own: pdm is the authority and is re-read
    // off the UI thread whenever the menu comes up in sort mode 3 or enters
    // it. Kept on disk only so the grid can open in the right order before
    // that query answers -- the menu is recreated on every return from a game,
    // so an in-memory copy would start empty every time. Measured zeroes are
    // stored too, so never-played titles are not queried on every boot.
    std::vector<std::pair<std::uint64_t, std::uint64_t>> playtime;
    // One rebuildable cache, explicitly owned by a profile and algorithm version.
    // Older binaries can ignore this key; unowned legacy totals are re-queried.
    std::string playtimeProfile;
    bool selectPlaytimeProfile(const std::string& profile) {
        if (playtimeProfile == profile) return false;
        playtimeProfile = profile;
        playtime.clear();
        playtimeCheckedSequence = 0;
        return true;
    }

    std::uint64_t playtimeOf(std::uint64_t titleId) const {
        for (const auto& e : playtime)
            if (e.first == titleId) return e.second;
        return 0;
    }
    // Whether pdm was ever asked about this title. A title nobody has played
    // answers zero, and zero is stored, so that it is not asked again on every
    // boot for the rest of the console's life -- which is the difference
    // between one query and a hundred at every menu start.
    bool hasPlaytime(std::uint64_t titleId) const {
        for (const auto& e : playtime)
            if (e.first == titleId) return true;
        return false;
    }
    // Whether the stored value changed.
    bool setPlaytime(std::uint64_t titleId, std::uint64_t nanoseconds) {
        for (auto& e : playtime) {
            if (e.first != titleId) continue;
            if (e.second == nanoseconds) return false;
            e.second = nanoseconds;
            return true;
        }
        playtime.emplace_back(titleId, nanoseconds);
        return true;
    }

    // When each title was last opened, by title id. The record ns keeps is
    // last_updated -- when it was installed or patched -- which is not the
    // same question and puts a game patched this morning above one played
    // every day for a year.
    std::vector<std::pair<std::uint64_t, std::uint64_t>> lastOpened;
    mutable std::shared_ptr<std::mutex> m_gamePortMutex = std::make_shared<std::mutex>();
    std::vector<std::pair<std::uint64_t, std::string>> gamePortPlatforms;
    std::vector<std::uint64_t> favoriteTitleIds;
    bool isFavorite(std::uint64_t titleId) const {
        for (std::uint64_t id : favoriteTitleIds) {
            if (id == titleId) return true;
        }
        return false;
    }
    void setFavorite(std::uint64_t titleId, bool favorite) {
        auto it = std::find(favoriteTitleIds.begin(), favoriteTitleIds.end(), titleId);
        if (favorite && it == favoriteTitleIds.end()) {
            favoriteTitleIds.push_back(titleId);
        } else if (!favorite && it != favoriteTitleIds.end()) {
            favoriteTitleIds.erase(it);
        }
    }
    // The NACP/catalogue title a community port ships with is often noisy
    // (mod-author credit, ROM-hack branding, "Switch Port" suffixes) and the
    // online catalogue can't match it even after normalisation. This lets a
    // player replace only the string sent to the metadata lookup, without
    // touching what the icon displays on the grid.
    std::vector<std::pair<std::uint64_t, std::string>> gamePortSearchTitles;
    // A name chosen by the owner, which wins over the one the console reports.
    // Some titles have no usable name to report at all -- a downgraded release
    // whose content carries no NACP name leaves the grid showing the title id
    // -- and others are simply named something nobody would choose.
    std::vector<std::pair<std::uint64_t, std::string>> customTitles;

    std::string customTitle(std::uint64_t titleId, const std::string& fallback) const {
        for (const auto& entry : customTitles)
            if (entry.first == titleId) return entry.second;
        return fallback;
    }
    bool hasCustomTitle(std::uint64_t titleId) const {
        for (const auto& entry : customTitles)
            if (entry.first == titleId) return true;
        return false;
    }
    void setCustomTitle(std::uint64_t titleId, const std::string& title) {
        for (auto it = customTitles.begin(); it != customTitles.end(); ++it) {
            if (it->first != titleId) continue;
            if (title.empty()) customTitles.erase(it);
            else it->second = title;
            return;
        }
        if (!title.empty())
            customTitles.emplace_back(titleId, title);
    }
    bool isGamePort(std::uint64_t titleId) const {
        if (m_gamePortMutex) {
            std::lock_guard<std::mutex> lock(*m_gamePortMutex);
            for (const auto& port : gamePortPlatforms)
                if (port.first == titleId) return true;
        } else {
            for (const auto& port : gamePortPlatforms)
                if (port.first == titleId) return true;
        }
        return false;
    }
    std::string gamePortPlatform(std::uint64_t titleId) const {
        if (m_gamePortMutex) {
            std::lock_guard<std::mutex> lock(*m_gamePortMutex);
            for (const auto& port : gamePortPlatforms)
                if (port.first == titleId) return port.second;
        } else {
            for (const auto& port : gamePortPlatforms)
                if (port.first == titleId) return port.second;
        }
        return {};
    }
    void setGamePortPlatform(std::uint64_t titleId, const std::string& platform) {
        if (m_gamePortMutex) {
            std::lock_guard<std::mutex> lock(*m_gamePortMutex);
            for (auto& port : gamePortPlatforms) {
                if (port.first == titleId) { port.second = platform; return; }
            }
            gamePortPlatforms.emplace_back(titleId, platform);
        } else {
            for (auto& port : gamePortPlatforms) {
                if (port.first == titleId) { port.second = platform; return; }
            }
            gamePortPlatforms.emplace_back(titleId, platform);
        }
    }
    void removeGamePortPlatform(std::uint64_t titleId) {
        if (m_gamePortMutex) {
            std::lock_guard<std::mutex> lock(*m_gamePortMutex);
            gamePortPlatforms.erase(
                std::remove_if(gamePortPlatforms.begin(), gamePortPlatforms.end(),
                               [titleId](const auto& entry) { return entry.first == titleId; }),
                gamePortPlatforms.end());
        } else {
            gamePortPlatforms.erase(
                std::remove_if(gamePortPlatforms.begin(), gamePortPlatforms.end(),
                               [titleId](const auto& entry) { return entry.first == titleId; }),
                gamePortPlatforms.end());
        }
    }
    // Falls back to the catalogue title itself: a title never re-searched
    // still has to reach GameMetadataClient with something.
    std::string gamePortSearchTitle(std::uint64_t titleId, const std::string& fallback) const {
        for (const auto& entry : gamePortSearchTitles)
            if (entry.first == titleId) return entry.second;
        return fallback;
    }
    void setGamePortSearchTitle(std::uint64_t titleId, const std::string& title) {
        for (auto& entry : gamePortSearchTitles) {
            if (entry.first == titleId) { entry.second = title; return; }
        }
        gamePortSearchTitles.emplace_back(titleId, title);
    }
    // A persisted sequence rather than a system/boot clock. The console can
    // start without a valid wall clock and armGetSystemTick resets on reboot;
    // neither can provide a reliable "most recently opened" order.
    std::uint64_t lastOpenedSequence = 0;
    // The lastOpenedSequence value up to which the play-time cache is known to
    // be current. A title opened after it has been played since its figure was
    // read, so it is asked again; everything else keeps its cached figure.
    std::uint64_t playtimeCheckedSequence = 0;

    std::uint64_t lastOpenedAt(std::uint64_t titleId) const {
        for (const auto& e : lastOpened)
            if (e.first == titleId) return e.second;
        return 0;
    }
    void noteOpened(std::uint64_t titleId, std::uint64_t when) {
        for (auto& e : lastOpened) {
            if (e.first == titleId) { e.second = when; return; }
        }
        lastOpened.emplace_back(titleId, when);
    }
    std::uint64_t nextLastOpenedAt() {
        for (const auto& e : lastOpened)
            if (e.second > lastOpenedSequence)
                lastOpenedSequence = e.second;
        if (lastOpenedSequence != std::numeric_limits<std::uint64_t>::max())
            ++lastOpenedSequence;
        return lastOpenedSequence;
    }

    std::string themePreset = "Default Dark";
    // See switchu::folders::kFolderStyle*. Applies to every folder tile
    // (PoloNX #100). Classic is this fork's own glass folder.
    int folderStyle = 0;
    // First-game icon overlay. Ignored by Classic (the mosaic is the cover).
    bool folderShowCover = false;

    // Safe mode (the daemon's boot guard asked for it after repeated start-up
    // crashes). The overrides below live in memory for this run only: built-in
    // theme and sound preset, no music. enterSafeMode() remembers what the
    // player had chosen, and save() writes THAT back unless the player changed
    // the value during the run, so safe mode never rewrites config.json on its
    // own. Nothing is deleted.
    void enterSafeMode() {
        if (m_safe) return;
        m_safe = true;
        m_savedTheme = themePreset;
        m_savedSound = soundPreset;
        m_savedMusic = musicEnabled;
        m_savedCustomBgm = customBgmEnabled;
        themePreset = kSafeTheme;
        soundPreset = "wiiu";
        musicEnabled = false;
        customBgmEnabled = false;
    }
    bool safeMode() const { return m_safe; }

    // Automatic day/night theme switching.
    std::string autoThemeMode = "off";       // "off" | "manual" | "geo"
    std::string autoThemeDayPreset;          // preset id/name used during the day
    std::string autoThemeNightPreset;        // preset id/name used during the night
    int         autoThemeDayStartHour = 7;   // manual boundary [0..23]
    int         autoThemeNightStartHour = 19;// manual boundary [0..23]
    // Cached IP-geolocated position for the geolocation mode.
    bool        autoThemeGeoResolved = false;
    double      autoThemeGeoLat = 0.0;       // degrees, north positive
    double      autoThemeGeoLon = 0.0;       // degrees, east positive
    std::string autoThemeGeoCity;            // human-readable resolved location

    bool load();

    void prepareForSave() const {
        if (m_safe) {
            if (musicEnabled) m_touchedMusic = true;
            if (customBgmEnabled) m_touchedBgm = true;
            if (soundPreset != "wiiu") m_touchedSound = true;
            if (themePreset != kSafeTheme) m_touchedTheme = true;
        }
    }

    AppConfig snapshotForSave() const {
        prepareForSave();
        return *this;
    }

    bool save() const;

    static constexpr const char* kSafeTheme = "Default Dark";
    static constexpr const char* kConfigDir  = "sdmc:/config/OmniLaunch";
    static constexpr const char* kConfigPath = "sdmc:/config/OmniLaunch/config.json";
    // The copy that was current before the last save. Read only when
    // config.json is missing or does not parse.
    static constexpr const char* kBackupPath = "sdmc:/config/OmniLaunch/config.json.bak";

private:
    bool m_safe = false;
    std::string m_savedTheme;
    std::string m_savedSound;
    bool m_savedMusic = true;
    bool m_savedCustomBgm = false;
    // A field the player changed away from its safe-mode override stays theirs for
    // the rest of the run, even if they later set it back to the override value.
    mutable bool m_touchedTheme = false;
    mutable bool m_touchedSound = false;
    mutable bool m_touchedMusic = false;
    mutable bool m_touchedBgm = false;
};
