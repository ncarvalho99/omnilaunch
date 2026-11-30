#pragma once

#include "ThemeCatalogClient.hpp"
#include "ThemeShopPreviewAdmission.hpp"
#include "YouTubeClient.hpp"
#include "core/IconPack.hpp"
#include "core/ColorHex.hpp"
#include <atomic>
#include <chrono>
#include <unordered_set>
#include "settings/TabbedOverlayScreen.hpp"
#include "core/AppLayoutMode.hpp"

#include <nxui/core/Texture.hpp>

#include <cstdint>
#include <algorithm>
#include <future>
#include <memory>
#include <mutex>
#include <unordered_map>

namespace themeshop::tabs {
class InstalledTab;
class CommunityTab;
class AnimatedTab;
class IconsTab;
class MusicTab;
class SteamGridDbTab;
class OptionsTab;
class UpdateTab;
class UninstallTab;
class OmniLaunchTab;
}

namespace nxui {
class GpuDevice;
class Renderer;
}

class ThemeShopScreen : public TabbedOverlayScreen {
public:
    struct ThemeShopEntry {
        std::string id;
        std::string name;
        std::string author;
        std::string version;
        std::string source;
        std::string soundPreset;
        std::string coverPath;
        // De onde o tema foi instalado. Vazio para os embutidos, que vivem no
        // romfs do proprio build e nao ocupam nada do cartao.
        std::string installPath;
        bool active = false;
        bool removable = false;
        // Wallpaper motion, independent of decorative background shapes.
        bool animatedWallpaper = false;
    };

    ThemeShopScreen();
    ~ThemeShopScreen() override = default;

    void onMusicEnabledChange(BoolCb cb) { m_musicEnabledCb = std::move(cb); }
    void onThemeMusicEnabledChange(BoolCb cb) { m_themeMusicEnabledCb = std::move(cb); }
    void onUpdateCheck(std::function<void()> cb)   { m_updateCheckCb = std::move(cb); }
    void onUpdateInstall(std::function<void()> cb) { m_updateInstallCb = std::move(cb); }
    void onUpdateRestart(std::function<void()> cb) { m_updateRestartCb = std::move(cb); }
    void onSelfUninstall(std::function<void()> cb) { m_selfUninstallCb = std::move(cb); }
    // Called by the app whenever the update state changes, so the tab redraws
    // with the answer instead of polling for it.
    void setUpdateState(std::string installed, std::string available,
                        std::string status, bool busy,
                        std::string latestVersion, std::string latestNotes,
                        bool restartPending) {
        m_updateInstalledVersion = std::move(installed);
        m_updateAvailableVersion = std::move(available);
        m_updateStatusText = std::move(status);
        m_updateBusy = busy;
        m_updateLatestVersion = std::move(latestVersion);
        m_updateLatestNotes = std::move(latestNotes);
        m_updateRestartPending = restartPending;
        refreshState();
    }
    void beginStateRefreshBatch();
    void endStateRefreshBatch();
    void refreshState();
    void onReleaseNotes(std::function<void()> cb) { m_releaseNotesCb = std::move(cb); }
    void onMusicVolumeChange(FloatCb cb) { m_musicVolumeCb = std::move(cb); }
    void onSfxVolumeChange(FloatCb cb)   { m_sfxVolumeCb = std::move(cb); }

    using SidebarOrderCb = std::function<void(const std::vector<int>&)>;
    void onSidebarOrderChange(SidebarOrderCb cb) { m_sidebarOrderCb = std::move(cb); }
    void setSidebarOrderState(const std::vector<int>& order, const std::vector<std::string>& names) {
        m_sidebarOrder = order;
        m_sidebarNames = names;
        rebuildOptionsTab(); // that tab is built before this state arrives
    }
    void rebuildOptionsTab();

