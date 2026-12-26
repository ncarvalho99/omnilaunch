#pragma once
#include <unordered_set>
#include <nxui/Activity.hpp>
#include <nxui/Application.hpp>
#include <nxui/core/Font.hpp>
#include <nxui/core/Texture.hpp>
#include <nxui/core/I18n.hpp>
#include <nxui/Theme.hpp>
#include "widgets/IconGrid.hpp"
#include "core/GridModel.hpp"
#include "core/MetroArtworkTrigger.hpp"
#include "core/GameArtworkRequests.hpp"
#include "home/HomeCore.hpp"
#include "widgets/SelectionCursor.hpp"
#include "widgets/WaraWaraBackground.hpp"
#include "widgets/GameArtworkBackdrop.hpp"
#include "widgets/DateTimeWidget.hpp"
#include "widgets/BatteryWidget.hpp"
#include "widgets/TitlePillWidget.hpp"
#include "core/AudioManager.hpp"
#include "core/AccessibilityManager.hpp"
#include "widgets/LaunchAnimation.hpp"
#include "widgets/OverlayDialog.hpp"
#include "widgets/QuickSettingsOverlay.hpp"
#include "widgets/ContextMenu.hpp"
#include "discord/DiscordPanel.hpp"
#include "widgets/NotificationBell.hpp"
#include "widgets/NotificationPanel.hpp"
#include "widgets/ProfileCarouselScreen.hpp"
#include "settings/ListDetailScreen.hpp"
#include "news/NewsStore.hpp"
#include "widgets/SocialScreen.hpp"
#include "widgets/ProgressDialog.hpp"
#include "widgets/LockScreen.hpp"
#include "widgets/AppletButton.hpp"
#include "widgets/PageIndicator.hpp"
#include "widgets/UserAvatarButton.hpp"
#include "widgets/FolderBackdrop.hpp"
#include "widgets/SteamGridDbBackdrop.hpp"
#include "widgets/FolderZoom.hpp"
#include "steamgriddb/SteamGridDbManager.hpp"
#include "steamgriddb/ArtworkCache.hpp"
#include "steamgriddb/ArtworkPublicationGate.hpp"
#include "steamgriddb/SteamGridDbPairing.hpp"
#include "settings/SettingsScreen.hpp"
#include "settings/GameOptionsScreen.hpp"
#include "settings/SteamGridDbPickerScreen.hpp"
#include "settings/PlatformPickerScreen.hpp"
#include "settings/FolderOptionsScreen.hpp"
#include "settings/AutoThemeScreen.hpp"
#include "settings/ControllerTestScreen.hpp"
#include "settings/TextEntryScreen.hpp"
#include "themeshop/ThemeShopScreen.hpp"
#include "gallery/GameGalleryScreen.hpp"
#include "details/GameDetailsScreen.hpp"
#include "details/DossierChildNavigation.hpp"
#include "update/UpdateClient.hpp"
#include "mods/GameModsScreen.hpp"
#include "artwork/GameArtworkScreen.hpp"
#include "cheats/GameCheatsScreen.hpp"
#include "activity/ActivityLogScreen.hpp"
#include "activity/ActivityLogManager.hpp"
#include "widgets/MediaCenterButton.hpp"
#include "widgets/BrowserButton.hpp"
#include "home/AppFetch.hpp"
#include "widgets/PowerButton.hpp"
#include "media/MusicPlayerOverlay.hpp"
#include "gallery/GameArtworkStore.hpp"
#include "core/Config.hpp"
#include "core/FolderStore.hpp"
#include "core/WidgetStore.hpp"
#include "core/ThemePreset.hpp"
#include "core/LeaveFrameCache.hpp"
#include "core/ThemeStartupDeferral.hpp"
#include "sidebar/SidebarManager.hpp"
#include "launcher/AppletLauncher.hpp"
#include "launcher/AppListLoader.hpp"
#include "launcher/IconStreamer.hpp"
#include "core/SystemMessages.hpp"
#include "navigation/MenuNavigator.hpp"
#include "services/ClockService.hpp"
#include "services/AutoThemeService.hpp"
#ifdef SWITCHU_DEBUG_UI
#include "debug/DebugImGuiOverlay.hpp"
#endif
#include <nxui/widgets/Background.hpp>
#include <nxui/widgets/Box.hpp>
#include <nxui/widgets/GlassPanel.hpp>
#include <nxui/widgets/Label.hpp>
#include <cstdint>
#include <memory>
#include <vector>
#include <chrono>
#include <mutex>
#include <atomic>
#include <future>
#include <utility>
#include <functional>
#include <unordered_map>
#include <switch.h>
#ifdef SWITCHU_MENU
#include <switchu/smi_protocol.hpp>
#endif


#ifdef SWITCHU_HOMEBREW
static constexpr const char* SD_ASSETS = "romfs:";
#else
static constexpr const char* SD_ASSETS = "sdmc:/switch/OmniLaunch";
#endif

class WiiUMenuApp : public nxui::Activity {
public:
    explicit WiiUMenuApp(home::HomeCore& core);
    ~WiiUMenuApp();

    void setTutorialStartupFade(bool enabled);
    void setStartupConfig(const AppConfig& config);

#ifdef SWITCHU_MENU
    void setStartupStatus(const switchu::smi::SystemStatus& status);
    void setMenuMainTrace(uint64_t tick, uint32_t core);
#endif

    bool onCreate() override;
    void onDestroy() override;
    void onUpdate(float dt) override;
    void onRender(nxui::Renderer& ren) override;
    bool presentInitialFrame(nxui::Renderer& ren) override;
    void onAfterPresent(nxui::Renderer& ren) override;

    nxui::Widget* focusRoot() override;

private:
    home::HomeCore& m_homeCore;

    struct GridLayoutMetrics {
        float cellW = 150.f;
        float cellH = 150.f;
        float padX = 20.f;
        float padY = 16.f;
    };

    void loadResources();
    void loadStaticTextures();
    void ensureXmbTextures();
    void applyIconPack(const std::string& packId);
    void pumpIconPackApply();
    // applyIconPack waiting for its files to be decoded on a worker.
    bool m_iconPackApplyPending = false;
    std::vector<std::string> m_iconPackPaths;
    std::string m_iconPackCustomBase;
    std::chrono::steady_clock::time_point m_iconPackApplyStart{};
    void ensureMetroTextures();
    void ensureClockFont();
    void setupLockScreen();
    GridLayoutMetrics computeGridLayoutMetrics() const;
    // applyIconScale=false for folder grids: their panel has a fixed size.
    GridLayoutMetrics computeGridLayoutMetrics(int columns, int rows, bool applyIconScale = true) const;
    std::pair<int, int> folderGridDimensions(std::uint32_t folderId) const;
    void reflowHomeGrid();
    void buildGrid();
    void applyGlassSharpness(float sharpness);
    // Theme Shop > OmniLaunch overrides (solid windows, corner roundness, text
    // colour). Pushes the renderer-wide part to nxui::Appearance and writes the
    // text colour over m_theme; `recolor` reruns applyTheme() for the widgets.
    void applyAppearanceOverrides(bool recolor);
    void overrideThemeText();
    bool m_appearanceRecolorPending = false;
    // The + menu on a focused icon: what the stock home menu offers, minus
    // the entries that would need a daemon round trip to answer.
    // Cycles hand-made order, A-Z, most recently opened, most played. The hint
    // bar shows which one is in force rather than just naming the button.
    void cycleSortMode();
    std::string sortModeLabel() const;
    // Play time for sort mode 4 and its badge. pdm is asked on the thread pool,
    // in one batch; the sort comparator and the icons only ever read the cache
    // in m_config.playtime, never pdm itself.
    void requestPlaytimeRefresh(const char* reason);
    void pollPlaytimeRefresh();
    std::string playtimeBadgeFor(const AppEntry& entry) const;
    void applyPlaytimeBadges();
    void showIconOptions();
    // Homebrew, forwarders and ports: the dossier has nothing to show for them,
    // so + offers the single action that applies.
    void showNonGameOptions(std::uint64_t titleId, const std::string& title);
    void confirmRemoveShortcut(std::uint64_t titleId, const std::string& title);
    void showGameOptionsMenu(std::uint64_t titleId, const std::string& title);
    void showGameCustomizeMenu(std::uint64_t titleId, const std::string& title);
    void showGameArtworkStatus(std::uint64_t titleId, const std::string& title);
    void showGameArtworkRestoreMenu(std::uint64_t titleId, const std::string& title);
    void restoreGameArtworkFromOptions(std::uint64_t titleId, const std::string& title,
                                       gallery::ArtworkKind kind);
    void showSoftwareInformation(std::uint64_t titleId, const std::string& title);
    void showGameGallery(std::uint64_t titleId, const std::string& title, int category = 0);
    void showGameArtworkManager(std::uint64_t titleId, const std::string& title);
    void confirmRestoreGameArtworkFromManager(std::uint64_t titleId, const std::string& title,
                                              GameGalleryClient::Category category);
    void showGameDetails(std::uint64_t titleId, const std::string& title,
                         nxui::Texture* liveCover = nullptr);
    void showGameMods(std::uint64_t titleId, const std::string& title);
    void showGameCheats(std::uint64_t titleId, const std::string& title);
    void confirmDeleteGameMod();
    void confirmGameArtwork(std::uint64_t titleId, const std::string& title,
                            GameGalleryClient::Category category,
                            GameGalleryClient::Asset asset,
                            std::shared_ptr<const std::vector<std::uint8_t>> bytes);
    void startGameArtworkSave(std::uint64_t titleId, GameGalleryClient::Category category,
                              GameGalleryClient::Asset asset,
                              std::shared_ptr<const std::vector<std::uint8_t>> bytes);
    void confirmRestoreGameArtwork(std::uint64_t titleId, const std::string& title,
                                   GameGalleryClient::Category category);
    void startGameArtworkRestore(std::uint64_t titleId, GameGalleryClient::Category category);
    void syncGameArtworkSave();
    // Shows a message on whichever artwork screen is on top (Gallery over Active artwork).
    // The only place the grid icon pool is reloaded: it detaches the dossier's borrowed cover first.
    void reloadGridIcons();
    void artworkToast(const std::string& text, float hold = 2.5f);
    void refreshGameArtworkBackdrop(std::uint64_t titleId);
    void confirmDeleteSoftware(std::uint64_t titleId, const std::string& title);
    void buildUserAvatarBar(bool loadImmediately = true);
    void loadNextUserAvatar();
    void appendAddUserButton();
    void wireUserAvatarNavigation();
    void layoutTopHud();
    void composeRootPending(std::vector<PendingApp>& apps);
    GridModel buildRootFolderModel();
    GridModel buildOpenFolderModel(std::uint32_t folderId) const;
    void applyDisplayModel(GridModel model, std::uint64_t focusId, bool animate,
                           const IconAppearOptions& appear = {});
    nxui::Rect folderTileRect(std::uint32_t folderId) const;
    void snapCursorToFocus();
    void syncEditJiggle();
    void updateGridXmbContext();
    void updateGridListContext();
    void updateGridMetroContext();
    void updateGridCardsContext();
    void applyMetroPowerButton(bool isMetro);
    void cycleCurrentMetroTileSize();
    IconGrid::GameDetailInfo getGameDetailInfo(std::uint64_t titleId, bool includeSummary = true);
    std::string getOrFetchSummary(std::uint64_t titleId);
    void triggerSummaryFetchIfNeeded(std::uint64_t titleId);
    // The streamer thinks in pages. Each view has to say which "page" it is on
    // and how many icons that page holds, and the three models answer
    // differently: the paged grid reports its real page, the carousel reports
    // the focused index with one icon per page, and XMB reports the focused
    // index of its games column. Deriving that in one place is what keeps a
    // view from silently reporting the paged-grid geometry -- which is what
    // blanked the bar's icons after returning from a game.
    struct StreamPump {
        int page = 0;
        int perPage = 1;
    };
    StreamPump gridStreamPump() const;
    void pumpIconStreamer();
    void syncPageIndicator();
    void flipPageFromEdge(int dir);
    void requestOpenFolder(std::uint32_t folderId, std::uint64_t focusTitleId = 0);
    void openCapturedFolder();
    // `animated` plays the mirrored close (icons fly back into the tile, then
    // the root grid is rebuilt); otherwise the root grid is rebuilt right away.
    void closeFolder(bool preserveEditMode = false, bool animated = false);
    void finishCloseFolder(std::uint32_t oldId, bool preserveEditMode);
    void showFolderAssignment(std::uint64_t titleId, const std::string& title);
    void assignTitleToFolder(std::uint32_t folderId, std::uint64_t titleId);
    void removeTitleFromFolder(std::uint64_t titleId);
    nxui::Rect folderPanelRect() const;
    void placeFolderHeader(const nxui::Rect& panel);
    void syncFolderHeader();
    void createFolder(int targetSlot = -1);
    void finishCreateFolder(int targetSlot, const std::string& typed);
    void showAddContextMenu(int targetSlot, const nxui::Rect& anchor);
    void showWidgetTypeMenu(int targetSlot, const nxui::Rect& anchor);
    void showWidgetSizeMenu(int targetSlot, const nxui::Rect& anchor,
                            switchu::widgets::WidgetType type);
    void showWidgetAssetMenu(int targetSlot, const nxui::Rect& anchor,
                             switchu::widgets::WidgetType type,
                             switchu::widgets::WidgetSize size);
    void showWidgetOptionsMenu(std::uint32_t widgetId, int slot,
                               const nxui::Rect& anchor);
    void createWidget(int targetSlot, switchu::widgets::WidgetType type,
                      switchu::widgets::WidgetSize size,
                      const std::string& assetRef = {});
    bool saveWidgetsOrReport(const char* operation);
    bool canPlaceWidget(int targetSlot, switchu::widgets::WidgetSize size,
                        std::uint32_t ignoringWidgetId = 0) const;
    void normalizeWidgetPlacements();
    // Cells a multi-cell tile spans hold 0 in the layout, exactly like free
    // space. These two tell them apart so nothing is dropped into a tile's
    // own footprint; see the comment on the definitions.
    std::vector<bool> layoutSpanCoverage(
        const std::vector<std::uint64_t>& slots) const;
    void claimFreeLayoutSlot(std::vector<std::uint64_t>& slots,
                             std::vector<bool>& covered,
                             std::uint64_t titleId) const;
    std::vector<std::pair<std::string, std::string>> listWidgetAssets(bool screenshotsOnly) const;
    std::string resolveWidgetAssetRef(const std::string& assetRef) const;
    void commitLaunchRecency(std::uint64_t titleId, const std::string& title);
    // Folder tiles show the icons of the titles inside them. The textures are
    // owned here, one set per folder, keyed by the member list so a membership
    // change is noticed; the icons only borrow raw pointers to them.
    struct FolderPreviewDecode {
        std::uint32_t folderId = 0;
        std::string signature;
        std::vector<IconStreamer::DecodedIcon> icons;
        std::atomic<bool> cancelled{false};
    };
    struct FolderPreviewAssets {
        std::string signature;
        std::vector<std::unique_ptr<nxui::Texture>> textures;
    };
    void syncFolderPreviews();
    std::string folderPreviewSignature(const switchu::folders::Folder& folder) const;
    std::unordered_map<std::uint32_t, FolderPreviewAssets> m_folderPreviews;
    std::shared_ptr<FolderPreviewDecode> m_folderPreviewDecode;
    std::future<void> m_folderPreviewFuture;
    std::size_t m_folderPreviewUploadStage = 0;
    // std::future is consumed by get(), so readiness cannot be re-tested
    // through it on the frames that follow.
    bool m_folderPreviewDecoded = false;
    void syncWidgetIconContent();
    void syncWidgetPageAssets();
    std::string randomScreenshotPath(std::uint32_t widgetId) const;
    std::string widgetTypeLabel(switchu::widgets::WidgetType type) const;
    std::string widgetDurationLabel(std::uint64_t seconds) const;
    void refreshRecentActivityDuration();
    void ensureRecentWidgetAssets(std::uint64_t titleId);
    void pollRecentWidgetAssets();
    void syncRecentWidgetTextures();
    void ensureGameArtwork(std::uint64_t titleId);
    // Expanded Metro tile artwork acquisition (see core/MetroArtworkTrigger.hpp).
    void evaluateMetroArtwork(std::uint64_t titleId, int spanW, int spanH,
                              switchu::menu::metro_art::Origin origin,
                              std::vector<AppEntry>& startBatch);
    void submitMetroArtwork(std::vector<AppEntry> apps);
    // The one submission path. Applies the marked-port scrape inputs
    // and hands the scraper the same live predicate, so the manual scan and the
    // Metro trigger cannot drift apart.
    bool startSteamGridDbScrapeWithInputs(std::vector<AppEntry>& apps,
                                          SteamGridDbManager::ScrapeScope scope);
    // The one path for every scrape-input edit. Runs
    // the mutation and the binding-generation bump under TitleGuard, forgets the
    // title's automatic attempt, then saves the config.
    void applyScrapeInputEdit(std::uint64_t titleId, const char* sdCommitReason,
                              const std::function<void()>& updateInput);
    void drainMetroArtwork(const SteamGridDbManager::Status& state);
    void consumeMetroArtworkResult(const SteamGridDbManager::Status& state);
    void settleMetroArtworkBeforeManualStart();
    void invalidateGameArtworkTextures(const std::vector<std::uint64_t>& ids);
    void startNextGameArtworkDecode();
    void pollGameArtworkAssets();
    void syncGameArtworkTextures(std::uint64_t titleId);
    switchu::widgets::WidgetSize gameGridSize(std::uint64_t titleId,
                                               AppLayoutMode mode) const;
    bool canPlaceGridItem(int targetSlot, switchu::widgets::WidgetSize size,
                          std::uint64_t ignoringTitleId = 0,
                          std::uint64_t alsoIgnoringTitleId = 0) const;
#ifdef SWITCHU_MENU
    void activateApplication(GlossyIcon* source, AppEntry* entry,
                             std::uint64_t titleId,
                             const std::string& launchTitle);
    void resumeSuspendedApplication(std::uint64_t titleId,
                                    const std::string& launchTitle);
#endif
    void scheduleLeaveCapture(std::function<void()> afterCapture,
                              std::uint64_t previewSuspendedTitleId = 0);
    /// Visual-only suspended outline for leave-frame capture (no focus move).
    void setSuspendedIconVisuals(std::uint64_t titleId);
    // The grid entry that stands for the suspended software. A homebrew runs
    // inside a borrowed host game, so the host's own icon is not it: the
    // Homebrew launcher tile is (0 when the grid has none).
    std::uint64_t suspendedGridId() const;
    bool gridTitleSuspended(std::uint64_t titleId) const;
    LeaveFrameSession captureLeaveSession() const;
    bool saveLeaveFrame(nxui::Renderer& ren);
    void restoreLeaveSession();
    void setLeaveMotionFrozen(bool frozen);
    void updateLeaveSplashHandoff(float dt);
    bool leaveSplashActive() const;
    void renameFolder(std::uint32_t folderId);
    void showFolderContextMenu(std::uint32_t folderId);
    void showGamePortPlatformMenu(std::uint64_t titleId, const std::string& title);
    void removeGamePort(std::uint64_t titleId, const std::string& title = {});
    bool saveFoldersOrReport(const char* operation);
    // Text entry is asynchronous: the on-screen keyboard runs for as many frames
    // as the player needs, so callers hand over what to do with the result
    // instead of waiting for a return value.
    void requestTextEntry(const std::string& title, const std::string& guide,
                          const std::string& initial, int maxLength, bool password,
                          std::function<void(const std::string&)> onAccept,
                          std::function<void()> onCancel = nullptr);
    void createTextEntry();
    std::string defaultFolderName() const;
    void editSteamGridDbApiKey();
    void typeSteamGridDbApiKey();
    void startSteamGridDbKeyPairing();
    void updateSteamGridDbKeyPairing();
    void applySteamGridDbApiKey(const std::string& key);
    void startSteamGridDbScrape(std::vector<AppEntry> targetApps = {}, SteamGridDbManager::ScrapeScope scope = SteamGridDbManager::ScrapeScope::GlobalIncremental);
    void openSteamGridDbPicker(GameOptionsScreen::ArtworkKind kind,
                                const std::string& query = std::string());
    void openImagePinSteamGridDbPicker(int targetSlot, const nxui::Rect& anchor,
                                       switchu::widgets::WidgetSize size,
                                       const std::string& query = std::string());
    void editSteamGridDbPickerQuery();
    void applySteamGridDbCandidate(const SteamGridDbManager::BrowseResult& browse,
                                    const SteamGridDbManager::Candidate& candidate);
    void applyImagePinSteamGridDbCandidate(const SteamGridDbManager::BrowseResult& browse,
                                           const SteamGridDbManager::Candidate& candidate);
    void syncSteamGridDb();
    void showFocusedSteamGridDbArtwork(bool forceReload = false);
    // Master switch plus the per-view flags (grid / single row / folders).
    bool steamGridDbArtworkAllowedHere() const;
    void syncSteamGridDbVisibility();
    int m_steamGridDbShownState = -1; // last applied allowed-state, -1 unknown
    void applyTheme();
    void applyThemeResources(const ThemePreset& preset);
    void retryPendingBackgroundImage();
    void applyThemeMusic(const std::vector<std::string>& tracks);
    // Faixas que o tema atual traz. O preset de som carrega em outra thread e
    // chegava depois, sobrescrevendo o que o tema tinha posto -- entao quem
    // carrega o preset precisa saber que nao deve tocar na musica.
    std::vector<std::string>& m_themeMusicTracks;
    std::vector<TrackInfo>& m_customBgmTracks;
    void applyUiLanguage();
    void rebuildThemeFromColors();
    ThemePreset buildEffectiveThemePreset();
    std::string resolveThemeAssetPath(const ThemePreset& preset, const std::string& rawPath) const;
    ThemePreset* findPresetPtr(const std::string& name);
    void deletePreset(const std::string& presetId);
    void startSoftwareDeletion(uint64_t titleId, const std::string& title,
                               bool closeGameOptionsOnSuccess,
                               bool removeSdFiles = true);
    void syncSoftwareDeletion();
    void updateCursor();
    struct ActionHint {
        std::string icon;
        std::string label;
    };
    std::vector<ActionHint> buildActionHints();
    struct HintCapsule {
        std::string icon;
        std::string label;
        std::string outgoing;
        float width = 0.f;
        float widthFrom = 0.f, widthTo = 0.f;
        float widthT = 1.f;
        float swapT = 1.f;
    };
    std::vector<HintCapsule> m_hintCapsules;
    void syncHintCapsules(float dt);
    float hintCapsuleWidth(const std::string& icon, const std::string& label);
    void renderActionHintBar(nxui::Renderer& ren);
    void renderActionHintPanel(nxui::Renderer& ren);
    void renderPageArrows(nxui::Renderer& ren);
    bool pagingAvailable();
    int  dynamicLineNeighbour(int dir) const;
    int   m_lineRepeatDir = 0;
    float m_lineRepeatTimer = 0.f;
    bool stepDynamicLine(int dir);
    int  listNeighbour(int dir) const;
    int   m_listRepeatDir = 0;
    float m_listRepeatTimer = 0.f;
    bool stepList(int dir);
    bool jumpList(int dir);
    struct PageArrowAnim {
        float show = 0.f;
        float press = 0.f;
    };
    PageArrowAnim m_arrowAnimLeft, m_arrowAnimRight;
    bool m_touchArrowLeft = false, m_touchArrowRight = false;
    nxui::Rect pageArrowRect(bool left);
    void kickPageArrow(int dir);
    bool flipPage(int dir);
    bool addPageAvailable();
    void createFolderPage();
    void createHomePage();
    bool deletePageAvailable();
    void deleteFolderPage();
    void deleteHomePage();
    float m_addPageHold = 0.f;
    bool m_addPageMode = false;
    bool m_addPageTouchHold = false;
    bool m_addPageTriggered = false;
    float m_deletePageHold = 0.f;
    bool m_deletePageMode = false;
    bool m_deletePageTouchHold = false;
    bool m_deletePageTriggered = false;
    bool m_zlQuickFlipArmed = false;
    float m_zlQuickFlipHeld = 0.f;
    int findTitleIndex(uint64_t titleId) const;
    bool focusTitle(uint64_t titleId);
    // Devolve o seletor para a grade quando não há um título específico para
    // focar. Usado ao voltar pelo HOME.
    bool focusGridSelection();
    void markSuspendedIcon(uint64_t titleId);
    // Overlays created at startup sit below the dossier, gallery and mods
    // screens, which are built on demand and appended after them. One of those
    // early overlays then takes focus without being drawn, and the grid looks
    // frozen under a menu nobody can see. Anything shown on top must be moved
    // to the end of the layer first; this is the one place that does it.
    void raiseOverlay(const std::shared_ptr<nxui::Widget>& overlay);
    // Asks GitHub for the newest release at most once a day, then offers it.
    void startUpdateCheck(bool forced);
    void syncUpdateCheck();
    void offerUpdate(const update::UpdateClient::Release& release, bool automatic);
    void startUpdateDownload(const update::UpdateClient::Release& release);
    void syncUpdateDownload();
    void publishUpdateState();
    void showReleaseNotes();
    void closeActiveOverlays(bool preserveDialog = false);
    void handleTouch();
    std::shared_ptr<GlossyIcon> makeIcon(const AppEntry& entry);
    nxui::Texture* folderCoverTexture(std::uint64_t titleId);
    void applyFolderCoversToIcons();
    void openDiscordPanel();
    void ensureDiscordPanel();
    void wireFocusCallback();
    void wireGlobalActions();
    void toggleAccessibilitySpeech();
    bool handleAccessibilityToggleCombo();
    bool handleFrameDumpShortcut();
    void syncFrameDumpCapture();
#ifdef SWITCHU_MENU
    void checkNewGameSteamGridDbPrompt();
    void promptSteamGridDbForGame(std::uint64_t titleId, const std::string& title);
    std::string resolveAppTitle(std::uint64_t titleId, const std::string& currentTitle);
    void pollAutoNtpSync(float dt);
#endif
    void handleSortShortcutRelease(float dt);
    void handleZlShortcutRelease(float dt);
    // Longer than a deliberate tap, far shorter than the hold used to reach
    // Sphaira, so the two gestures never get confused for one another.
    static constexpr float kSortShortcutTapSeconds = 0.35f;
    bool isCurrentFocusableWidget(nxui::Widget* w) const;
    std::string accessibilityPositionFor(nxui::Widget* w) const;
    void createSettings();
    void createQuickSettings();
    void openQuickSettings();
    void closeQuickSettings();
    void createActivityLog();
    void openActivityLog(std::uint64_t initialTitleId = 0);
    void closeActivityLog();
    void createThemeShop();
    void createGameOptions();
    void createFolderOptions();
    void createAutoThemeScreen();
    void openAutoThemeSettings();
    void refreshAutoThemeSummary();
    void pushGeoDisplayToScreen();
    void createControllerTest();
    void createGameGallery();
    void createGameDetails();
    void toggleMediaCenter();
    // BrowseNX beside the music button: first press downloads it (progress
    // dialog with Cancel), later presses open it.
    void openBrowser();
    void syncBrowserFetch();
    home::AppFetch m_browserFetch;
    bool m_browserOpenWhenReady = false;
    // F4 launcher tiles (WiiUMenuAppLaunchers.cpp): the Cards Homebrew page and
    // Nintendo tiles in Classic, shown in a list screen opened from a tile.
    void openHomebrewLauncher();
    void openSystemLauncher();
    void ensureLauncherScreen();
    void openSystemApplet(int tile);
    void launchHomebrewNro(const std::string& path, const std::string& title);
    void showHomebrewLaunchFailed();
    void showSuspendedCloseDialog();
    void showHomebrewEntryOptions(const std::string& path, const std::string& title,
                                  const std::string& version);
    void startLauncherHomebrewScan();
    void startLauncherHomebrewJob(bool install, std::vector<std::string> paths);
    void stopLauncherHomebrewJob();
    void fetchLauncherApp(const std::string& url, const std::string& dest, const std::string& name);
    void syncLauncherWork();
    struct LauncherHbScan;
    struct LauncherHbJob;
    std::shared_ptr<ListDetailScreen> m_launcherScreen;
    std::shared_ptr<LauncherHbScan> m_launcherScan;
    std::future<void> m_launcherScanFuture;
    std::shared_ptr<LauncherHbJob> m_launcherHbJob;
    std::future<void> m_launcherHbFuture;
    home::AppFetch m_launcherFetch;
    bool m_launcherShowsHomebrew = false;
    void syncMediaCenterState();
    void reloadThemePresets(bool forceFullScan = false);
    // rescanPresets=false reuses the preset list when a full scan already ran
    // (opening the shop); installs, deletes and applies keep the full rescan.
    void refreshThemeShopState(bool rescanPresets = true);
    ThemeShopScreen::SharedPrefs sharedPrefsState() const;
    bool m_presetsFullyScanned = false;
    std::vector<ThemeShopScreen::ThemeShopEntry> buildThemeShopEntries();
    void startThemePackageTransfer(const ThemeCatalogClient::Entry& entry, bool installMode);
    void syncThemePackageTransfer();
    void cancelThemePackageTransfer(const char* reason);
    void activateThemePreset(ThemePreset* preset, bool applyBundledSound);
    // False when the preset's video wallpaper cannot be played on this console
    // (codec, resolution, frame rate, unreadable file). `reason` is human-readable.
    bool themeWallpaperPlayable(const ThemePreset& preset, std::string& reason) const;
    void showThemeRejectedDialog(const ThemePreset& preset, const std::string& reason);
    void applyAutoThemeConfig();
    void evaluateAutoTheme(bool force);
    void maybeFetchGeoLocation();
    void pollGeoLocationFetch();
    std::string resolveSoundPresetId(const std::string& preset) const;
    void finishAudioLoad(bool wait);
    void changeSoundPreset(const std::string& preset);
    std::vector<TrackInfo> scanCustomBgmTracks();
    void reloadMusicTracks();
    void loadMenuLayout();
    void saveMenuLayout();
    void quiesceWritersForPowerAction();
    void queueConfigSave();
    void saveConfigSync(const char* why = nullptr);
    void applyMenuLayoutToPending(std::vector<PendingApp>& apps);
    void startEditGhost(GlossyIcon* sourceIcon);
    nxui::Texture* adoptEditGhostTexture(GlossyIcon* sourceIcon);
    void detachEditSourceIcon();
    void reattachEditSourceIcon();
    void stopEditGhost();
    void updateEditGhost(float dt);
    // Re-anchor move-mode placement after the grid model changes (folder
    // open/close, rebuild). preferEmptySlot is used when dropping into a
    // folder so the cursor starts on a free cell instead of a stale root index.
    void syncEditPlacementAfterModelChange(bool preferEmptySlot);
    bool commitEditModePlacement();
    bool activateEditModeTarget();
    bool moveFocusedIcon(nxui::FocusDirection dir);
    void enterEditMode();
    void exitEditMode();
    void bindEditActions(GlossyIcon* icon);
    void unbindEditActions();
    bool isEditableIcon(nxui::Widget* w) const;
    void announceFocusedWidget(nxui::Widget* w);
    std::string accessibilityContextFor(nxui::Widget* w) const;
    std::string accessibilityActionsFor(nxui::Widget* w) const;