    // OmniLaunch tab: the player's overrides of the theme's look, applied live
    // to the whole Classic HOME (see nxui/Appearance.hpp).
    struct AppearanceChoice {
        bool solidPanels = false;
        nxui::Color panelColor{0.f, 0.f, 0.f, 1.f};
        float cornerRoundness = 1.f;
        bool customTextColor = false;
        nxui::Color textColor{1.f, 1.f, 1.f, 1.f};
    };
    using AppearanceCb = std::function<void(const AppearanceChoice&)>;
    void onAppearanceChange(AppearanceCb cb) { m_appearanceCb = std::move(cb); }
    void setAppearanceChoice(const AppearanceChoice& c);
    // The three appearance controls also live under Settings > Display. They
    // are repeated here because this is the screen someone is on while judging
    // how a theme looks, and walking back out to change them breaks that.
    void onGlassSharpnessChange(FloatCb cb)  { m_glassSharpnessCb = std::move(cb); }
    void onBackgroundSpeedChange(FloatCb cb) { m_backgroundSpeedCb = std::move(cb); }
    void onBackgroundBlurChange(FloatCb cb)  { m_backgroundBlurCb = std::move(cb); }
    void onSteamGridDbEnabledChange(BoolCb cb) { m_steamGridDbEnabledCb = std::move(cb); }
    void onSteamGridDbApiKeyRequest(VoidCb cb) { m_steamGridDbApiKeyCb = std::move(cb); }
    using SteamGridDbViewFlagsCb = std::function<void(bool grid, bool line, bool folders)>;
    void onSteamGridDbViewFlagsChange(SteamGridDbViewFlagsCb cb) { m_steamGridDbViewFlagsCb = std::move(cb); }
    void setSteamGridDbViewFlags(bool grid, bool line, bool folders) {
        m_steamGridDbShowInGrid = grid;
        m_steamGridDbShowInDynamicLine = line;
        m_steamGridDbShowInFolders = folders;
    }
    void onSteamGridDbScrapeRequest(VoidCb cb) { m_steamGridDbScrapeCb = std::move(cb); }
    void setSteamGridDbState(bool enabled, bool hasApiKey) {
        m_steamGridDbEnabled = enabled;
        m_steamGridDbHasApiKey = hasApiKey;
        refreshState();
    }
    void onSteamGridDbOpacityChange(FloatCb cb) { m_steamGridDbOpacityCb = std::move(cb); }
    void onSteamGridDbLanguageChange(StringCb cb) { m_steamGridDbLanguageCb = std::move(cb); }
    void setSteamGridDbLanguage(const std::string& lang) {
        m_steamGridDbLanguage = lang.empty() ? "auto" : lang;
    }
    void onGridColumnsChange(IntCb cb)   { m_gridColumnsCb = std::move(cb); }
    void onGridRowsChange(IntCb cb)      { m_gridRowsCb = std::move(cb); }
    void onDynamicPagesChange(BoolCb cb) { m_dynamicPagesCb = std::move(cb); }
    using LayoutModeCb = std::function<void(AppLayoutMode)>;
    void onLayoutModeChange(LayoutModeCb cb) { m_layoutModeCb = std::move(cb); }
    void setLayoutModeState(AppLayoutMode mode) {
        m_layoutMode = mode;
        const int val = mode == AppLayoutMode::Metro ? 8
                      : mode == AppLayoutMode::List  ? 7
                      : mode == AppLayoutMode::Xmb   ? 6
                      : mode == AppLayoutMode::Cover ? 5
                      : mode == AppLayoutMode::Deck  ? 4
                      : mode == AppLayoutMode::Shelf ? 3
                      : mode == AppLayoutMode::Flow  ? 2
                      : mode == AppLayoutMode::DynamicLine ? 1 : 0;
        for (auto& tab : m_tabs) {
            for (auto& item : tab.items) {
                if (item.type == ItemType::Selector && item.options.size() == 9) {
                    item.intVal = val;
                }
            }
        }
    }
    AppLayoutMode layoutModeState() const { return m_layoutMode; }
    using ViewSwitchButtonCb = std::function<void(const std::string&)>;
    void onViewSwitchButtonChange(ViewSwitchButtonCb cb) { m_viewSwitchButtonCb = std::move(cb); }
    void setViewSwitchButtonState(const std::string& btn) {
        m_viewSwitchButton = (btn == "Minus" || btn == "-") ? "Minus" : "R";
        const int val = m_viewSwitchButton == "Minus" ? 1 : 0;
        for (auto& tab : m_tabs) {
            for (auto& item : tab.items) {
                if (item.type == ItemType::Selector && item.options.size() == 2) {
                    item.intVal = val;
                }
            }
        }
    }
    const std::string& viewSwitchButtonState() const { return m_viewSwitchButton; }
    void onAutoThemeOpen(VoidCb cb) { m_autoThemeOpenCb = std::move(cb); }
    void onNextTrack(VoidCb cb)          { m_nextTrackCb = std::move(cb); }
    void onThemeShopApply(StringCb cb)   { m_themeShopApplyCb = std::move(cb); }
    void onThemeShopDelete(StringCb cb)  { m_themeShopDeleteCb = std::move(cb); }
    void onThemeShopDownload(StringCb cb) { m_themeShopDownloadCb = std::move(cb); }
    void onThemeShopDownloadInstall(StringCb cb) { m_themeShopDownloadInstallCb = std::move(cb); }
    void onNetConnectRequest(VoidCb cb)  { m_netConnectCb = std::move(cb); }
    // Icon store: the app switches the active pack ("" = built-in icons) and
    // reloads every icon texture; the shop does the download and the removal.
    void onIconPackApply(StringCb cb)    { m_iconPackApplyCb = std::move(cb); }
    // Recarrega a grade: relê os títulos instalados e descarta nomes e ícones
    // em cache. É a saída para um atalho cujo id foi reaproveitado, que não
    // parece novo para nenhuma verificação automática.
    void onReloadCatalog(VoidCb cb)      { m_reloadCatalogCb = std::move(cb); }
    void onIconScaleChange(IntCb cb)     { m_iconScaleCb = std::move(cb); }
    void setIconScaleState(int percent)  { m_iconScalePercent = std::clamp(percent, 80, 130); }
    void onSidebarScaleChange(IntCb cb)  { m_sidebarScaleCb = std::move(cb); }
    void setSidebarScaleState(int percent) { m_sidebarScalePercent = std::clamp(percent, 80, 130); }
    void onRebuildControlCache(VoidCb cb) { m_rebuildControlCacheCb = std::move(cb); }
    void onSwitchToCardsRequest(VoidCb cb) { m_switchToCardsCb = std::move(cb); }
    // Settings shared with Cards, shown in the OmniLaunch tab (Config-backed;
    // the app applies them and the config is saved when the shop closes).
    struct SharedPrefs {
        bool askUser = false;
        bool lockScreen = true;
        bool lockMusic = false;
        bool mtp = true;
        bool repeat = false;
        bool passwordActive = false;
    };
    void setSharedPrefsState(const SharedPrefs& p) { m_sharedPrefs = p; }
    void onAskUserChange(BoolCb cb)    { m_askUserCb = std::move(cb); }
    void onLockScreenChange(BoolCb cb) { m_lockScreenCb = std::move(cb); }
    void onLockMusicChange(BoolCb cb)  { m_lockMusicCb = std::move(cb); }
    void onMtpChange(BoolCb cb)        { m_mtpCb = std::move(cb); }
    void onRepeatChange(BoolCb cb)     { m_repeatCb = std::move(cb); }
    void onLockNow(VoidCb cb)          { m_lockNowCb = std::move(cb); }
    void onLockPasswordSet(VoidCb cb)  { m_lockPasswordSetCb = std::move(cb); }
    void onLockPasswordRemove(VoidCb cb) { m_lockPasswordRemoveCb = std::move(cb); }