    void toggleAppLayoutMode();
    void setAppLayoutMode(AppLayoutMode mode);
    void configureDynamicLineNavigation();
    AppLayoutMode appLayoutMode() const { return m_appLayoutMode; }
    // DynamicLine, Flow, Shelf, Deck, and Cover are presentations of one carousel model: a
    // single wrapping row, ring icon streaming, no paging, and reordering by
    // visible row order. Behaviour common to all carousel views must test this
    // rather than DynamicLine alone.
    bool isCarouselLayout() const {
        return m_appLayoutMode == AppLayoutMode::DynamicLine
            || m_appLayoutMode == AppLayoutMode::Flow
            || m_appLayoutMode == AppLayoutMode::Shelf
            || m_appLayoutMode == AppLayoutMode::Deck
            || m_appLayoutMode == AppLayoutMode::Cover
            || m_appLayoutMode == AppLayoutMode::Cards;
    }
    bool isCardsLayout() const {
        return m_appLayoutMode == AppLayoutMode::Cards;
    }
    bool isXmbLayout() const {
        return m_appLayoutMode == AppLayoutMode::Xmb;
    }
    bool isListLayout() const {
        return m_appLayoutMode == AppLayoutMode::List;
    }
    bool isMetroLayout() const {
        return m_appLayoutMode == AppLayoutMode::Metro;
    }

#ifdef SWITCHU_MENU
    void refreshAppList();
    void finalizeRefresh();
    void handleSystemAction(SysAction a);
    void showGameContextMenu(GlossyIcon* icon);
#endif