    void setMusicState(bool enabled, float musicVol, float sfxVol, bool themeMusicEnabled = true) {
        m_musicEnabled = enabled;
        m_themeMusicEnabled = themeMusicEnabled;
        m_musicVolume = musicVol;
        m_sfxVolume = sfxVol;
    }
    void setAppearanceState(float glassSharpness, float backgroundSpeed, float backgroundBlur) {
        m_glassSharpness = std::clamp(glassSharpness, 0.f, 1.f);
        m_backgroundSpeed = std::clamp(backgroundSpeed, 0.f, 1.f);
        m_backgroundBlur = std::clamp(backgroundBlur, 0.f, 1.f);
    }
    void setGridLayoutState(int columns, int rows) {
        m_gridColumns = std::clamp(columns, 3, 8);
        m_gridRows = std::clamp(rows, 2, 5);
    }
    void setDynamicPagesState(bool enabled) {
        m_dynamicPages = enabled;
    }
    void setSteamGridDbOpacity(float v) {
        m_steamGridDbOpacity = std::clamp(v, 0.f, 1.f);
    }

    void setAutoThemeSummary(std::string summary) {
        m_autoThemeSummary = std::move(summary);
    }

    void setThreadPool(nxui::ThreadPool* pool);
    void setRenderContext(nxui::GpuDevice* gpu, nxui::Renderer* renderer);
    void refreshCommunityCatalog();

    // Vira a página do catálogo, de onde quer que o foco esteja.
    //
    // Chegar até os botões Anterior e Próxima é descer a grade inteira, e num
    // catálogo de dezenas de temas virar página é o gesto mais repetido da
    // tela; os gatilhos L e R fazem isso sem tirar o foco do lugar. Devolve
    // true quando a página mudou de fato, para o som tocar só aí.
    //
    // Recusa com o detalhe aberto: ali L e R já percorrem as capturas.
    bool stepCataloguePage(int delta);
    void requestRenderDiagnostics(int frames = 6) {
        if (frames > m_renderDebugFrames)
            m_renderDebugFrames = frames;
    }

    void setThemeShopState(const std::vector<ThemeShopEntry>& entries,
                           const std::string& activeId);
    void setPackageTransferState(const ThemeTransferState& state,
                                 std::string themeId,
                                 bool installMode);
    const ThemeShopEntry* selectedThemeShopEntry() const;
    // O tema do catálogo que já está instalado, ou nullptr. Um pacote baixado
    // vira um preset com id "package:<id do catálogo>", e é essa a ligação
    // entre as duas listas.
    const ThemeShopEntry* installedEntryForCatalogue(const std::string& catalogueId) const;
    using TextEntryRequestCb = std::function<void(const std::string& title,
                                                   const std::string& guide,
                                                   const std::string& initial,
                                                   std::function<void(std::string)> onAccept)>;
    using ProgressShowCb = std::function<void(const std::string& title, const std::string& message, float progress01)>;
    using ProgressUpdateCb = std::function<void(const std::string& message, float progress01)>;
    using ProgressHideCb = std::function<void()>;

    using PlayMusicCb = std::function<bool(const std::string& path, const std::string& title)>;

    // What the shared player (AudioManager) is doing right now. The Music tab
    // only reads it: it never keeps a playlist or a position of its own.
    struct MusicPlaybackState {
        bool active = false;   // a track is loaded and playing or paused
        bool paused = false;
        std::string path;      // file of the current track
        std::string title;
        double position = 0.0; // seconds
        double duration = 0.0; // seconds, 0 = unknown
    };
    enum class MusicTransport { TogglePause, Next, Previous };
    using MusicStateCb = std::function<MusicPlaybackState()>;
    using MusicTransportCb = std::function<void(MusicTransport)>;
    // Called just before a song file is deleted, so the player lets go of it.
    using MusicFileRemovingCb = std::function<void(const std::string& path)>;

    void onMusicState(MusicStateCb cb) { m_musicStateCb = std::move(cb); }
    void onMusicTransport(MusicTransportCb cb) { m_musicTransportCb = std::move(cb); }
    void onMusicFileRemoving(MusicFileRemovingCb cb) { m_musicFileRemovingCb = std::move(cb); }

    void onRequestTextEntry(TextEntryRequestCb cb) { m_requestTextEntryCb = std::move(cb); }
    void onProgressShow(ProgressShowCb cb) { m_progressShowCb = std::move(cb); }
    void onProgressUpdate(ProgressUpdateCb cb) { m_progressUpdateCb = std::move(cb); }
    void onProgressHide(ProgressHideCb cb) { m_progressHideCb = std::move(cb); }
    void onMusicDownloaded(VoidCb cb) { m_musicDownloadedCb = std::move(cb); }
    void onPlayMusic(PlayMusicCb cb) { m_playMusicCb = std::move(cb); }
    bool isMusicTab() const;
    void pollMusicDownloads();
    void searchYouTube(const std::string& query);
    void resetMusicTabState();
    YouTubeClient& youTubeClient() { return m_youTubeClient; }
    // A copy: the lists are replaced by background work, a pointer into them
    // would not stay valid.
    bool selectedMusicTrack(YouTubeClient::TrackItem& out) const;

    const ThemeCatalogClient::Entry* selectedCommunityThemeEntry() const;
    const ThemeCatalogClient::Entry* findCommunityThemeEntry(const std::string& themeId) const;
    const std::string& communityCatalogUrl() const {
        return m_catalogClient.catalogUrl();
    }

protected:
    void buildTabs() override;
    bool usesCustomContentLayout() const override { return m_tabIndex <= 3; }
    bool drawsCustomContentPanel() const override { return false; }
    bool consumeRenderDiagnosticsFrame() override;
    void drawCustomContent(nxui::Renderer& ren, const nxui::Rect& panel, const nxui::Rect& content, float opacity) override;
    void updateCustomContent(float dt) override;
    bool handleCustomPressA() override;
    bool handleCustomPressB() override;
    bool handleCustomPressX() override;
    bool handleCustomNavUp() override;
    bool handleCustomNavDown() override;
    bool handleCustomNavLeft() override;
    bool handleCustomNavRight() override;
    bool handleCustomTouch(nxui::Input& input, const nxui::Rect& panel, const nxui::Rect& tabs, const nxui::Rect& content) override;
    void currentAccessibilityParts(std::string& context,
                                   std::string& position,
                                   std::string& summary,
                                   bool& forceRepeat) const override;
    std::string currentAccessibilitySummary() const override;

private:
    friend class themeshop::tabs::InstalledTab;
    friend class themeshop::tabs::CommunityTab;
    friend class themeshop::tabs::AnimatedTab;
    friend class themeshop::tabs::IconsTab;
    friend class themeshop::tabs::MusicTab;
    friend class themeshop::tabs::OptionsTab;
    friend class themeshop::tabs::UpdateTab;
    friend class themeshop::tabs::UninstallTab;
    friend class themeshop::tabs::SteamGridDbTab;
    friend class themeshop::tabs::OmniLaunchTab;

    std::vector<int> m_sidebarOrder;
    std::vector<std::string> m_sidebarNames;
    SidebarOrderCb m_sidebarOrderCb;

    enum class PreviewPhase {
        Idle,
        Loading,
        Downloaded,
        Ready,
        Failed,
    };

    std::shared_ptr<std::atomic<bool>> m_installedDecodeOccupied = std::make_shared<std::atomic<bool>>(false);
    std::shared_ptr<themeshop::preview::PreviewByteLedger> m_previewLedger =
        std::make_shared<themeshop::preview::PreviewByteLedger>();

public:
    std::shared_ptr<themeshop::preview::PreviewByteLedger> previewLedger() const {
        return m_previewLedger;
    }
private:

    struct PreviewImageState {
        std::mutex mutex;
        PreviewPhase phase = PreviewPhase::Idle;
        int failureCount = 0;
        std::chrono::steady_clock::time_point enqueueRetryAfter{};
        bool cancelled = false;
        std::string url;
        std::vector<std::uint8_t> bytes;
        // Pixels an installed preview's worker produced, waiting for the one
        // step that has to happen on the render thread. Community previews
        // carry compressed `bytes` instead: theirs arrive from the network and
        // are worth keeping small, while these come off the card and are only
        // held for the frame that uploads them.
        nxui::DecodedImage decoded;
        std::size_t retainedCompressedBytes = 0;
        std::size_t retainedDecodedBytes = 0;
        bool iconPreview = false;
        std::future<void> future;
        nxui::Texture texture;
    };