    nxui::Font  m_fontNormal;
    nxui::Font  m_fontSmall;
    nxui::Font  m_fontIcons;
    // The lock screen clock, rasterised at the size it is drawn. Scaling
    // the 24pt face up to it showed every pixel of the smaller bitmap.
    nxui::Font  m_fontClock;

    GridModel    m_model;
    nxui::Theme  m_theme;
    switchu::services::ClockService m_clockService;
    switchu::services::AutoThemeService m_autoTheme;
    float                    m_autoThemeCheckTimer = 0.f;

    struct GeoFetchResult {
        bool ok = false;
        double lat = 0.0;
        double lon = 0.0;
        std::string city;
    };
    std::future<void>        m_geoFetchFuture;
    std::shared_ptr<GeoFetchResult> m_geoFetchResult;
    bool                     m_geoFetchInFlight = false;

    // Drawn last and outside the widget tree: while it is up focusRoot()
    // hands back nothing, so no widget can be navigated or activated
    // behind it, and it reads its own presses straight from the pad.
    LockScreen   m_lockScreen;
    // One rendered black frame must precede disabled rendering; otherwise the
    // prior menu image remains scanned out while the GPU is idle.
    bool         m_lockScreenLowPowerPrimed = false;
    // Counts up to the next re-read of the console's own sleep plan.
    float        m_sleepPlanTimer = 0.f;