    enum class ThemeTouchTarget {
        None,
        Search,
        Refresh,
        PagePrev,
        PageNext,
        GridCard,
        MusicCardAction,
        DetailPreviewControl,
        DetailButton,
        FullscreenPreview,
        DetailBackdrop,
    };

    enum class DetailFocusArea {
        Preview,
        Buttons,
    };

    enum class ContentFocusArea {
        Grid,
        Header,
        Pager,
    };

    bool pollCommunityCatalog();
    void syncCommunityCatalog(const ThemeCatalogClient::Snapshot& snapshot);
    // Tab layout: 0 Installed, 1 Themes (animated / static), 2 Icons, 3 Music.
    // The Themes and Icons tabs both draw the catalogue grid from
    // m_communityEntries; isCommunityTab() is true for both.
    bool isCommunityTab() const;
    bool isThemesTab() const;
    bool isAnimatedTab() const;
    bool isIconTab() const;
    bool hasBannerArea() const;
    bool bannerVisible() const;
    // Header buttons of the open tab, left to right.
    // The Music tab appends its own actions: three collections and the three
    // transport buttons of the playing song. The numeric order is the code
    // headerActionRect() switches on.
    enum class HeaderAction { ShowAnimated, ShowStatic, Refresh, Search, IconPopular, IconRecent, IconNew, IconAll,
                              MusicLibrary, MusicResults, MusicRecent, MusicPrev, MusicPlayPause, MusicNext };
    std::vector<HeaderAction> headerActions() const;
    HeaderAction headerActionAt(int index) const;
    int headerButtonCount() const { return (int)headerActions().size(); }
    bool isHeaderActionAvailable(HeaderAction action) const;
    void runHeaderAction(HeaderAction action);
    void setThemeCatalogAnimated(bool animated);

    // Music tab. Selection is kept per collection as a track id, never as an
    // index, so a search or a download completing in the background cannot
    // move it to another song.
    void setMusicCollection(YouTubeClient::Collection c);
    static HeaderAction headerActionForCollection(YouTubeClient::Collection c);
    int musicHeaderIndexOf(HeaderAction action) const;
    int defaultHeaderIndex() const;
    bool musicPlayerVisible() const { return m_musicPlayerVisible; }
    // Primary action of a card / the detail's first button, by what the track
    // really supports: play, pause, resume, download.
    void activateMusicPrimary(const YouTubeClient::TrackItem& track);
    void startMusicDownload(const std::string& trackId);
    void removeMusicTrack(const YouTubeClient::TrackItem& track);
    void updateMusicState();
    void finishMusicDownloads();
    bool musicTouchStillValid(int index) const;
    int currentScrollRow() const;
    const ThemeTransferState& catalogLoadState() const;
    const ThemeTransferState& activeTransferState() const;

    // Icon store.
    void refreshIconCatalog();
    void pollIconStore();
    void rescanInstalledIconPacks();
    void rebuildIconEntries();
    const iconpack::Installed* installedIconPack(const std::string& id) const;
    bool iconPackActive(const ThemeCatalogClient::Entry& entry) const;
    // The server has a different archive than the one installed.
    bool iconPackHasUpdate(const ThemeCatalogClient::Entry& entry) const;
    void startIconInstall(const std::string& id, bool apply);
    void startIconRemove(const std::string& id);
    std::string iconCatalogueTotals() const;
    // One line summarising the open tab's whole catalogue: how many themes it
    // has, and what they cost to download and to keep.
    std::string communityCatalogueTotals() const;

    // O mesmo resumo para o que já está no console: quantos temas e quanto do
    // cartão eles ocupam.
    std::string installedThemeTotals() const;
    std::string installedMusicTotals() const;
    // O que um tema instalado ocupa, ou 0 enquanto a medição não voltou.
    std::uint64_t installedThemeBytes(const std::string& installPath) const;
    // Põe na fila a medição dos temas que ainda não têm tamanho. Percorrer a
    // pasta de um tema animado é centenas de arquivos no cartão, então isso
    // nunca acontece na thread que desenha.
    void measureInstalledThemes();
    int currentEntryCount() const;
    int currentSelectedIndex() const;
    std::string describeFocusState() const;
    void setCurrentSelectedIndex(int idx);
    int currentPage() const;
    int pageCount() const;
    void setCurrentPage(int page);
    void stepPage(int delta);
    void applySearchFilter();
    bool promptSearchQuery();
    int detailScreenshotCount() const;
    std::string currentDetailCommunityPreviewPath() const;
    void clampDetailScreenshotIndex();
    void stepDetailScreenshot(int delta);
    int& currentScrollRowRef();
    void ensureSelectionVisible();
    void openDetail();
    void closeDetail();
    int detailButtonCount() const;
    void activateDetailButton(int buttonIndex);
    int hitTestGridCard(const nxui::Rect& content, float x, float y) const;
    std::string resolveCommunityPreviewUrl(const std::string& previewPath) const;
    std::string previewRevisionToken(const std::string& previewPath) const;
    std::string previewRevisionToken(const ThemeCatalogClient::Entry& entry) const;
    std::string resolveCommunityPreviewUrl(const ThemeCatalogClient::Entry& entry) const;
    std::shared_ptr<PreviewImageState> communityPreviewState(const std::string& previewPath) const;
    std::shared_ptr<PreviewImageState> communityPreviewState(const ThemeCatalogClient::Entry& entry) const;
    PreviewPhase communityPreviewPhase(const std::string& previewPath) const;
    PreviewPhase communityPreviewPhase(const ThemeCatalogClient::Entry& entry) const;
    const nxui::Texture* communityPreviewTexture(const std::string& previewPath) const;
    const nxui::Texture* communityPreviewTexture(const ThemeCatalogClient::Entry& entry) const;
    PreviewPhase installedPreviewPhase(const std::string& previewPath) const;
    const nxui::Texture* installedPreviewTexture(const std::string& previewPath) const;
    void primeInstalledPreview(const std::string& previewPath);
    void syncFinishedInstalledPreviewLoads();
    void clearInstalledPreviewCache();
    void pruneInstalledPreviewCache(const std::vector<ThemeShopEntry>& entries);
    void primeCommunityPreview(const std::string& previewPath);
    void primeCommunityPreview(const ThemeCatalogClient::Entry& entry);
    void primeVisibleCommunityPreviews();
    void syncFinishedCommunityPreviewLoads();
    void clearCommunityPreviewCache();
    // Leaving the catalogue tabs: textures go, a bounded number of downloaded
    // previews keep their bytes so coming back shows them at once.
    void parkCommunityPreviews();
    std::unordered_set<std::string> wantedCommunityPreviewUrls() const;
    void trimCommunityPreviewCache();

    // Dedicated icon preview inventory and caching
    struct IconPreviewDescriptor {
        std::string id;
        std::string fileName;
        std::string labelKey;
        std::string source;
        bool isLocal = false;
    };

    struct IconPackPreviewInventory {
        std::string packId;
        std::string revision;
        bool builtin = false;
        bool local = false;
        std::vector<IconPreviewDescriptor> icons;
        std::array<std::string, 6> representativeIcons;
        std::optional<ThemeCatalogClient::CardAtlas> cardAtlas;
    };

    struct IconTextureEntry {
        std::mutex mutex;
        PreviewPhase phase = PreviewPhase::Idle;
        std::string key;
        std::string source;
        bool isLocal = false;
        bool isAtlas = false;
        int failureCount = 0;
        std::chrono::steady_clock::time_point enqueueRetryAfter{};
        bool cancelled = false;
        std::vector<std::uint8_t> bytes;
        nxui::DecodedImage decoded;
        std::size_t retainedCompressedBytes = 0;
        std::size_t retainedDecodedBytes = 0;
        nxui::Texture texture;
        std::future<void> future;
        std::chrono::steady_clock::time_point loadingSince{};
    };

    void rebuildIconInventories();
    // True when an atlas has been Loading or Downloaded (not uploaded) for
    // longer than kIconAtlasStallSeconds, so the card falls back to per-icon files.
    bool iconPreviewStalled(const std::string& key) const;
    const IconPackPreviewInventory* iconInventory(const std::string& packId) const;
    void primeIconPreview(const std::string& key, const std::string& source, bool isLocal, bool isAtlas, const std::string& token);
    const nxui::Texture* iconPreviewTexture(const std::string& key) const;
    PreviewPhase iconPreviewPhase(const std::string& key) const;
    void syncFinishedIconPreviewLoads();
    std::unordered_set<std::string> wantedIconPreviewKeys() const;
    void trimIconPreviewCache(const std::unordered_set<std::string>& wantedKeys);
    void clearIconPreviewCache();

    BoolCb m_musicEnabledCb;
    FloatCb m_musicVolumeCb;
    FloatCb m_sfxVolumeCb;
    FloatCb m_glassSharpnessCb;
    FloatCb m_backgroundSpeedCb;
    FloatCb m_backgroundBlurCb;
    FloatCb m_steamGridDbOpacityCb;
    BoolCb m_steamGridDbEnabledCb;
    VoidCb m_steamGridDbApiKeyCb;
    SteamGridDbViewFlagsCb m_steamGridDbViewFlagsCb;
    VoidCb m_steamGridDbScrapeCb;
    StringCb m_steamGridDbLanguageCb;
    IntCb m_gridColumnsCb;
    IntCb m_gridRowsCb;
    BoolCb m_dynamicPagesCb;
    LayoutModeCb m_layoutModeCb;
    AppLayoutMode m_layoutMode = AppLayoutMode::Grid;
    ViewSwitchButtonCb m_viewSwitchButtonCb;
    std::string m_viewSwitchButton = "R";
    VoidCb m_autoThemeOpenCb;
    VoidCb m_nextTrackCb;
    StringCb m_themeShopApplyCb;
    StringCb m_themeShopDeleteCb;
    StringCb m_themeShopDownloadCb;
    StringCb m_themeShopDownloadInstallCb;
    VoidCb m_netConnectCb;
    StringCb m_iconPackApplyCb;