    std::string              m_activePresetName = "Default Dark";
    ThemeColorSet            m_activeColors;
    nxui::ThemeMode          m_activeMode = nxui::ThemeMode::Light;
    std::vector<ThemePreset> m_allPresets;
    ThemePreset              m_effectivePreset;

    std::shared_ptr<WaraWaraBackground> m_background;
    std::shared_ptr<GameArtworkBackdrop> m_gameArtworkBackdrop;
    std::shared_ptr<IconGrid>          m_grid;
    std::shared_ptr<SelectionCursor>   m_cursor;
    std::shared_ptr<SelectionCursor>   m_pointerCursor;
    std::shared_ptr<DateTimeWidget>    m_clock;
    std::shared_ptr<BatteryWidget>     m_battery;
    std::shared_ptr<TitlePillWidget>   m_titlePill;
    std::shared_ptr<PageIndicator>     m_pageIndicator;
    std::shared_ptr<LaunchAnimation>   m_launchAnim;
    std::shared_ptr<OverlayDialog>     m_userSelect;
    std::shared_ptr<OverlayDialog>     m_dialog;
    std::shared_ptr<QuickSettingsOverlay> m_quickSettings;
    std::shared_ptr<discord::DiscordPanel> m_discordPanel;
    std::shared_ptr<NotificationBell>      m_bell;
    std::shared_ptr<NotificationPanel>     m_notifPanel;
    std::shared_ptr<ProfileCarouselScreen> m_profileCarousel;
    std::shared_ptr<ListDetailScreen>      m_newsScreen;
    struct NewsLoadState {
        std::mutex mu;
        bool ready = false;
        std::vector<news::NewsArticle> articles;
        std::set<std::string> readIds;
        bool failed = false;
    };
    std::shared_ptr<NewsLoadState> m_newsLoadState;
    std::future<void>              m_newsLoadFuture;
    void syncNewsLoad();
    std::shared_ptr<SocialScreen>          m_social;

    void openNotifications();
    void openProfileCarousel();
    void openNews();
    void openFriends(AccountUid forUser = {});
    std::shared_ptr<ContextMenu>       m_contextMenu;
    std::shared_ptr<ProgressDialog>    m_progressDialog;
    bool                               m_nextendoDownloadingActive = false;
    std::shared_ptr<SettingsScreen>    m_settings;
    std::shared_ptr<ThemeShopScreen>   m_themeShop;
    std::shared_ptr<GameGalleryScreen> m_gameGallery;
    std::shared_ptr<GameDetailsScreen> m_gameDetails;
    std::shared_ptr<GameModsScreen>    m_gameMods;
    std::shared_ptr<GameArtworkScreen> m_artworkScreen;
    std::shared_ptr<GameCheatsScreen>  m_gameCheats;
    std::shared_ptr<GameOptionsScreen> m_gameOptions;
    std::shared_ptr<SteamGridDbPickerScreen> m_steamGridDbPicker;
    std::shared_ptr<PlatformPickerScreen> m_platformPicker;
    std::uint64_t m_platformPickerTitleId = 0;
    std::string m_platformPickerTitle;
    std::string m_platformPickerPendingSearchTitle;
    std::shared_ptr<FolderOptionsScreen> m_folderOptions;
    std::shared_ptr<AutoThemeScreen>   m_autoThemeScreen;
    std::shared_ptr<ControllerTestScreen> m_controllerTest;
    std::shared_ptr<TextEntryScreen>      m_textEntry;
    std::shared_ptr<ActivityLogScreen>    m_activityLog;
    switchu::activity::ActivityLogManager m_activityLogManager;
    std::shared_ptr<nxui::Box>                       m_topCenterCluster;
    std::shared_ptr<widgets::MediaCenterButton>      m_mediaCenterButton;
    std::shared_ptr<widgets::BrowserButton>          m_browserButton;
    std::shared_ptr<widgets::PowerButton>            m_powerButton;
    std::function<void()>                            m_showPowerDialog;
    std::shared_ptr<media::MusicPlayerOverlay>       m_mediaCenterScreen; // the shared music player
    nxui::Widget* m_activityLogReturnFocus = nullptr;
    nxui::Widget* m_mediaCenterReturnFocus = nullptr;

    nxui::Texture m_gameCardTex;
    nxui::Texture m_usbBadgeTex;
    nxui::Texture m_arrowTexLeft;
    nxui::Texture m_arrowTexRight;
    nxui::Texture m_batteryConsoleTex;
    nxui::Texture m_batteryJoyconLeftTex;
    nxui::Texture m_batteryJoyconRightTex;
    nxui::Texture m_batteryControllerTex;
    // XMB needs artwork the sidebar does not carry: the bar shows a Media, a
    // Network and a Homebrew category that have no sidebar button to borrow an
    // icon from. Without these every one of those rows fell back to the
    // settings gear or the album icon, so a whole category rendered as repeats
    // of one picture. Loaded once with the other static textures; any that is
    // missing from romfs stays invalid and the existing fallback still applies.
    nxui::Texture m_xmbAlbumTex;
    nxui::Texture m_xmbSettingsTex;
    nxui::Texture m_xmbControllersTex;
    nxui::Texture m_xmbPowerTex;
    nxui::Texture m_xmbThemesTex;
    nxui::Texture m_xmbMiiTex;
    nxui::Texture m_xmbMediaCenterTex;
    nxui::Texture m_xmbNetworkTex;
    nxui::Texture m_xmbBrowserTex;
    nxui::Texture m_xmbHomebrewTex;
    unsigned m_xmbIconGen = 0;
    nxui::Texture m_metroThemesTex;
    nxui::Texture m_metroControllersTex;
    nxui::Texture m_metroAlbumTex;
    nxui::Texture m_metroMusicTex;
    nxui::Texture m_metroSettingsTex;
    nxui::Texture m_metroHomebrewTex;
    nxui::AnimatedFloat m_arrowCenterY;
    bool m_arrowCenterInit = false;