    // Themes tab: which of the two catalogues it shows.
    bool m_themeCatalogAnimated = true;
    bool m_installedThemeAnimated = false;
    std::string m_installedCategorySelectedId[2];
    int m_installedCategoryScrollRow[2] = {0, 0};
    // Selection and page of each catalogue tab (Themes, Icons), saved when one
    // is left and restored when it is opened again: both draw through
    // m_communitySelectedId / m_communityScrollRow.
    std::string m_catalogSelectedId[2];
    int m_catalogScrollRow[2] = {0, 0};

    struct IconStoreShared {
        std::mutex mutex;
        // catalogue
        bool catalogDone = false;
        bool catalogOk = false;
        std::string catalogError;
        std::vector<ThemeCatalogClient::Entry> catalog;
        // installed packs
        bool scanDone = false;
        std::vector<iconpack::Installed> installed;
        // install / remove
        bool opRunning = false;
        bool opDone = false;
        bool opOk = false;
        bool opApply = false;
        bool opRemove = false;
        std::string opId;
        std::string opLabel;
        float opProgress = -1.f;
        std::atomic<bool> cancel{false};
    };
    std::shared_ptr<IconStoreShared> m_iconShared = std::make_shared<IconStoreShared>();
    std::vector<ThemeCatalogClient::Entry> m_iconCatalog;    // from icons.json
    std::vector<ThemeCatalogClient::Entry> m_allIconEntries; // catalogue + built-in + local-only
    std::vector<iconpack::Installed> m_installedIconPacks;
    ThemeTransferState m_iconCatalogState;
    ThemeTransferState m_iconTransferState;
    std::string m_iconTransferId;
    bool m_iconCatalogRequested = false;
    bool m_iconScanRequested = false;

    bool m_musicEnabled = true;
    bool m_themeMusicEnabled = true;
    BoolCb m_themeMusicEnabledCb;
    // What the Update tab shows. The app owns the check itself and pushes the
    // outcome here, so the tab stays a view rather than a second client.
    std::string m_updateInstalledVersion;
    std::string m_updateAvailableVersion;
    std::string m_updateStatusText;
    bool  m_updateBusy = false;
    // Um pacote já baixado e conferido, esperando o reinício que o aplica. Nesse
    // estado não há o que baixar de novo, e era justamente isso que fazia a aba
    // oferecer a mesma atualização sem fim.
    bool  m_updateRestartPending = false;
    std::function<void()> m_updateCheckCb;
    std::function<void()> m_updateInstallCb;
    std::function<void()> m_updateRestartCb;
    std::function<void()> m_selfUninstallCb;
    VoidCb m_reloadCatalogCb;
    IntCb m_iconScaleCb;
    int m_iconScalePercent = 100;
    IntCb m_sidebarScaleCb;
    int m_sidebarScalePercent = 100;
    VoidCb m_rebuildControlCacheCb;
    VoidCb m_switchToCardsCb;
    SharedPrefs m_sharedPrefs;
    bool m_sidebarOrderExpanded = false;   // Options tab: slot rows shown
    bool m_omniTabRebuildPending = false;  // rebuild the tabs next frame (not inside a row callback)
    AppearanceChoice m_appearance;
    // Hue kept apart from the RGB colour so it survives a pass through grey.
    colorhex::Hsva m_panelHsva{0.f, 0.f, 0.f, 1.f};
    colorhex::Hsva m_textHsva{0.f, 0.f, 1.f, 1.f};
    AppearanceCb m_appearanceCb;
    void publishAppearance();
    // Rewrites the hex shown on the colour rows without rebuilding them.
    void refreshAppearanceHexRows();
    BoolCb m_askUserCb, m_lockScreenCb, m_lockMusicCb, m_mtpCb, m_repeatCb;
    VoidCb m_lockNowCb, m_lockPasswordSetCb, m_lockPasswordRemoveCb;
    std::function<void()> m_releaseNotesCb;
    std::string m_updateLatestVersion;
    std::string m_updateLatestNotes;
    float m_musicVolume = 0.4f;
    float m_sfxVolume = 0.7f;
    float m_glassSharpness = 0.4f;
    float m_backgroundSpeed = 0.5f;
    float m_backgroundBlur = 0.f;
    float m_steamGridDbOpacity = 0.50f;
    bool m_steamGridDbEnabled = true;
    bool m_steamGridDbHasApiKey = false;
    bool m_steamGridDbShowInGrid = true;
    bool m_steamGridDbShowInDynamicLine = true;
    bool m_steamGridDbShowInFolders = true;
    std::string m_steamGridDbLanguage = "auto";
    int m_gridColumns = 5;
    int m_gridRows = 3;
    bool m_dynamicPages = true;
    std::string m_autoThemeSummary;
    std::string m_searchQuery;
    std::vector<ThemeShopEntry> m_allThemeShopEntries;
    std::vector<ThemeShopEntry> m_themeShopEntries;
    std::string m_themeShopSelectedId;

    // Tamanhos medidos por caminho de instalação. Compartilhado com as threads
    // de trabalho que fazem a medição, daí o mutex; a leitura acontece durante
    // o desenho e é só uma consulta.
    struct InstalledSizes {
        mutable std::mutex mutex;
        std::unordered_map<std::string, std::uint64_t> bytes;
        std::unordered_set<std::string> inFlight;
    };
    std::shared_ptr<InstalledSizes> m_installedSizes = std::make_shared<InstalledSizes>();

    nxui::ThreadPool* m_threadPool = nullptr;
    nxui::GpuDevice* m_gpu = nullptr;
    nxui::Renderer* m_renderer = nullptr;
    ThemeCatalogClient m_catalogClient;
    ThemeTransferState m_communityTransferState;
    ThemeTransferState m_packageTransferState;
    std::unordered_map<std::string, std::shared_ptr<PreviewImageState>> m_communityPreviewCache;
    std::unordered_map<std::string, std::shared_ptr<PreviewImageState>> m_installedPreviewCache;
    std::unordered_map<std::string, IconPackPreviewInventory> m_iconInventories;
    std::unordered_map<std::string, std::shared_ptr<IconTextureEntry>> m_iconPreviewCache;
    std::vector<ThemeCatalogClient::Entry> m_allCommunityEntries;
    std::vector<ThemeCatalogClient::Entry> m_communityEntries;
    std::string m_communitySelectedId;
    std::string m_packageTransferThemeId;
    bool m_packageTransferInstallMode = false;
    bool m_hasPendingCommunityPreviewWork = false;
    bool m_hasPendingInstalledPreviewWork = false;
    bool m_hasPendingIconPreviewWork = false;
    std::uint64_t m_communityRevision = 0;
    bool m_detailOpen = false;
    bool m_detailFullscreen = false;
    std::string m_lastLoggedDetailPath;
    ContentFocusArea m_contentFocusArea = ContentFocusArea::Grid;
    DetailFocusArea m_detailFocusArea = DetailFocusArea::Buttons;
    int m_headerButtonIndex = 0;
    int m_pageButtonIndex = 1;
    int m_detailButtonIndex = 0;
    int m_detailPreviewButtonIndex = 0;
    int m_detailScreenshotIndex = 0;
    nxui::AnimatedFloat m_detailSheetAnim{0.f};
    nxui::AnimatedFloat m_detailFullscreenAnim{0.f};
    int m_installedScrollRow = 0;
    int m_communityScrollRow = 0;
    // Per collection (Library, Results, Recent).
    int m_musicScrollRow[music::kCollectionCount] = {0, 0, 0};
    std::string m_musicSelectedId[music::kCollectionCount];
    std::string m_musicDeleteArmedId;      // a song waiting for its second "remove"
    // Header buttons of the Music tab; rebuilt once per frame (the transport
    // appears with the player and "Recent" with real timestamps).
    std::vector<HeaderAction> m_musicHeaders{HeaderAction::MusicLibrary, HeaderAction::MusicResults,
                                             HeaderAction::Search};
    // A download finishes on a worker thread; the UI thread picks the result up.
    struct MusicDownloadDone {
        bool pending = false;
        bool ok = false;
        std::string title;
        std::string path;
        std::string error;
        // Latest progress report; the dialog is only ever touched by the UI thread.
        bool progressPending = false;
        std::string progressMessage;
        float progress01 = 0.f;
    };
    // What the finger went down on, by identity: the lists can be replaced by a
    // background scan before it comes up.
    std::string m_musicTouchId;
    int m_musicTouchHeader = -1;
    std::mutex m_musicDoneMutex;
    MusicDownloadDone m_musicDone;
    MusicPlaybackState m_musicState;       // refreshed once per frame
    bool m_musicPlayerVisible = false;
    bool m_musicWasSearching = false;
    std::string m_youtubeSearchQuery;
    YouTubeClient m_youTubeClient;
    TextEntryRequestCb m_requestTextEntryCb;
    ProgressShowCb m_progressShowCb;
    ProgressUpdateCb m_progressUpdateCb;
    ProgressHideCb m_progressHideCb;
    VoidCb m_musicDownloadedCb;
    PlayMusicCb m_playMusicCb;
    MusicStateCb m_musicStateCb;
    MusicTransportCb m_musicTransportCb;
    MusicFileRemovingCb m_musicFileRemovingCb;
    int m_lastCustomTabIndex = -1;
    std::string m_lastPreviewPrimeKey;
    float m_previewTrimTimer = 0.f;
    unsigned m_stateRefreshBatchDepth = 0;
    bool m_stateRefreshPending = false;
    int m_iconsFilterIndex = 0;
    int m_activeBannerIndex = 0;
    float m_bannerTimer = 0.f;
    ThemeTouchTarget m_themeTouchTarget = ThemeTouchTarget::None;
    int m_themeTouchIndex = -1;
    float m_themeTouchStartX = 0.f;
    float m_themeTouchStartY = 0.f;
    int m_renderDebugFrames = 0;
    bool m_renderDiagnosticsActive = false;
};