    std::shared_ptr<nxui::Box> m_bgLayer;
    std::shared_ptr<nxui::Box> m_contentLayer;
    std::shared_ptr<nxui::Box> m_overlayLayer;
    std::shared_ptr<nxui::Box> m_topHud;
    std::shared_ptr<nxui::Box> m_leftSidebar;
    std::shared_ptr<nxui::Box> m_rightSidebar;
    std::shared_ptr<nxui::Box> m_userAvatarBar;
    std::shared_ptr<FolderBackdrop> m_folderBackdrop;
    std::shared_ptr<SteamGridDbBackdrop> m_steamGridDbBackdrop;
    std::shared_ptr<FolderZoom>     m_folderZoom;
    nxui::Rect                      m_folderZoomOriginRect{};
    std::shared_ptr<nxui::GlassPanel> m_folderHeader;
    std::shared_ptr<nxui::Label> m_folderHeaderLabel;
    nxui::AnimatedFloat m_folderHeaderAnim{0.f};
    nxui::Rect m_folderHeaderRest{410.f, 78.f, 460.f, 58.f};
    // The top bar shows one account: the default profile when one is set,
    // else the first. m_userAvatarButtons holds that one (what the bar,
    // navigation and layout see); m_allUserAvatars holds every account for the
    // profile carousel and the Social screen.
    std::vector<std::shared_ptr<UserAvatarButton>> m_userAvatarButtons;
    std::vector<std::shared_ptr<UserAvatarButton>> m_allUserAvatars;
    void refreshShownUserAvatar();

    AudioManager& m_audio;
    AccessibilityManager& m_accessibility;
    std::future<void>&   m_audioFuture;
    // The config save runs on the thread pool. A power request has to wait on
    // it: the corruption is intermittent at roughly one reboot in three, which
    // is what losing a race with an in-flight write looks like.
    std::future<void>    m_configSaveFuture;
    std::atomic<std::uint64_t> m_configSaveGen{0};
    std::future<void>    m_themeDeleteFuture;
    // The batch itself is HomeCore's (HomePlaytime); the frontend keeps only
    // when to ask and how to re-sort.
    bool                 m_playtimeRefreshQueued = false;
    bool                 m_playtimeResortPending = false;
    bool&                m_audioStarted;
    bool                 m_musicFadeActive = false;
#ifdef SWITCHU_MENU
    uint64_t             m_transitionOriginTick = 0;
    switchu::smi::MenuTransitionReason m_transitionReason = switchu::smi::MenuTransitionReason::Unknown;
    // Boot-guard safe mode, from the daemon's start status. The overrides are
    // applied to m_config in memory only (see AppConfig::enterSafeMode).
    bool                 m_safeModeRequested = false;
    bool                 m_safeModeNotice = false;
    int                  m_safeModeNoticeFrames = 0;
    uint64_t             m_menuMainTick = 0;
    uint32_t             m_menuMainCore = 0;
#endif
    std::vector<std::string>& m_availablePresets;
    bool&                m_presetChangePending;
    std::string&         m_loadedSoundPreset;
    std::string&         m_pendingSoundPreset;

    struct ThemePackageTransferShared {
        std::mutex mutex;
        ThemeTransferState state;
        std::string themeId;
        bool installMode = false;
        std::string destinationPath;
        std::uint64_t revision = 0;
        std::atomic<bool> cancel{false}; // Cancel button or HOME
    };

    struct GameArtworkSaveShared {
        std::mutex mutex;
        gallery::ArtworkSaveResult result;
    };
    struct SteamGridDbApplyProgressShared {
        std::mutex mutex;
        std::string message;
        float progress01 = 0.f;
        std::uint64_t revision = 0;
    };

    nxui::ThreadPool& m_threadPool;
    SidebarManager   m_sidebar;
    SidebarManager::Actions m_sidebarActions;
    void rebuildSidebar();
    AppletLauncher&  m_launcher;
    AppListLoader&  m_appLoader; // HomeCore-owned catalogue loader (C5c)
    IconStreamer    m_iconStreamer;
    SystemMessages  m_sysMsg;
#ifdef SWITCHU_MENU
    // Signalled by AM while daemon notifications wait in the interactive
    // in-data queue; checking it is a kernel wait, not an IPC to AM.
    Event m_notifyEvent{};
    bool  m_notifyEventOk = false;
#endif
    switchu::navigation::MenuNavigator m_navigator;

    bool m_showDebugOverlay  = false;
#ifdef SWITCHU_DEBUG_UI
    std::unique_ptr<DebugImGuiOverlay> m_debugOverlay;
#endif
    bool m_showWireframe     = false;
    bool m_editMode          = false;
    int  m_editSourceIndex   = -1;
    int  m_editTargetIndex   = -1;
    int  m_editOriginRootSlot = -1;
    int  m_editOriginFolderIndex = -1;
    std::uint32_t m_editOriginFolderId = 0;
    std::uint64_t m_editHeldTitleId = 0;
    std::string m_editHeldTitle;
    GlossyIcon* m_editBoundIcon = nullptr;
    GlossyIcon* m_editSourceIcon = nullptr;
    std::shared_ptr<GlossyIcon> m_editGhostIcon;
    std::unique_ptr<nxui::Texture> m_editGhostTexture;
    nxui::Rect m_editGhostTargetRect {0.f, 0.f, 0.f, 0.f};
    nxui::AnimatedRect m_editGhostRect;
    bool m_editGhostRectInit = false;
    float m_editGhostPulse = 0.f;
    std::vector<uint64_t> m_layoutSlots;
    // The A-Z / Recent / Favorites / Most played grid as shown (empty when the
    // personal layout is shown). Move mode adopts it as My order.
    std::vector<uint64_t> m_lastProjectedSlots;
    std::unordered_map<std::uint64_t, switchu::widgets::WidgetSize> m_gameSizes;
    bool m_layoutDirty = false;
    std::unordered_map<std::uint64_t, std::unique_ptr<nxui::Texture>> m_folderCoverCache;
    switchu::folders::FolderStore m_folderStore;
    switchu::widgets::WidgetStore m_widgetStore;
    std::uint64_t m_recentWidgetAssetTitleId = 0;
    std::uint64_t m_recentWidgetLoadedTitleId = 0;
    std::unique_ptr<nxui::Texture> m_recentWidgetHero;
    std::unique_ptr<nxui::Texture> m_recentWidgetLogo;
    std::unique_ptr<nxui::Texture> m_recentWidgetIcon;
    struct RecentWidgetAssetDecodeState {
        std::uint64_t titleId = 0;
        // Binding generation captured when the job was submitted. The sidecar for
        // these pixels is published only while the title still carries it, the same protocol the Metro decode uses.
        std::uint64_t bindingGeneration = 0;
        steamgriddb::artwork::DecodedImage hero;
        steamgriddb::artwork::DecodedImage logo;
        IconStreamer::DecodedIcon icon;
        // Serializes cancel with publication for this job.
        // The gate takes TitleGuard then its mutex, re-checks cancellation and
        // the binding generation, and publishes under both. Cancel takes only
        // the gate mutex, so after it returns this job cannot publish.
        steamgriddb::artwork::ArtworkPublicationGate publicationGate;
        std::int64_t elapsedMs = 0;
    };
    std::shared_ptr<RecentWidgetAssetDecodeState> m_recentWidgetAssetDecode;
    std::shared_ptr<RecentWidgetAssetDecodeState> m_recentWidgetAssetReady;
    std::future<void> m_recentWidgetAssetFuture;
    int m_recentWidgetAssetUploadStage = 0;
    struct GameArtworkTextures {
        std::unique_ptr<nxui::Texture> hero;
        std::unique_ptr<nxui::Texture> logo;
        std::unique_ptr<nxui::Texture> icon;
    };
    std::unordered_map<std::uint64_t, GameArtworkTextures> m_gameArtwork;
    struct GameArtworkDecodeState {
        std::uint64_t titleId = 0;
        // Binding generation captured when the job was submitted. The sidecar for
        // these pixels is published only while the title still carries it.
        std::uint64_t bindingGeneration = 0;
        steamgriddb::artwork::DecodedImage hero;
        steamgriddb::artwork::DecodedImage logo;
        steamgriddb::artwork::DecodedImage icon;
        // Serializes cancel with publication for this job.
        // Lock order is TitleGuard then the gate mutex; the UI takes only the
        // gate mutex, so no cycle exists and after a cancel returns no
        // publication can start or continue.
        steamgriddb::artwork::ArtworkPublicationGate publicationGate;
        std::int64_t elapsedMs = 0;
    };
    std::vector<std::uint64_t> m_gameArtworkDecodeQueue;
    // Requests made while the title's decode was already cancelled: the
    // title is decoded again once that decode ends.
    switchu::menu::game_art::RequestLedger m_gameArtworkRequests;
    // Titles the current scrape run already published and handled.
    switchu::menu::game_art::RunPublications m_artworkRun;
    // Bounded per-title retry budget after a decode exception.
    switchu::menu::game_art::DecodeBackoff m_gameArtworkBackoff;
    // Monotonic frame clock for the backoff; incremented once in onUpdate.
    std::uint64_t m_artworkFrame = 0;
    std::shared_ptr<GameArtworkDecodeState> m_gameArtworkDecode;
    std::shared_ptr<GameArtworkDecodeState> m_gameArtworkReady;
    std::future<void> m_gameArtworkFuture;
    GameArtworkTextures m_gameArtworkUploadTextures;
    int m_gameArtworkUploadStage = 0;
    struct RetainedImagePin {
        std::string assetRef;
        std::string assetPath;
        std::shared_ptr<GlossyIcon> icon;
    };
    std::unordered_map<std::uint64_t, RetainedImagePin> m_retainedImagePins;
    int m_widgetAssetPage = -1;
    bool m_widgetAssetsWereSliding = false;
    std::vector<std::uint8_t> m_widgetAssetCurrentScratch;
    std::vector<std::uint8_t> m_widgetAssetKeepScratch;
    int m_consoleBatteryPercent = 0;
    bool m_consoleBatteryCharging = false;
    std::vector<AppEntry> m_allApps;
    std::uint32_t m_openFolderId = 0;
    std::uint32_t m_requestedFolderId = 0;
    std::uint64_t m_folderOpenFocusTitleId = 0;
    bool m_folderCaptureRequested = false;
    bool m_folderCaptureReady = false;
    bool m_folderClosing = false;
    bool m_folderOriginStale = false;
    bool m_gridSliding = false;
    // Frames the log stays unbuffered for after the run loop starts, so a hang
    // in early-frame work (deferred asset uploads, frame one) still reaches the
    // SD card. Kept short: each unbuffered line is a synchronous card write and
    // commit on the render thread, and 300 frames of them caused stutter.
    static constexpr int kLogImmediateFrames = 3;
    int m_logImmediateFrames = kLogImmediateFrames;
    float m_perfAccumDt = 0.f;
    int   m_perfFrames = 0;
    float m_perfWorstDt = 0.f;
    bool  m_probeSceneHidden = false;

    // Vale so para a amostragem de memoria: a loja de temas e onde o menu saiu
    // duas vezes sem deixar rastro, e medir o tempo todo encheria o log.
    bool  inThemeShopForMemorySampling() const;
    float m_memSampleTimer = 0.f;

    int  m_touchHitIndex     = -1;
    bool m_touchOnFocused    = false;
    bool m_touchEditDragActive = false;
    UserAvatarButton* m_touchAvatarTarget = nullptr;
    bool m_touchAvatarWasFocused = false;
    AppletButton* m_touchSidebarTarget = nullptr;
    bool m_touchSidebarWasFocused = false;
    int  m_deferredRefreshFrames = 0;
    bool m_refreshQueued         = false;
    int  m_refreshCooldownFrames = 0;
    bool m_asyncRefreshPending   = false;
    int  m_refreshPrevPage       = 0;

    AppConfig& m_config;
    SteamGridDbManager& m_steamGridDb; // HomeCore-owned (C5b)
    std::future<SteamGridDbManager::BrowseResult> m_steamGridDbBrowseFuture;
    std::future<SteamGridDbManager::ApplyResult> m_steamGridDbApplyFuture;
    std::shared_ptr<SteamGridDbApplyProgressShared> m_steamGridDbApplyProgress;
    std::uint64_t m_steamGridDbApplyProgressUiRevision = 0;
    std::uint64_t m_steamGridDbUiRevision = 0;
    std::uint64_t m_steamGridDbLastCompletedTitleId = 0;
    bool m_steamGridDbWasRunning = false;
    switchu::menu::metro_art::Scheduler m_metroArt; // expanded-tile artwork acquisition policy
    bool m_newGamePromptChecked = false;
    bool m_autoNtpSynced = false;
    float m_ntpCheckTimer = 0.f;
    std::future<void> m_ntpConnFuture;                     // nifm status read on a worker
    std::shared_ptr<std::atomic<bool>> m_ntpConnResult;
    bool m_startupConfigProvided = false;
    bool m_settingsNeedRefresh        = false;
    std::string m_loadedRegularFontPath;
    std::string m_loadedSmallFontPath;
    std::string m_loadedGameCardPath;
    std::string m_loadedUsbBadgePath;
    std::string m_loadedBackgroundImagePath;
    bool m_backgroundImageLoaded      = false;
    std::string m_pendingBackgroundImagePath;
    int m_backgroundImageRetryFrames = 0;
    int m_backgroundImageRetryAttempts = 0;
    bool m_forceThemeResourceReload   = false;
    std::uint64_t m_gameOptionsTitleId = 0;
    int m_imagePinTargetSlot = -1;
    bool m_imagePinApplyPending = false;
    switchu::widgets::WidgetSize m_imagePinSize;
    nxui::Rect m_imagePinAnchor{0.f, 0.f, 0.f, 0.f};
    std::uint32_t m_folderOptionsId = 0;
    nxui::Widget* m_contextMenuReturnFocus = nullptr;
    nxui::Widget* m_dialogReturnFocus = nullptr;
    std::uint64_t m_steamGridDbTargetTitleId = 0;
    // SteamGridDB key sent from a phone (QR pairing); polled in onUpdate.
    steamgriddb::KeyPairing m_sgdbPairing;
    steamgriddb::KeyPairing::Phase m_sgdbPairingShown = steamgriddb::KeyPairing::Phase::Idle;
    bool m_sgdbPairingOpen = false;
    // The Gallery is launched from a close-on-press dialog. Its return focus
    // must outlive that dialog's own return-focus handoff.
    nxui::Widget* m_gameGalleryReturnFocus = nullptr;
    nxui::Widget* m_gameDetailsReturnFocus = nullptr;
    dossier::ChildNavigation m_dossierNavigation;
    std::uint64_t m_galleryDossierSession = 0;
    std::uint64_t m_galleryDossierTitle = 0;
    // True while Gallery was opened from Active artwork: closing it returns there.
    bool m_galleryFromArtwork = false;
    nxui::Widget* m_settingsReturnFocus = nullptr;
    nxui::Widget* m_themeShopReturnFocus = nullptr;
    bool m_dialogWasActive            = false;
#ifdef SWITCHU_PREFLIGHT_EDGE_TEST
    // Diagnostic-only state. Production lock behavior still clears every
    // overlay; the edge test keeps its single prepared-launch dialog alive.
    bool m_preflightEdgePending       = false;
    bool m_preflightEdgeLockObserved  = false;
#endif
    bool m_suppressNextNavigateSfx    = false;
    bool m_pendingNetConnect          = false;
    // HomeNX D2: switch to Cards requested from Settings; run from onUpdate.
    bool m_frontendSwitchQueued       = false;
    bool frontendSwitchBlocked() const;
    void updateFrontendSwitch(float dt);
    // Raw-input paths in onUpdate check this too (focusRoot covers dispatch).
    bool transitionInputBlocked() const {
        return m_frontendSwitchFade >= 0.f || m_switchWaitRelease || m_unlockInputGuard > 0.f;
    }
    // After the lock screen opens, the extra presses of an unlock mash must not
    // reach HOME (they opened Discord via L / the sidebar): input is held off
    // for this long and until every button is released.
    float m_unlockInputGuard          = 0.f;
    float m_frontendSwitchFade        = -1.f;
    bool m_switchWaitRelease          = false;
    float m_switchFadeIn              = 0.f;
    int  m_deferredBluetoothInitFrames = 0;
    // Activity-log prefetch waits until the visible icons are on screen: it
    // runs many pdm queries on the two-worker pool the icon decodes need.
    bool m_activityPrefetchPending = false;
    float m_activityPrefetchWait = 0.f;
    void startActivityPrefetch();
    int  m_deferredInitialAssetFrames = 0;
    bool m_deferredSidebarAssets = false;
    std::string m_deferredVideoWallpaperPath;
    int  m_deferredVideoWallpaperFrames = 0;
    // Optional custom-theme poster/still held until the first HOME frame is
    // GPU-confirmed on an application-hosted return.
    switchu::startup::ThemeStartupGate m_themeStartupGate;
    // In-flight async still request path (deferred first-frame release or
    // ordinary video-theme poster); loaded state and poster outcome update
    // only when the background widget reports this exact texture publication.
    std::string m_deferredStillRequestedPath;
    // Frame-sequence fallback for the current video theme, used only when its
    // deferred poster and video both fail; cleared on every theme apply.
    std::vector<std::string> m_themeSequenceFallbackPaths;
    float m_themeSequenceFallbackFps = 0.f;
    std::string m_themeSequenceFallbackStatePath;
    bool m_themeSequenceFallbackPending = false;
    bool m_themeVideoExpected = false;
    std::string m_themeVideoExpectedPath;
    bool m_themeVideoPosterExpected = false;
    std::string m_themeVideoPosterPath;
    bool m_themeVideoPosterOutcomeFailed = false;
    bool m_themeVideoOutcomeFailed = false;
    void maybeTryThemeSequenceFallback();
    bool m_mtpStarted = false;
    bool m_deferredStaticTextures = false;
    int m_deferredProfileFrames = 0;
    struct DeferredProfileList {
        std::vector<AccountUid> uids;
        Result result = 0;
    };
    std::shared_ptr<DeferredProfileList> m_deferredProfileList;
    std::future<void> m_deferredProfileListFuture;
    std::vector<AccountUid> m_pendingProfileUids;
    std::size_t m_pendingProfileIndex = 0;
    std::future<void> m_accessibilityFuture;
    bool m_accessibilityReady = false;
    std::uint64_t m_fastReturnStartupTick = 0;

    bool m_leaveCapturePending = false;
    std::function<void()> m_leaveCaptureAfter;
    LeaveFrameSession m_leaveSession;
    nxui::Texture m_leaveSplashTex;
    enum class LeaveSplashPhase { None, Hold, Fade };
    LeaveSplashPhase m_leaveSplashPhase = LeaveSplashPhase::None;
    float m_leaveSplashHoldRemaining = 0.f;
    float m_leaveSplashFade = 0.f;
    bool m_leaveSplashDrawn = false;
    bool m_leaveMotionFrozen = false;
    bool m_leaveMotionFreezePending = false;
    static constexpr float kLeaveSplashHoldDur = 0.06f;
    static constexpr float kLeaveSplashFadeDur = 0.25f;

    bool m_fastReturnRequested = false;
    std::future<void> m_themePackageTransferFuture;
    std::future<void> m_softwareDeleteFuture;
    Result m_softwareDeleteResult = 0;
    std::string m_softwareDeleteTitle;
    std::uint64_t m_softwareDeleteTitleId = 0;
    bool m_softwareDeleteClosesGameOptions = false;
    bool m_softwareDeleteRemoveSd = true;
    // What the SD sweep did, alongside the ns result: a port that was never
    // registered fails the ns call and still has content to remove, and a
    // registered title can have both.
    int m_softwareDeleteSdRemoved = 0;
    std::string m_softwareDeleteSdFailure;
    // Written by the worker, read by the frame that draws the bar.
    std::atomic<std::uint64_t> m_softwareDeleteDone{0};
    std::atomic<std::uint64_t> m_softwareDeleteTotal{0};
    std::future<void> m_gameArtworkSaveFuture;
    std::shared_ptr<GameArtworkSaveShared> m_gameArtworkSave;
    std::shared_ptr<ThemePackageTransferShared> m_themePackageTransfer;
    std::uint64_t m_themePackageTransferUiRevision = 0;
    std::uint64_t m_themePackageTransferHandledRevision = 0;
    int m_themeRenderDebugFrames = 0;

    float m_returnFadeTimer = 0.f;
    float m_tutorialStartupFadeTimer = 0.f;

    std::mutex m_summaryMutex;
    std::unordered_map<std::uint64_t, std::string> m_summaryCache;
    std::unordered_set<std::uint64_t> m_summaryPending;
    std::unordered_map<std::uint64_t, std::uint64_t> m_summaryTickets;
    std::uint64_t m_nextSummaryTicket = 0;
    std::unordered_map<std::uint64_t, float> m_summaryFailedCooldown;
    std::uint64_t m_settledTitleId = 0;
    float m_settleTimer = 0.f;
    static constexpr float kMetadataSettleDelay = 0.35f;
    std::uint64_t m_tutorialStartupFadeDeadlineTick = 0;
    bool  m_tutorialStartupFade = false;
    bool m_hintPanelInitialized = false;
    bool m_hintCapsulesInitialized = false;
    bool m_accessibilityToggleComboHeld = false;
    bool m_frameDumpShortcutHeld = false;
    bool m_frameDumpActive = false;
    int  m_frameDumpRemaining = 0;
    int  m_frameDumpIndex = 0;
    int  m_frameDumpCounter = 0;
    std::string m_frameDumpBatchDir;
    // Set while R is held so a release only sorts when the press began here,
    // and not when R was already down on the way back from another screen.
    update::UpdateClient m_updateClient;
    std::uint64_t m_updateSeenRevision = 0;
    bool m_updateOffered = false;
    bool m_updateCheckForced = false;
    update::UpdateClient::Release m_pendingUpdate;
    // The newest published release, whether or not it is newer than this
    // build, so its notes can be read at any time.
    update::UpdateClient::Release m_latestRelease;
    std::string m_updateStatus;
    struct UpdateDownload;
    std::shared_ptr<UpdateDownload> m_updateDownload;
    std::future<void> m_updateDownloadFuture;
    bool m_sortShortcutArmed = false;
    // Hold Minus: switch Classic <-> Cards (same gesture in both frontends).
    static constexpr float kFrontendHoldSeconds = 0.6f;
    float m_minusHeld = 0.f;
    bool m_minusArmed = false;
    bool m_minusFired = false;
    void handleFrontendSwitchHold(float dt);
    float m_sortShortcutHeld = 0.f;
    bool m_plusExitPending = false;
    AppLayoutMode m_appLayoutMode = AppLayoutMode::Grid;
    float m_plusExitPendingTimer = 0.f;
    nxui::AnimatedFloat m_hintPanelW{0.f};
    nxui::AnimatedFloat m_hintPanelH{0.f};
    nxui::AnimatedFloat m_hintContentReveal{1.f};
    std::string m_hintSignature;
    static constexpr float kReturnFadeInDur = 0.22f;
    static constexpr float kTutorialStartupFadeDur = 0.34f;
};
