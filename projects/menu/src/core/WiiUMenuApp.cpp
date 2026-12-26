#include "WiiUMenuApp.hpp"
#include "core/FrameProbe.hpp"
#include "core/IconPack.hpp"
#include "core/DecodedAssetCache.hpp"
#include "launcher/HekateReboot.hpp"
#include "services/NtpClient.hpp"
#include <cctype>
#include <switchu/sd_commit.hpp>
#include <switchu/control_cache.hpp>
#include <switchu/hardware_status.hpp>
#include "core/PlayTime.hpp"
#include "steamgriddb/SteamGridDbManager.hpp"
#include "home/HomeFrontend.hpp"
#include "widgets/GlossyIcon.hpp"
#include "widgets/FolderPalette.hpp"
#include "themeshop/ThemeHttp.hpp"
#include "details/MetadataFailure.hpp"
#include <nxui/core/Animation.hpp>
#include <nxui/core/I18n.hpp>
#include <nxui/Appearance.hpp>
#include "DebugLog.hpp"

// Definido em main.cpp: quanto heap a escada conseguiu no arranque.
#ifndef SWITCHU_HOMEBREW
extern "C" size_t g_switchuHeapSize;
#endif
#include "bluetooth/BluetoothManager.hpp"
#include "LeaveFrameCache.hpp"
#include <switch.h>
#ifdef SWITCHU_MENU
#include "smi_commands.hpp"
#endif
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <cmath>
#include <string>
#include <chrono>
#include <vector>
#include <algorithm>
#include <unordered_map>
#include <limits>
#include <unordered_set>
#include <fstream>
#include <filesystem>
#include <nxui/third_party/stb/stb_image.h>
#include <nlohmann/json.hpp>
#include <switchu/service_endpoints.hpp>
#include "widgets/LockPassword.hpp"
#include <system_error>

namespace {

std::string urlEncode(const std::string& text) {
    static constexpr char hex[] = "0123456789ABCDEF";
    std::string out;
    out.reserve(text.size() * 3);
    for (unsigned char ch : text) {
        if (std::isalnum(ch) || ch == '-' || ch == '_' || ch == '.' || ch == '~') {
            out.push_back((char)ch);
        } else {
            out += '%';
            out += hex[ch >> 4];
            out += hex[ch & 0x0F];
        }
    }
    return out;
}

static constexpr const char* kLayoutPath = "sdmc:/config/OmniLaunch/layout.json";

// A controller that cannot press A is worth being able to tell apart after the
// fact: a lone Joy-Con registered on its own reports style JoyLeft or JoyRight
// and, with the sideways hold type, has its four direction buttons standing in
// for A/B/X/Y, while half of a pair that is still registered as a pair reports
// JoyDual with one side missing and has no action buttons at all. Logged only
// when it changes.
void logControllerState(float dt) {
    static float timer = 0.f;
    static std::string previous;
    timer += dt;
    if (timer < 2.f)
        return;
    timer = 0.f;

    static const struct { HidNpadIdType id; const char* name; } kPads[] = {
        {HidNpadIdType_Handheld, "handheld"}, {HidNpadIdType_No1, "p1"},
        {HidNpadIdType_No2, "p2"}, {HidNpadIdType_No3, "p3"},
        {HidNpadIdType_No4, "p4"}, {HidNpadIdType_No5, "p5"},
        {HidNpadIdType_No6, "p6"}, {HidNpadIdType_No7, "p7"},
        {HidNpadIdType_No8, "p8"},
    };

    std::string line;
    char entry[96];
    for (const auto& pad : kPads) {
        const u32 style = hidGetNpadStyleSet(pad.id);
        if (style == 0)
            continue;
        u32 attributes = 0;
        if (style & HidNpadStyleTag_NpadJoyDual) {
            HidNpadJoyDualState state{};
            if (hidGetNpadStatesJoyDual(pad.id, &state, 1) > 0)
                attributes = state.attributes;
        }
        std::snprintf(entry, sizeof(entry), " %s=0x%X/0x%X",
                      pad.name, style, attributes);
        line += entry;
    }
    if (line.empty())
        line = " none";
    if (line == previous)
        return;
    previous = line;

    HidNpadJoyHoldType holdType = HidNpadJoyHoldType_Vertical;
    hidGetNpadJoyHoldType(&holdType);
    DebugLog::log("[controllers] hold=%s style/attr:%s",
                  holdType == HidNpadJoyHoldType_Horizontal ? "sideways" : "upright",
                  line.c_str());
}

static constexpr int kMinHomePages = 8;
static constexpr const char* kBuiltInSoundPreset = "wiiu";
// How often the console's own sleep plan is re-read. It changes only when
// somebody edits it in Settings, so once every few seconds is plenty and keeps
// a system-settings IPC call out of the frame loop.
static constexpr float kSleepPlanPollSeconds = 3.f;

// The two ladders Horizon stores for automatic sleep, in seconds, in the order
// the Sleep tab shows them. The sixth position is Never in both.
static float sleepPlanSeconds(bool docked, std::uint8_t plan) {
    static const float kHandheld[] = { 60.f, 180.f, 300.f, 600.f, 1800.f };
    static const float kDocked[]   = { 3600.f, 7200.f, 10800.f, 21600.f, 43200.f };
    const int index = static_cast<int>(plan);
    if (index < 0 || index > 4)
        return -1.f;
    return docked ? kDocked[index] : kHandheld[index];
}

static constexpr float kGridRectX = 0.f;
static constexpr float kGridRectY = 90.f;
static constexpr float kGridRectW = 1280.f;
static constexpr float kGridRectH = 540.f;

static const nxui::Rect kFolderGridRect{kGridRectX, 148.f, kGridRectW, 470.f};
static constexpr float kFolderPanelPadX = 22.f;
static constexpr float kFolderPanelPadY = 16.f;
// The title pill sits at y=630 below the folder grid.
static constexpr float kFolderPanelMaxBottom = 622.f;
// The folder title floats just above the panel; the top HUD is hidden then.
static constexpr float kFolderHeaderGap  = 10.f;
static constexpr float kFolderHeaderMinY = 14.f;
static constexpr float kFolderHeaderSlide = 14.f;

// Icons start once the panel has taken shape, and on close they are all back
// inside the tile by the time the panel has shrunk into it.
static constexpr float kFolderZoomCascadeDelay   = 0.12f;
static constexpr float kFolderZoomCascadeStagger = 0.20f;
static constexpr float kFolderCloseStagger       = 0.10f;

static constexpr float kGridBaseCellW = 150.f;
static constexpr float kGridBaseCellH = 150.f;
static constexpr float kGridBasePadX  = 20.f;
static constexpr float kGridBasePadY  = 16.f;

// Filters the canonical model down to what a single-row view can show, keeping
// every surviving entry's stable identity untouched. `dropWidgets` additionally
// removes widget entries: Flow draws physical cases, and there is no meaningful
// case for a clock or a battery readout, so those are hidden by this explicit
// view-capability rule rather than by being drawn wrongly. Folders survive in
// both views and still open into Grid.
GridModel compactDynamicLineEntries(const GridModel& source, bool dropWidgets = false) {
    GridModel compacted;
    for (const auto& entry : source.entries()) {
        if (entry.kind == GridEntryKind::Empty ||
            entry.kind == GridEntryKind::WidgetContinuation)
            continue;
        if (dropWidgets && entry.kind == GridEntryKind::Widget)
            continue;
        compacted.addEntry(entry);
    }
    // No padding back out to the source slot count. The home layout reserves a
    // hundred and twenty slots, so padding left the line with about ninety empty
    // entries after the last real one. They cost nothing to draw once hidden,
    // but they sit in the carousel's index space: wrapping from the last title
    // to the first would have had to travel across all of them, or take the
    // shorter way round and rewind the whole line. The line keeps only what it
    // actually shows, so its index space is the ring.
    return compacted;
}

bool pathExists(const std::string& path) {
    std::error_code ec;
    return std::filesystem::exists(path, ec);
}

bool directoryExists(const std::string& path) {
    std::error_code ec;
    return std::filesystem::is_directory(path, ec);
}

// Keep enough side/top clearance so large grids do not overlap HUD/side buttons.
static constexpr float kGridSafeSideMargin = 220.f;

// Contextual action capsules, bottom-right.
static constexpr float kHintIconScale = 0.72f;
static constexpr float kHintTextScale = 0.62f;
static constexpr float kHintCapH      = 28.f;
static constexpr float kHintCapPadX   = 12.f;
static constexpr float kHintIconGap   = 6.f;
static constexpr float kHintCapGap    = 8.f;
static constexpr float kHintRowGap    = 7.f;
static constexpr float kHintEdgeX     = 18.f;
static constexpr float kHintEdgeY     = 16.f;
static constexpr float kHintRowMaxW   = 522.f;
// Clearance kept between the title pill and the first capsule, and the width
// below which the bar stops shrinking and starts stacking instead.
static constexpr float kHintPillGap   = 18.f;
static constexpr float kHintRowMinW   = 168.f;
static constexpr int   kHintMaxItems  = 8;
static constexpr float kHintWidthDur  = 0.22f;
static constexpr float kHintSwapDur   = 0.18f;

// Page arrows flanking the grid.
static constexpr float kPageArrowInset = 152.f;
// The dynamic line fills the whole width, so the paged inset put both arrows on
// top of the outermost games. They sit near the screen edge there instead.
static constexpr float kLineArrowInset = 64.f;
// Long enough that a deliberate single press stays a single step, then quick
// enough that crossing the line is a scroll rather than a queue of taps.
static constexpr float kLineRepeatDelay = 0.40f;
static constexpr float kLineRepeatInterval = 0.11f;
static constexpr float kPageArrowW     = 54.f;
static constexpr float kPageArrowH     = 72.f;
static constexpr float kPageArrowFade  = 0.20f;
static constexpr float kPageArrowKick  = 0.32f;
static constexpr float kAddPageHoldDur = 1.0f;

static constexpr float kGridSafeTopBottomMargin = 20.f;

std::string titleIdToHex(uint64_t v) {
    char buf[17] = {};
    std::snprintf(buf, sizeof(buf), "%016llX", (unsigned long long)v);
    return std::string(buf);
}

bool hexToTitleId(const std::string& s, uint64_t& out) {
    if (s.empty()) {
        out = 0;
        return false;
    }
    char* end = nullptr;
    unsigned long long v = std::strtoull(s.c_str(), &end, 16);
    if (end == s.c_str() || *end != '\0') {
        out = 0;
        return false;
    }
    out = (uint64_t)v;
    return true;
}

int hexNibble(char ch) {
    if (ch >= '0' && ch <= '9') return ch - '0';
    if (ch >= 'a' && ch <= 'f') return ch - 'a' + 10;
    if (ch >= 'A' && ch <= 'F') return ch - 'A' + 10;
    return -1;
}

bool hexToAccountUid(const std::string& s, AccountUid& out) {
    if (s.size() != 32)
        return false;

    AccountUid uid{};
    for (int part = 0; part < 2; ++part) {
        uint64_t value = 0;
        for (int i = 0; i < 16; ++i) {
            int nibble = hexNibble(s[(size_t)(part * 16 + i)]);
            if (nibble < 0)
                return false;
            value = (value << 4) | (uint64_t)nibble;
        }
        uid.uid[part] = value;
    }

    if (!accountUidIsValid(&uid))
        return false;
    out = uid;
    return true;
}

const char* safeTag(const nxui::Widget* widget) {
    if (!widget || widget->tag().empty())
        return "<none>";
    return widget->tag().c_str();
}

std::string utf8Codepoint(uint32_t cp) {
    std::string out;
    if (cp <= 0x7F) {
        out.push_back((char)cp);
    } else if (cp <= 0x7FF) {
        out.push_back((char)(0xC0 | (cp >> 6)));
        out.push_back((char)(0x80 | (cp & 0x3F)));
    } else if (cp <= 0xFFFF) {
        out.push_back((char)(0xE0 | (cp >> 12)));
        out.push_back((char)(0x80 | ((cp >> 6) & 0x3F)));
        out.push_back((char)(0x80 | (cp & 0x3F)));
    } else {
        out.push_back((char)(0xF0 | (cp >> 18)));
        out.push_back((char)(0x80 | ((cp >> 12) & 0x3F)));
        out.push_back((char)(0x80 | ((cp >> 6) & 0x3F)));
        out.push_back((char)(0x80 | (cp & 0x3F)));
    }
    return out;
}

std::string buttonGlyph(nxui::Button button) {
    switch (button) {
        case nxui::Button::A: return utf8Codepoint(0xE0E0);
        case nxui::Button::B: return utf8Codepoint(0xE0E1);
        case nxui::Button::X: return utf8Codepoint(0xE0E2);
        case nxui::Button::Y: return utf8Codepoint(0xE0E3);
        case nxui::Button::L: return utf8Codepoint(0xE0E4);
        case nxui::Button::R: return utf8Codepoint(0xE0E5);
        case nxui::Button::ZL: return utf8Codepoint(0xE0E6);
        case nxui::Button::ZR: return utf8Codepoint(0xE0E7);
        case nxui::Button::Plus: return utf8Codepoint(0xE0F1);
        case nxui::Button::Minus: return utf8Codepoint(0xE0F2);
        case nxui::Button::LStick: return utf8Codepoint(0xE0C4);
        case nxui::Button::RStick: return utf8Codepoint(0xE0C5);
        default: return {};
    }
}

std::string dpadGlyph() {
    return utf8Codepoint(0xE0EA);
}

bool appEntriesRefreshEquivalent(const AppEntry& a, const AppEntry& b) {
    return a.id == b.id &&
           a.title == b.title &&
           a.titleId == b.titleId &&
           a.viewFlags == b.viewFlags &&
           a.userRequired == b.userRequired &&
           a.startupUserKnown == b.startupUserKnown &&
           a.startupUserAccount == b.startupUserAccount &&
           a.startupUserAccountOption == b.startupUserAccountOption &&
           a.kind == b.kind &&
           a.folderId == b.folderId &&
           a.folderPreviewCount == b.folderPreviewCount &&
           a.folderColorIndex == b.folderColorIndex &&
           a.folderCoverTitleId == b.folderCoverTitleId &&
           a.widgetId == b.widgetId &&
           a.widgetType == b.widgetType &&
           a.widgetColumns == b.widgetColumns &&
           a.widgetRows == b.widgetRows &&
           a.widgetAssetRef == b.widgetAssetRef;
}

bool gridModelsRefreshEquivalent(const GridModel& a, const GridModel& b) {
    if (a.count() != b.count())
        return false;
    for (int i = 0; i < a.count(); ++i) {
        if (!appEntriesRefreshEquivalent(a.at(i), b.at(i)))
            return false;
    }
    return true;
}

}


WiiUMenuApp::WiiUMenuApp(home::HomeCore& core)
    : m_homeCore(core),
      m_themeMusicTracks(core.audioServices().themeMusicTracks),
      m_customBgmTracks(core.audioServices().customBgmTracks),
      m_audio(core.audioServices().audio),
      m_accessibility(core.audioServices().accessibility),
      m_audioFuture(core.audioServices().loadFuture),
      m_audioStarted(core.audioServices().started),
      m_availablePresets(core.audioServices().availablePresets),
      m_presetChangePending(core.audioServices().presetChangePending),
      m_loadedSoundPreset(core.audioServices().loadedSoundPreset),
      m_pendingSoundPreset(core.audioServices().pendingSoundPreset),
      m_threadPool(core.threadPool()),
      m_launcher(core.launcher()),
      m_appLoader(core.catalog()),
      m_config(core.config()),
      m_steamGridDb(core.steamGridDb()) {
#ifdef SWITCHU_MENU
    const bool isSwitch = core.frontendSwitchActivation();
    const bool isColdBoot = (core.transitionReason() == switchu::smi::MenuTransitionReason::StartupBoot ||
                             core.transitionReason() == switchu::smi::MenuTransitionReason::Unknown ||
                             core.startMode() == switchu::smi::MenuStartMode::StartupBoot);
    m_fastReturnRequested = !isSwitch && (!isColdBoot || core.launcher().suspendedTitleId() != 0);
#endif
}
WiiUMenuApp::~WiiUMenuApp() {
    m_themeStartupGate.cancel();
    focusManager().onFocusChanged(nullptr);
    rootBox().clearChildren();
}

void WiiUMenuApp::setTutorialStartupFade(bool enabled) {
    m_tutorialStartupFade = enabled;
}

void WiiUMenuApp::setStartupConfig(const AppConfig& config) {
    m_config = config;
    m_startupConfigProvided = true;
}

#ifdef SWITCHU_MENU
void WiiUMenuApp::setStartupStatus(const switchu::smi::SystemStatus& status) {
    m_launcher.setStartupStatus(status.suspended_app_id, status.app_running);
    m_transitionOriginTick = status.transition_origin_tick;
    m_transitionReason = status.transition_reason;
    m_safeModeRequested = (status.boot_flags & switchu::smi::kStatusFlagSafeMode) != 0;
    m_safeModeNotice = (status.boot_flags & switchu::smi::kStatusFlagSafeModeNotice) != 0;
}

void WiiUMenuApp::setMenuMainTrace(uint64_t tick, uint32_t core) {
    m_menuMainTick = tick;
    m_menuMainCore = core;
}
#endif

bool WiiUMenuApp::presentInitialFrame(nxui::Renderer& ren) {
#ifdef SWITCHU_MENU
    if (!m_fastReturnRequested)
        return false;

    LeaveFrameImage image;
    if (LeaveFrameCache::load(m_leaveSession, image) && image.valid()
        && m_leaveSplashTex.loadFromPixels(app().gpu(), ren,
                                           image.rgba.data(), image.width, image.height)) {
        ren.drawTexture(&m_leaveSplashTex, {0.f, 0.f, 1280.f, 720.f});
        m_leaveSplashDrawn = true;
        m_leaveSplashPhase = LeaveSplashPhase::Hold;
        m_leaveSplashHoldRemaining = kLeaveSplashHoldDur;
        m_leaveSplashFade = 1.f;
        m_leaveMotionFreezePending = true;
        DebugLog::log("[leave] splash %dx%d page=%d folder=%u focus=%016lX",
                      image.width, image.height, m_leaveSession.page,
                      m_leaveSession.openFolderId,
                      static_cast<unsigned long>(m_leaveSession.focusTitleId));
        return true;
    }

    // No cached frame — still avoid pure black while onCreate runs.
    ren.drawRect({0.f, 0.f, 1280.f, 720.f}, nxui::Color(0.07f, 0.12f, 0.18f, 1.f));
    m_leaveSplashDrawn = true;
    m_leaveSplashPhase = LeaveSplashPhase::None;
    m_leaveSplashFade = 0.f;
    DebugLog::log("[leave] splash fallback solid");
    return true;
#else
    (void)ren;
    return false;
#endif
}

void WiiUMenuApp::scheduleLeaveCapture(std::function<void()> afterCapture,
                                       std::uint64_t previewSuspendedTitleId) {
    // Only title launch/resume should call this. System applets leave the last
    // title snapshot in place so AppletReturn keeps a matching splash+session.
    //
    // Preview the launching title as suspended before this frame renders so the
    // captured splash matches HOME after return (pulse on the new open title).
    if (previewSuspendedTitleId != 0)
        setSuspendedIconVisuals(previewSuspendedTitleId);

    if (m_leaveCapturePending) {
        if (!afterCapture)
            return;
        if (m_leaveCaptureAfter) {
            auto prev = std::move(m_leaveCaptureAfter);
            m_leaveCaptureAfter = [prev = std::move(prev),
                                   next = std::move(afterCapture)]() mutable {
                if (prev) prev();
                if (next) next();
            };
        } else {
            m_leaveCaptureAfter = std::move(afterCapture);
        }
        return;
    }
    m_leaveCapturePending = true;
    m_leaveCaptureAfter = std::move(afterCapture);
}

void WiiUMenuApp::setSuspendedIconVisuals(std::uint64_t titleId) {
    if (!m_grid)
        return;
    for (auto& icon : m_grid->allIcons())
        icon->setSuspended(titleId != 0 && icon->titleId() == titleId);
}

LeaveFrameSession WiiUMenuApp::captureLeaveSession() const {
    LeaveFrameSession session;
    session.valid = true;
    session.openFolderId = m_openFolderId;
    session.page = m_grid ? m_grid->currentPage() : 0;
    session.focusTitleId = 0;

    if (auto* cur = focusManager().current()) {
        if (cur->tag() == "glossy_icon")
            session.focusTitleId = static_cast<const GlossyIcon*>(cur)->titleId();
    }
    if (session.focusTitleId == 0 && m_grid) {
        const int idx = m_grid->focusedGlobalIndex();
        const auto& icons = m_grid->allIcons();
        if (idx >= 0 && idx < static_cast<int>(icons.size()) && icons[idx])
            session.focusTitleId = icons[idx]->titleId();
    }
    return session;
}

bool WiiUMenuApp::saveLeaveFrame(nxui::Renderer& ren) {
    std::vector<std::uint8_t> rgba;
    int width = 0;
    int height = 0;
    if (!ren.downloadFramebufferRgba(rgba, width, height, false)) {
        // Fall back to half resolution if full-res allocation failed under transient memory pressure
        if (!ren.downloadFramebufferRgba(rgba, width, height, true)) {
            DebugLog::log("[leave] framebuffer download failed");
            return false;
        }
    }

    const LeaveFrameSession session = captureLeaveSession();
    if (!LeaveFrameCache::save(session, rgba.data(), width, height)) {
        DebugLog::log("[leave] cache write failed");
        return false;
    }

    DebugLog::log("[leave] saved %dx%d page=%d folder=%u focus=%016lX",
                  width, height, session.page, session.openFolderId,
                  static_cast<unsigned long>(session.focusTitleId));
    return true;
}

void WiiUMenuApp::onAfterPresent(nxui::Renderer& ren) {
    if (!m_leaveCapturePending)
        return;

    m_leaveCapturePending = false;
    saveLeaveFrame(ren);
    if (m_leaveCaptureAfter) {
        auto after = std::move(m_leaveCaptureAfter);
        m_leaveCaptureAfter = {};
        after();
    }
}

void WiiUMenuApp::restoreLeaveSession() {
    if (!m_leaveSession.valid || !m_grid)
        return;

    const LeaveFrameSession session = m_leaveSession;
    m_leaveSession.valid = false;

    if (session.openFolderId != 0 && m_folderStore.find(session.openFolderId)) {
        m_requestedFolderId = session.openFolderId;
        m_folderOpenFocusTitleId = session.focusTitleId;
        openCapturedFolder();
        DebugLog::log("[leave] restored folder=%u focus=%016lX",
                      session.openFolderId,
                      static_cast<unsigned long>(session.focusTitleId));
        return;
    }

    if (session.page > 0)
        m_grid->setPage(session.page);

    if (session.focusTitleId != 0) {
        const int idx = findTitleIndex(session.focusTitleId);
        if (idx >= 0 && m_grid->focusGlobalIndex(idx)) {
            if (auto* focused = m_grid->focusManager().current())
                focusManager().setFocus(focused);
        }
    }

    DebugLog::log("[leave] restored page=%d focus=%016lX",
                  session.page, static_cast<unsigned long>(session.focusTitleId));
}

bool WiiUMenuApp::leaveSplashActive() const {
    return m_leaveSplashPhase != LeaveSplashPhase::None;
}

void WiiUMenuApp::setLeaveMotionFrozen(bool frozen) {
    if (m_leaveMotionFrozen == frozen)
        return;
    m_leaveMotionFrozen = frozen;

    if (m_background)
        m_background->setMotionPaused(frozen);
    if (m_cursor)
        m_cursor->setMotionPaused(frozen);
    if (m_pointerCursor)
        m_pointerCursor->setMotionPaused(frozen);
    if (m_grid) {
        for (auto& icon : m_grid->allIcons()) {
            if (icon)
                icon->setMotionPaused(frozen);
        }
    }
}

void WiiUMenuApp::updateLeaveSplashHandoff(float dt) {
    if (m_leaveMotionFreezePending && m_background) {
        setLeaveMotionFrozen(true);
        m_leaveMotionFreezePending = false;
        // Snap the cursor so the live frame under the splash matches focus.
        if (m_cursor && focusManager().current()) {
            m_cursor->moveTo(focusManager().current()->focusRect().expanded(4.f), 0.f);
            m_cursor->setVisible(true);
        }
    }

    if (m_leaveSplashPhase == LeaveSplashPhase::Hold) {
        m_leaveSplashHoldRemaining -= dt;
        if (m_leaveSplashHoldRemaining <= 0.f) {
            m_leaveSplashHoldRemaining = 0.f;
            m_leaveSplashPhase = LeaveSplashPhase::Fade;
            DebugLog::log("[leave] splash crossfade begin");
        }
        return;
    }

    if (m_leaveSplashPhase == LeaveSplashPhase::Fade) {
        m_leaveSplashFade = std::max(0.f, m_leaveSplashFade - dt / kLeaveSplashFadeDur);
        if (m_leaveSplashFade <= 0.f) {
            m_leaveSplashFade = 0.f;
            m_leaveSplashPhase = LeaveSplashPhase::None;
            m_leaveSplashTex = nxui::Texture();
            setLeaveMotionFrozen(false);
            DebugLog::log("[leave] splash handoff complete");
        }
    }
}

bool WiiUMenuApp::onCreate() {
    m_homeCore.setFrontendQuiesce([this]() {
        quiesceWritersForPowerAction();
    });
    m_homeCore.frontendStarted();
    if (m_homeCore.frontendSwitchActivation()) {
        // HomeNX D2: reached by a live switch. Fade in from black and ignore
        // input until the press that confirmed the switch is released.
        m_homeCore.frontendSwitchConsumed();
        m_switchWaitRelease = true;
        m_switchFadeIn = 1.f;
        DebugLog::log("[home] classic activated by frontend switch");
    }

#ifdef SWITCHU_MENU
    m_transitionOriginTick = m_homeCore.transitionOriginTick();
    m_transitionReason = m_homeCore.transitionReason();
    m_safeModeRequested = m_homeCore.safeModeRequested();
    m_safeModeNotice = m_homeCore.safeModeNotice();
    m_menuMainTick = m_homeCore.menuMainTick();
    m_menuMainCore = m_homeCore.menuMainCore();
#endif

    const uint64_t activityCreateStartTick = armGetSystemTick();
    auto initElapsedMs = [activityCreateStartTick]() -> unsigned long {
        return static_cast<unsigned long>(
            armTicksToNs(armGetSystemTick() - activityCreateStartTick) / 1000000ULL);
    };
    DebugLog::log("[init] onCreate enter");
    m_iconStreamer.setThreadPool(&m_threadPool);
    // Issue #4: the icons of the page shown last time, read while the catalogue
    // loads, so the grid is not a page of spinners after HOME or Cards.
    m_iconStreamer.beginSnapshotLoad();
    // A previous frontend may have entered safe mode on this shared config.
    // Reloading would overwrite its in-memory overrides while leaving the
    // safe flag set, preventing enterSafeMode() below from reapplying them.
    if (!m_startupConfigProvided && !m_config.safeMode())
        m_config.load();
    // Boot-guard safe mode keeps the built-in icons too.
    iconpack::setActive(m_config.safeMode() ? std::string() : m_config.iconPack);
#ifdef SWITCHU_MENU
    if (m_safeModeRequested) {
        // Repeated start-up crashes: run this session on the built-in theme with
        // no video wallpaper, no music and no third-party assets. In memory only;
        // config.json keeps the player's choices (AppConfig::save restores them).
        m_config.enterSafeMode();
        iconpack::setActive(std::string());
        DebugLog::log("[safe-mode] active: built-in theme, no music, no video wallpaper");
    }
#endif
#ifdef SWITCHU_MENU
    const bool isColdBoot = (m_transitionReason == switchu::smi::MenuTransitionReason::StartupBoot ||
                             m_transitionReason == switchu::smi::MenuTransitionReason::Unknown ||
                             m_homeCore.startMode() == switchu::smi::MenuStartMode::StartupBoot);
    const bool fastReturn = !m_switchWaitRelease && (!isColdBoot || (m_launcher.suspendedTitleId() != 0));
#else
    const bool fastReturn = false;
#endif
    m_fastReturnRequested = fastReturn;
    m_fastReturnStartupTick = fastReturn ? activityCreateStartTick : 0;
#ifdef SWITCHU_MENU
    DebugLog::log("[init] return mode: fastReturn=%d (reason=%u startMode=%u suspended=0x%016lX)",
                  fastReturn ? 1 : 0,
                  static_cast<unsigned>(m_transitionReason),
                  static_cast<unsigned>(m_homeCore.startMode()),
                  m_launcher.suspendedTitleId());
#else
    // The homebrew variant has no daemon and no start status to report.
    DebugLog::log("[init] return mode: fastReturn=%d", fastReturn ? 1 : 0);
#endif
    m_appLayoutMode = m_config.appLayoutMode;
#ifdef SWITCHU_MENU
    // Boot-guard safe mode keeps the built-in icons and the grid (see onCreate).
    if (m_safeModeRequested) {
        m_appLayoutMode = AppLayoutMode::Grid;
    }
#endif
    // Legacy IconGrid cards mode inside Classic is retired (HomeNX I3): migrate
    // to default Grid so Classic always displays the clean Classic UI.
    if (m_appLayoutMode == AppLayoutMode::Cards) {
        m_appLayoutMode = AppLayoutMode::Grid;
        m_config.appLayoutMode = AppLayoutMode::Grid;
        m_config.save();
    }
    applyGlassSharpness(m_config.glassSharpness);
    applyAppearanceOverrides(false);
    loadMenuLayout();
    // The menu is recreated on every return from a game, so this is also the
    // moment the session just played has to reach the grid. The first frame
    // sorts from the cache saved at launch; pdm is asked once the grid is up.
    m_playtimeRefreshQueued = m_config.sortMode == 4;
    if (!m_folderStore.load())
        DebugLog::log("[folders] store unavailable; continuing with an empty folder list");
    if (!m_widgetStore.load())
        DebugLog::log("[widgets] store unavailable; continuing with an empty widget list");
    normalizeWidgetPlacements();
    if (m_widgetStore.recentActivity().titleId != 0) {
        refreshRecentActivityDuration();
        auto storeCopy = m_widgetStore;
        m_threadPool.submit([storeCopy = std::move(storeCopy)]() {
            if (!storeCopy.save())
                DebugLog::log("[widgets] recent activity duration could not be saved");
        });
    }
    m_appLoader.setPendingTransform([this](std::vector<PendingApp>& apps) {
        applyMenuLayoutToPending(apps);
    });
    m_appLoader.setPrefetchIcons(!fastReturn);
    if (fastReturn)
        m_iconStreamer.startBurst(1.5f);
    // Catalog I/O is independent of font/GPU setup. Start it now so SD reads
    // and metadata parsing overlap with i18n, audio, and resource creation.
    m_appLoader.startAsync(m_threadPool);

    nxui::I18n::instance().initialize(std::string(SD_ASSETS) + "/i18n", "en-US");
    applyUiLanguage();
    m_homeCore.audioServices().configureAccessibility(
        m_config, nxui::I18n::instance().activeLanguageTag());

    if (m_config.soundPreset.rfind("package:", 0) != 0 &&
        m_config.soundPreset != kBuiltInSoundPreset)
        m_config.soundPreset = kBuiltInSoundPreset;

    if (m_fastReturnRequested && m_launcher.suspendedTitleId() != 0) {
        m_deferredBluetoothInitFrames = 120;
        DebugLog::log("[init] Bluetooth manager initialization deferred for fast return");
    } else {
        m_homeCore.startBluetoothAsync();
    }
    DebugLog::log("[init] Theme Shop HTTP runtime deferred until first request");

    DebugLog::log("[init] Config loaded (theme=%s, musicVol=%.2f, sfxVol=%.2f)",
                  m_config.themePreset.c_str(), m_config.musicVolume, m_config.sfxVolume);


    // How much room this process actually has, asked of the kernel rather than
    // assumed. The 32 MB image budget is a number chosen in nxui, not a limit
    // anything reported: if the process holds far more than it spends, theme
    // animations can be sharper, and if it does not, that settles it.
    {
        u64 total = 0, used = 0;
        const Result rt = svcGetInfo(&total, InfoType_TotalMemorySize, CUR_PROCESS_HANDLE, 0);
        const Result ru = svcGetInfo(&used,  InfoType_UsedMemorySize,  CUR_PROCESS_HANDLE, 0);
        if (R_SUCCEEDED(rt) && R_SUCCEEDED(ru)) {
            // O heap e o teto de verdade: toda imagem sai dele, junto com
            // framebuffers, fontes, icones e o heap do C++. Medido no console,
            // com 224 MB de heap o processo morria por volta de 108 MB de
            // imagem, ou seja o resto ocupava cerca de 115 MB.
            //
            // Entao o orcamento e o que sobra do heap concedido depois de
            // reservar essa parte, e nao um numero escolhido a mao: com 224 MB
            // reproduz os 112 de antes, com 352 MB sobe para 232.
#ifndef SWITCHU_HOMEBREW
            {
                constexpr uint64_t kNonImageReserve = 120ull * 1024ull * 1024ull;
                const uint64_t heap = g_switchuHeapSize;
                if (heap > kNonImageReserve + nxui::GpuDevice::kDefaultImageBudget)
                    nxui::GpuDevice::setImageBudget(heap - kNonImageReserve);
                DebugLog::log("[mem] heap concedido %.1f MB", heap / 1048576.0);
            }
#endif
            DebugLog::log("[mem] process has %.1f MB, using %.1f MB, %.1f MB free "
                          "-- image budget is %.1f MB of that",
                          total / 1048576.0, used / 1048576.0,
                          (double)(total - used) / 1048576.0,
                          nxui::GpuDevice::imageBudget() / 1048576.0);
        } else {
            DebugLog::log("[mem] svcGetInfo failed (total=0x%x used=0x%x)", rt, ru);
        }
    }

    DebugLog::log("[init] loadResources...");
    loadResources();
    DebugLog::log("[init] loadResources done at %lums", initElapsedMs());
    DebugLog::log("[init] buildGrid...");
    buildGrid();
    DebugLog::log("[init] buildGrid done at %lums", initElapsedMs());

    // Service workers own immutable configuration/theme snapshots, never this view.
    // Placed after buildGrid() so m_allPresets is populated before the snapshot is taken.
    m_homeCore.audioServices().startClassic(m_threadPool, m_config, m_allPresets);
    DebugLog::log("[init] Audio loading started or process audio reused");

    setupLockScreen();

#ifdef SWITCHU_DEBUG_UI
    m_debugOverlay = std::make_unique<DebugImGuiOverlay>();
    if (!m_debugOverlay->initialize(app().gpu(), app().renderer())) {
        DebugLog::log("[debug] ImGui overlay init failed");
        m_debugOverlay.reset();
    } else {
        DebugLog::log("[debug] ImGui overlay ready");
    }
#endif

#ifdef SWITCHU_MENU
    m_sysMsg.setCallback([this](SysAction a) { handleSystemAction(a); });
    {
        const Result evRc = appletGetPopInteractiveInDataEvent(&m_notifyEvent);
        m_notifyEventOk = R_SUCCEEDED(evRc);
        DebugLog::log("[init] async notifications via AppletStorage only (event rc=0x%X)", evRc);
    }

    const auto& initTrace = app().initializeTrace();
    switchu::smi::MenuReadyArgs ready{};
    ready.transition_origin_tick = m_transitionOriginTick;
    ready.menu_main_tick = m_menuMainTick;
    ready.initialize_start_tick = initTrace.initializeStartTick;
    ready.gpu_ready_tick = initTrace.gpuReadyTick;
    ready.renderer_ready_tick = initTrace.rendererReadyTick;
    ready.blank_frame_tick = initTrace.blankFrameTick;
    ready.activity_create_start_tick = activityCreateStartTick;
    ready.activity_create_end_tick = armGetSystemTick();
    ready.menu_main_core = m_menuMainCore;
    ready.activity_core = svcGetCurrentProcessorNumber();
    ready.catalog_count = static_cast<uint32_t>(m_model.count());
    switchu::menu::smi_cmd::menuReady(ready);

    app().setFirstFrameCallback([this](uint64_t firstInputTick, uint64_t firstFrameTick) {
        m_fastReturnRequested = false;
        // Application invokes this callback only after confirmLastFrame()
        // proved the first frame on a healthy queue; a queue fault never
        // reaches here. A requested exit can still reach this same tick, so
        // drop the optional work in that case as well; the first-frame
        // notification below stays unchanged.
        const std::string deferredStill = m_themeStartupGate.confirm(true);
        if (!app().isRunning()) {
            m_themeStartupGate.cancel();
            if (!deferredStill.empty())
                DebugLog::log("[theme-apply] deferred poster/still background dropped: exit requested before first frame");
        } else if (!deferredStill.empty() && m_background) {
            m_background->requestStillAsync(m_threadPool, deferredStill,
                                             switchu::wallpaper::StillContext::PressuredStart);
            if (!m_background->hasPendingStillFor(deferredStill)) {
                DebugLog::log("[theme-apply] deferred poster/still background request not accepted: %s",
                              deferredStill.c_str());
                m_themeVideoPosterOutcomeFailed = true;
                if (app().isRunning())
                    maybeTryThemeSequenceFallback();
            } else {
                m_deferredStillRequestedPath = deferredStill;
                DebugLog::log("[theme-apply] deferred poster/still background requested after first-frame confirmation: %s",
                              deferredStill.c_str());
            }
        }
        switchu::smi::MenuFirstFrameArgs first{};
        first.transition_origin_tick = m_transitionOriginTick;
        first.first_input_tick = firstInputTick;
        first.first_frame_tick = firstFrameTick;
        first.image_memory_bytes = app().gpu().imageMemoryUsed();
        first.core = svcGetCurrentProcessorNumber();
        first.catalog_count = static_cast<uint32_t>(m_model.count());
        switchu::menu::smi_cmd::menuFirstFrame(first);
    });
#endif

    DebugLog::log("[init] DONE total=%lums fastReturn=%d",
                  initElapsedMs(), fastReturn ? 1 : 0);
    return true;
}

// Blocks until this process has no disk write outstanding. Called before a
// power request is handed to the daemon, so nothing of ours is mid-write when
// the console goes down. Deliberately does not ask the applet to exit: doing
// that made the daemon see no menu running and relaunch it into the middle of
// the reboot, leaving the console black and needing RCM.
// Config snapshot written on the pool, in submission order (the previous one
// is collected first). For automatic saves that happen while the HOME screen
// is running; quiesce, switch and teardown collect the future. A generation
// counter ensures an older in-flight snapshot never overwrites a newer save.
void WiiUMenuApp::queueConfigSave() {
    if (m_configSaveFuture.valid() &&
        m_configSaveFuture.wait_for(std::chrono::seconds(0)) == std::future_status::ready) {
        try { m_configSaveFuture.get(); } catch (...) {}
    }
    const std::uint64_t gen = ++m_configSaveGen;
    if (m_threadPool.acceptingTasks()) {
        try {
            m_configSaveFuture = m_threadPool.submit([this, gen, cfg = m_config.snapshotForSave()]() {
                if (gen != m_configSaveGen.load())
                    return;
                cfg.save();
            });
            return;
        } catch (...) {
            m_configSaveFuture = {};
        }
    }
    saveConfigSync(nullptr);
}

void WiiUMenuApp::saveConfigSync(const char* why) {
    ++m_configSaveGen;
    if (m_configSaveFuture.valid() &&
        m_configSaveFuture.wait_for(std::chrono::seconds(0)) == std::future_status::ready) {
        try { m_configSaveFuture.get(); } catch (...) {}
    }
    m_config.prepareForSave();
    m_config.save();
#ifdef SWITCHU_MENU
    if (why)
        switchu::commitSdCard(why);
#endif
}

void WiiUMenuApp::quiesceWritersForPowerAction() {
    m_browserFetch.stop();
    m_launcherFetch.stop();
    stopLauncherHomebrewJob();
    if (m_configSaveFuture.valid())
        m_configSaveFuture.get();
    if (m_themePackageTransferFuture.valid()) {
        // Stop at the installer's next safe point (it never cancels while
        // replacing the installed theme) instead of finishing a download.
        if (m_themePackageTransfer)
            m_themePackageTransfer->cancel.store(true, std::memory_order_release);
        m_themePackageTransferFuture.wait();
    }
    if (m_gameArtworkSaveFuture.valid())
        m_gameArtworkSaveFuture.wait();
    if (m_layoutDirty)
        saveMenuLayout();

    // Waiting for the writes is not the same as the card having them. fsdev
    // returns before the FAT is updated, so a reboot here leaves the card
    // inconsistent -- hekate then comes up unable to find nyx, and the CFW
    // files have to be restored by hand. Reported after rebooting from the
    // power menu, more than once.
    //
    // This function exists to be the last thing that runs before power is cut,
    // which makes it the one place the commit cannot be skipped.
    switchu::commitSdCard("power action");

    DebugLog::log("[menu] writers quiesced and card committed for power action");
}


void WiiUMenuApp::maybeTryThemeSequenceFallback() {
    if (!m_background || m_themeSequenceFallbackPaths.empty())
        return;
    const bool posterStillPending = !m_deferredStillRequestedPath.empty() &&
        m_background->hasPendingStillFor(m_deferredStillRequestedPath);
    const bool videoStillPending =
        m_deferredVideoWallpaperFrames > 0 && !m_deferredVideoWallpaperPath.empty();
    if (!switchu::startup::sequenceFallbackMayRun(
            m_themeSequenceFallbackPending, app().isRunning(), m_themeVideoExpected,
            m_themeVideoPosterOutcomeFailed, m_themeVideoOutcomeFailed,
            posterStillPending, videoStillPending))
        return;
    m_themeSequenceFallbackPending = false;
    const bool loaded = m_background->loadImageSequence(
        app().gpu(), app().renderer(), m_themeSequenceFallbackPaths,
        m_themeSequenceFallbackFps);
    DebugLog::log("[theme-apply] background frame sequence fallback loaded=%d", loaded ? 1 : 0);
    if (loaded) {
        m_backgroundImageLoaded = true;
        m_loadedBackgroundImagePath = m_themeSequenceFallbackStatePath;
    }
}

void WiiUMenuApp::onDestroy() {
    // Teardown/early exit cancels any first-frame-deferred poster/still.
    m_themeStartupGate.cancel();
    m_deferredStillRequestedPath.clear();
    m_homeCore.setFrontendQuiesce(nullptr);
    // The look overrides are Classic's; Cards draws with its own glass.
    nxui::Appearance::get().reset();
#ifdef SWITCHU_MENU
    // The trace belongs to HomeCore: it stamps the HTTP/Bluetooth teardown in
    // the Services phase and sends MenuClosing in ProcessExit.
    auto& closingTrace = m_homeCore.closingTrace();
    const auto& shutdownTrace = app().shutdownTrace();
    closingTrace.shutdown_start_tick = shutdownTrace.shutdownStartTick;
    closingTrace.gpu_drain_start_tick = shutdownTrace.gpuDrainStartTick;
    closingTrace.gpu_drain_end_tick = shutdownTrace.gpuDrainEndTick;
    closingTrace.on_destroy_start_tick = shutdownTrace.activityDestroyStartTick;
    if (m_notifyEventOk) {
        eventClose(&m_notifyEvent);
        m_notifyEventOk = false;
    }
#endif
    // Wake this frontend's libcurl transfers before the worker pool drains.
    // Without this, a stalled package transfer can hold the outgoing menu
    // process for its 30-second low-speed window. Scoped, not terminal: a
    // frontend switch must leave the network usable for the next frontend.
    m_homeCore.frontendStopping();
    // The NTP callbacks capture this activity (auto sync) or its Settings
    // screen (manual sync) and run on the NTP thread; a live switch destroys
    // both while the query may still be running (HomeNX D2).
    switchu::services::NtpClient::detachCallback();
#ifdef SWITCHU_MENU
    closingTrace.http_cancel_done_tick = armGetSystemTick();
#endif

    finishAudioLoad(true);
#ifdef SWITCHU_MENU
    m_homeCore.playtime().cancel();
#endif
    m_homeCore.status().cancel();
    // Before C5b the scrape was cancelled and joined by this Activity's
    // destructor; keep stopping it when the frontend leaves.
    // The activity log scan walks ~2000 pdm events; a switch made right after
    // it started waited ~0.5 s for it in waitForIdle below.
    m_activityLogManager.cancel();
    m_steamGridDb.cancelAndWait();
    if (m_steamGridDbBackdrop)
        m_steamGridDbBackdrop->cancel();
    // The transform captures this frontend; the Core keeps the loader.
    m_appLoader.setPendingTransform({});
    m_iconStreamer.cancelPending();
    m_browserFetch.stop();
    m_launcherFetch.stop();
    stopLauncherHomebrewJob();

    // Release frontend-owned background media (frames, arena, video player)
    // on the render thread before Activity destruction so GPU image memory
    // returns to baseline (C6).
    if (m_background)
        m_background->clearImage();

    // Theme Shop, Gallery, metadata, icon, and artwork work all shares this
    // pool.  The old order stopped libcurl/Bluetooth first and relied on the
    // ThreadPool destructor much later to join workers.  A launch immediately
    // after Theme Shop/Gallery activity could therefore tear down a runtime
    // while one of those workers was still using it.  Drain while every owner
    // is still alive; normal launch animation time already absorbs this wait.
    const uint64_t workerDrainStartTick = armGetSystemTick();
    m_threadPool.waitForIdle();
    const uint64_t workerDrainUs =
        (armGetSystemTick() - workerDrainStartTick) * 1'000'000ULL /
        armGetSystemTickFreq();
    DebugLog::log("[menu] handoff workers quiesced in %llu us",
                  (unsigned long long)workerDrainUs);
#ifdef SWITCHU_MENU
    closingTrace.worker_drain_done_tick = armGetSystemTick();
#endif

#ifdef SWITCHU_MENU
    // Remember where we were. Returning from a suspended game already jumps to
    // its page, but closing a game outright or opening an applet suspends
    // nothing, and the menu came back on page one every time. Recorded as a
    // title rather than a page number: the grid can be rebuilt at a different
    // width between leaving and coming back, and the page number would then
    // point somewhere else. A switch to another frontend (Cards) has already
    // saved the new homeStyle; do not write an extra snapshot during the switch.
    if (m_grid && m_grid->iconsPerPage() > 0 && !app().activityChangePending()) {
        const int first = m_grid->currentPage() * m_grid->iconsPerPage();
        if (first >= 0 && first < m_model.count()) {
            const std::uint64_t anchor = m_model.at(first).titleId;
            if (anchor != m_config.lastPageTitleId) {
                m_config.lastPageTitleId = anchor;
                saveConfigSync("last page");
            }
        }
    }
#endif

#ifdef SWITCHU_MENU
    closingTrace.state_persist_done_tick = armGetSystemTick();
#endif

#ifdef SWITCHU_DEBUG_UI
    if (m_debugOverlay) {
        m_debugOverlay->shutdown(app().gpu());
        m_debugOverlay.reset();
    }
#endif

    stopEditGhost();

    // HTTP runtime, Bluetooth and the MenuClosing notification are
    // process-lifetime services finalized by HomeCore (Services/ProcessExit).
    if (m_layoutDirty)
        saveMenuLayout();
    // Stop only this view's speech; the engine and mixer belong to HomeCore.
    m_accessibility.cancelAnnouncement();
}

void WiiUMenuApp::loadResources() {
    DebugLog::log("[init] loadResources: regular font");
    std::string fontPath = std::string(SD_ASSETS) + "/fonts/DejaVuSans.ttf";
    if (m_fontNormal.load(app().gpu(), app().renderer(), fontPath, 24))
        m_loadedRegularFontPath = fontPath;
    if (m_fontSmall.load(app().gpu(), app().renderer(), fontPath, 18))
        m_loadedSmallFontPath = fontPath;
    m_fontIcons.load(app().gpu(), app().renderer(), std::string(SD_ASSETS) + "/fonts/switch_icons.ttf", 24);

    // loadStaticTextures() also owns the gamecard badge. The 1.2 merge added it
    // with the page-arrow and battery-widget textures inside, but never called
    // it from the retained fork loadResources(), so those textures stayed
    // invalid: renderPageArrows() bails on !texture.valid(), which is why the
    // ZL/ZR page arrows never appeared on hardware.
    loadStaticTextures();

    m_appLoader.finalize(m_model, m_iconStreamer);
    // AppListLoader owns the initial native-icon setup.  Install the optional
    // Gallery lookup immediately afterwards so custom covers work after a
    // cold start too, not only after a sort or refresh rebuild.
    m_iconStreamer.setArtworkDataLoader(gallery::GameArtworkStore::loadCover);
}

void WiiUMenuApp::ensureClockFont() {
    if (m_fontClock.valid()) return;
    std::string fontPath = std::string(SD_ASSETS) + "/fonts/DejaVuSans.ttf";
    m_fontClock.load(app().gpu(), app().renderer(), fontPath, 72);
}


std::string WiiUMenuApp::sortModeLabel() const {
    auto& i18n = nxui::I18n::instance();
    switch (m_config.sortMode) {
        case 1:  return i18n.tr("hint.sort_alpha", "A-Z");
        case 2:  return i18n.tr("hint.sort_recent", "Recent");
        case 3:  return i18n.tr("hint.sort_favorites", "Favorites");
        case 4:  return i18n.tr("hint.sort_playtime", "Most played");
        default: return i18n.tr("hint.sort_custom", "My order");
    }
}

void WiiUMenuApp::cycleSortMode() {
#ifdef SWITCHU_MENU
    if (m_editMode) return;
    m_config.sortMode = (m_config.sortMode + 1) % AppConfig::kSortModeCount;
    saveConfigSync("sort mode");
    DebugLog::log("[menu] sort mode -> %d", m_config.sortMode);

    // Rebuilt in place so the change is visible at once. The hand-made layout
    // on disk is never rewritten by this, so coming back to it returns what
    // the owner actually arranged.
    m_audio.playSfx(Sfx::Navigate);
    reflowHomeGrid();
    // Most played sorts from the cache straight away, so R answers at once,
    // and asks pdm again behind it. The cache is only as fresh as the last
    // time this mode was in use; pollPlaytimeRefresh() re-sorts if pdm
    // disagrees with it.
    if (m_config.sortMode == 4)
        requestPlaytimeRefresh("sort mode");
#endif
}

void WiiUMenuApp::requestPlaytimeRefresh(const char* reason) {
#ifdef SWITCHU_MENU
    // Started by the next pollPlaytimeRefresh(), from onUpdate, rather than
    // here: callers are in the middle of a rebuild or a notification pass.
    DebugLog::log("[playtime] refresh requested (%s)", reason);
    m_playtimeRefreshQueued = true;
#else
    (void)reason;
#endif
}

void WiiUMenuApp::pollPlaytimeRefresh() {
#ifdef SWITCHU_MENU
    if (m_homeCore.playtime().syncProfile(m_config)) {
        m_playtimeRefreshQueued = true;
        m_playtimeResortPending = true;
    }
    if (m_homeCore.playtime().running()) {
        const int changed = m_homeCore.playtime().poll(m_config);
        if (changed < 0)
            return; // batch still running, as before C5a
        if (changed > 0 && m_config.sortMode == 4)
            m_playtimeResortPending = true;
    }

    if (m_playtimeResortPending && m_grid) {
        if (m_config.sortMode != 4) {
            m_playtimeResortPending = false;
        } else if (m_openFolderId != 0) {
            // A folder keeps its own order. closeFolder() recomposes the root,
            // and that reads the cache just updated.
            m_playtimeResortPending = false;
            applyPlaytimeBadges();
        } else if (focusRoot() == &rootBox() && !m_editMode &&
                   !(m_launchAnim && m_launchAnim->isPlaying())) {
            // Held back while anything else owns input: a rebuild moves focus
            // to the grid and frees every icon, and edit mode and the launch
            // animation both hold on to one.
            m_playtimeResortPending = false;
            GridModel model = buildRootFolderModel();
            bool sameOrder = model.count() == m_model.count();
            for (int i = 0; sameOrder && i < model.count(); ++i)
                sameOrder = model.at(i).titleId == m_model.at(i).titleId;
            if (sameOrder) {
                applyPlaytimeBadges();
            } else {
                std::uint64_t focused = 0;
                if (auto* current = m_grid->focusManager().current();
                    current && current->tag() == "glossy_icon")
                    focused = static_cast<GlossyIcon*>(current)->titleId();
                applyDisplayModel(std::move(model), focused, false);
                if (m_layoutDirty) saveMenuLayout();
            }
            DebugLog::log("[playtime] grid %s", sameOrder ? "badges updated" : "re-sorted");
        }
    }

    if (!m_playtimeRefreshQueued)
        return;
    // Only once the catalogue is in and the first page has had its uploads:
    // the batch holds one of the pool's two workers for a round trip per title,
    // and the icons on screen come first.
    if (!m_grid || m_allApps.empty() || m_asyncRefreshPending ||
        m_deferredInitialAssetFrames > 0)
        return;
    m_playtimeRefreshQueued = false;

    // Only what can have changed. A title's play time moves when it is played,
    // so the titles opened since the cache was last confirmed, the one still
    // suspended, and anything with no figure yet are the whole set -- usually
    // one query instead of a hundred and seventeen. The opened-since test uses
    // the launch sequence rather than lastPageTitleId: that is the first icon
    // of the page the grid was on, not the game that was played, and a game
    // closed outright suspends nothing. Asking for all of them cost 29
    // seconds on a console with that many, measured in its own log, and the
    // handoff to a game waits for this pool: launching or resuming during those
    // seconds left the launch animation frozen on screen for as long as the
    // batch had left to run.
    std::vector<std::uint64_t> titleIds;
    titleIds.reserve(m_allApps.size());
    const std::uint64_t suspended = m_launcher.suspendedTitleId();
    const std::uint64_t checkedUpTo = m_config.playtimeCheckedSequence;
    for (const auto& app : m_allApps) {
        if (!app.isApplication() || app.titleId == 0)
            continue;
        if (app.titleId == suspended || !m_config.hasPlaytime(app.titleId) ||
            m_config.lastOpenedAt(app.titleId) > checkedUpTo)
            titleIds.push_back(app.titleId);
    }
    if (titleIds.empty())
        return;

    // A suspended title is still accruing time, so the batch must not confirm
    // its launch: it stays in the set until it has exited.
    std::uint64_t confirms = m_config.lastOpenedSequence;
    if (suspended != 0) {
        const std::uint64_t openedAt = m_config.lastOpenedAt(suspended);
        if (openedAt != 0 && openedAt - 1 < confirms)
            confirms = openedAt - 1;
    }
    m_homeCore.playtime().start(m_threadPool, std::move(titleIds), confirms);
#endif
}

std::string WiiUMenuApp::playtimeBadgeFor(const AppEntry& entry) const {
    // Only in the view the number orders. Everywhere else it would be clutter
    // on every icon, answering a question nobody asked of that view.
    if (m_config.sortMode != 4 || !entry.isApplication())
        return {};
    return switchu::menu::playtime::formatCompact(m_config.playtimeOf(entry.titleId));
}

void WiiUMenuApp::applyPlaytimeBadges() {
    if (!m_grid)
        return;
    const auto& icons = m_grid->allIcons();
    for (int i = 0; i < m_model.count() && i < static_cast<int>(icons.size()); ++i) {
        if (icons[static_cast<std::size_t>(i)])
            icons[static_cast<std::size_t>(i)]->setPlaytimeBadge(
                playtimeBadgeFor(m_model.at(i)));
    }
}


void WiiUMenuApp::loadStaticTextures() {
    DebugLog::log("[init] loadResources: static textures");
    // Each icon from the active icon pack when it carries one (iconpack::resolve
    // falls back to the built-in file).
    const std::string iconDir = std::string(SD_ASSETS) + "/icons/";
    auto icon = [&](const char* file) { return iconpack::resolve(file, iconDir + file); };
    std::string gameCardPath = icon("gamecard.png");
    if (decoded_assets::load(m_gameCardTex, app().gpu(), app().renderer(), gameCardPath))
        m_loadedGameCardPath = gameCardPath;

    std::string usbBadgePath = icon("badge_usb.png");
    if (decoded_assets::load(m_usbBadgeTex, app().gpu(), app().renderer(), usbBadgePath))
        m_loadedUsbBadgePath = usbBadgePath;

    decoded_assets::load(m_arrowTexLeft, app().gpu(), app().renderer(), icon("page_arrow_left.png"));
    decoded_assets::load(m_arrowTexRight, app().gpu(), app().renderer(), icon("page_arrow_right.png"));
    decoded_assets::load(m_batteryConsoleTex, app().gpu(), app().renderer(), icon("widget_battery_switch.png"));
    decoded_assets::load(m_batteryJoyconLeftTex, app().gpu(), app().renderer(), icon("widget_battery_joycon_left.png"));
    decoded_assets::load(m_batteryJoyconRightTex, app().gpu(), app().renderer(), icon("widget_battery_joycon_right.png"));
    decoded_assets::load(m_batteryControllerTex, app().gpu(), app().renderer(), icon("widget_battery_controller.png"));

    if (m_appLayoutMode == AppLayoutMode::Xmb) {
        ensureXmbTextures();
    } else if (m_appLayoutMode == AppLayoutMode::Metro) {
        ensureMetroTextures();
    }
}

void WiiUMenuApp::ensureXmbTextures() {
    if (m_xmbAlbumTex.valid() && m_xmbIconGen == iconpack::generation()) return;
    m_xmbIconGen = iconpack::generation();
    const std::string iconsBase = std::string(SD_ASSETS) + "/icons/";
    auto icon = [&](const char* file) { return iconpack::resolve(file, iconsBase + file); };
    decoded_assets::load(m_xmbAlbumTex, app().gpu(), app().renderer(), icon("album.png"));
    decoded_assets::load(m_xmbSettingsTex, app().gpu(), app().renderer(), icon("settings.png"));
    decoded_assets::load(m_xmbControllersTex, app().gpu(), app().renderer(), icon("controller.png"));
    decoded_assets::load(m_xmbPowerTex, app().gpu(), app().renderer(), icon("power.png"));
    decoded_assets::load(m_xmbThemesTex, app().gpu(), app().renderer(), icon("themes.png"));
    decoded_assets::load(m_xmbMiiTex, app().gpu(), app().renderer(), icon("mii_editor.png"));
    decoded_assets::load(m_xmbMediaCenterTex, app().gpu(), app().renderer(), icon("media_center.png"));
    decoded_assets::load(m_xmbNetworkTex, app().gpu(), app().renderer(), icon("network.png"));
    decoded_assets::load(m_xmbBrowserTex, app().gpu(), app().renderer(), icon("browser.png"));
    decoded_assets::load(m_xmbHomebrewTex, app().gpu(), app().renderer(), icon("homebrew.png"));
    DebugLog::log("[xmb-icons] album=%d settings=%d controllers=%d power=%d themes=%d mii=%d media=%d network=%d homebrew=%d",
                  m_xmbAlbumTex.valid() ? 1 : 0,
                  m_xmbSettingsTex.valid() ? 1 : 0,
                  m_xmbControllersTex.valid() ? 1 : 0,
                  m_xmbPowerTex.valid() ? 1 : 0,
                  m_xmbThemesTex.valid() ? 1 : 0,
                  m_xmbMiiTex.valid() ? 1 : 0,
                  m_xmbMediaCenterTex.valid() ? 1 : 0,
                  m_xmbNetworkTex.valid() ? 1 : 0,
                  m_xmbHomebrewTex.valid() ? 1 : 0);
}

void WiiUMenuApp::ensureMetroTextures() {
    if (m_metroThemesTex.valid()) return;
    const std::string metroIconsBase = std::string(SD_ASSETS) + "/icons/metro/";
    m_metroThemesTex.loadFromFile(app().gpu(), app().renderer(), metroIconsBase + "theming.png");
    m_metroControllersTex.loadFromFile(app().gpu(), app().renderer(), metroIconsBase + "controllers.png");
    m_metroAlbumTex.loadFromFile(app().gpu(), app().renderer(), metroIconsBase + "album.png");
    m_metroMusicTex.loadFromFile(app().gpu(), app().renderer(), metroIconsBase + "music.png");
    m_metroSettingsTex.loadFromFile(app().gpu(), app().renderer(), metroIconsBase + "settings.png");
    m_metroHomebrewTex.loadFromFile(app().gpu(), app().renderer(), metroIconsBase + "homebrewmenu.png");
    DebugLog::log("[metro-icons] themes=%d controllers=%d album=%d music=%d settings=%d homebrew=%d",
                  m_metroThemesTex.valid() ? 1 : 0,
                  m_metroControllersTex.valid() ? 1 : 0,
                  m_metroAlbumTex.valid() ? 1 : 0,
                  m_metroMusicTex.valid() ? 1 : 0,
                  m_metroSettingsTex.valid() ? 1 : 0,
                  m_metroHomebrewTex.valid() ? 1 : 0);
}

void WiiUMenuApp::buildUserAvatarBar(bool loadImmediately) {
    m_userAvatarButtons.clear();
    m_allUserAvatars.clear();

    if (!m_userAvatarBar) {
        m_userAvatarBar = std::make_shared<nxui::Box>(nxui::Axis::ROW);
        m_userAvatarBar->setMarginTop(17.f);
        m_userAvatarBar->setGap(10.f);
        m_userAvatarBar->setShrink(0.f);
        m_userAvatarBar->setSize(0.f, 56.f);
        m_userAvatarBar->setTag("userAvatarBar");
        m_userAvatarBar->setWireframeEnabled(false);
    } else {
        m_userAvatarBar->clearChildren();
        m_userAvatarBar->setSize(0.f, 56.f);
    }

    m_pendingProfileUids.clear();
    m_pendingProfileIndex = 0;
    if (!loadImmediately && m_fastReturnRequested) {
        auto state = std::make_shared<DeferredProfileList>();
        m_deferredProfileList = state;
        m_deferredProfileListFuture = m_threadPool.submit([state]() {
            AccountUid uids[8] = {};
            s32 count = 0;
            state->result = accountListAllUsers(uids, 8, &count);
            if (R_SUCCEEDED(state->result) && count > 0)
                state->uids.assign(uids, uids + count);
        });
        DebugLog::log("[profiles] account enumeration deferred off fast-return path");
        return;
    }

    AccountUid uids[8] = {};
    s32 count = 0;
    Result rc = accountListAllUsers(uids, 8, &count);
    DebugLog::log("[profiles] accountListAllUsers rc=0x%X count=%d", rc, count);
    if (R_SUCCEEDED(rc) && count > 0)
        m_pendingProfileUids.assign(uids, uids + count);

    if (loadImmediately) {
        while (m_pendingProfileIndex < m_pendingProfileUids.size())
            loadNextUserAvatar();
        appendAddUserButton();
    } else if (!m_pendingProfileUids.empty()) {
        m_deferredProfileFrames = 1;
        DebugLog::log("[profiles] %d avatars deferred until after first frame", count);
    } else {
        appendAddUserButton();
    }
}

void WiiUMenuApp::appendAddUserButton() {
    if (!m_userAvatarBar || m_pendingProfileUids.size() >= 8) {
        if (m_userAvatarBar && !m_bell) {
            m_bell = std::make_shared<NotificationBell>();
            m_bell->setSize(56.f, 56.f);
            m_bell->setFont(&m_fontSmall);
            m_bell->setTheme(&m_theme);
            m_bell->setUnread(notifications::unreadCount());
            m_bell->setOnActivate([this]() {
                openNotifications();
            });
            m_userAvatarBar->addChild(m_bell);
            wireUserAvatarNavigation();
            layoutTopHud();
        }
        return;
    }
    // No "+" tile in the bar any more: the top bar shows a single account and
    // the profile carousel it opens has the "+" tile for creating one.
    if (!m_bell) {
        m_bell = std::make_shared<NotificationBell>();
        m_bell->setSize(56.f, 56.f);
        m_bell->setFont(&m_fontSmall);
        m_bell->setTheme(&m_theme);
        m_bell->setUnread(notifications::unreadCount());
        m_bell->setOnActivate([this]() {
            openNotifications();
        });
        m_userAvatarBar->addChild(m_bell);
    }

    wireUserAvatarNavigation();
    layoutTopHud();
    DebugLog::log("[profiles] account bar complete accounts=%d",
                  static_cast<int>(m_allUserAvatars.size()));
}

// One avatar in the top bar: the default profile (Settings, or X on a tile of
// the profile carousel) when it is set and still exists, else the first
// account. Every account keeps its button in m_allUserAvatars; only the shown
// one is a child of the bar.
void WiiUMenuApp::refreshShownUserAvatar() {
    if (!m_userAvatarBar || m_allUserAvatars.empty())
        return;

    std::shared_ptr<UserAvatarButton> chosen = m_allUserAvatars.front();
    AccountUid defaultUid{};
    if (m_config.defaultProfileEnabled && hexToAccountUid(m_config.defaultProfileUid, defaultUid)) {
        for (const auto& avatar : m_allUserAvatars) {
            const AccountUid uid = avatar->uid();
            if (std::memcmp(&uid, &defaultUid, sizeof(AccountUid)) == 0) {
                chosen = avatar;
                break;
            }
        }
    }
    if (m_userAvatarButtons.size() == 1 && m_userAvatarButtons.front() == chosen)
        return;

    bool hadFocus = false;
    for (const auto& old : m_userAvatarButtons) {
        if (focusManager().current() == old.get())
            hadFocus = true;
        m_userAvatarBar->removeChild(old.get());
    }
    m_userAvatarButtons.assign(1, chosen);
    // The avatar goes before the bell.
    if (m_bell)
        m_userAvatarBar->removeChild(m_bell.get());
    m_userAvatarBar->addChild(chosen);
    if (m_bell)
        m_userAvatarBar->addChild(m_bell);

    wireUserAvatarNavigation();
    layoutTopHud();
    if (hadFocus)
        focusManager().setFocus(chosen.get());
}

void WiiUMenuApp::layoutTopHud() {
    if (!m_topHud || m_appLayoutMode == AppLayoutMode::Metro)
        return;

    constexpr float kAvatarSize = 56.f;
    constexpr float kAvatarGap = 10.f;
    constexpr float kAvatarTop = 17.f;
    constexpr float kMinAvatarSize = 32.f;
    constexpr float kSpanInset = 14.f;
    constexpr float kClusterGap = 14.f;

    const bool line = isCarouselLayout();
    const float count = static_cast<float>(m_userAvatarButtons.size() + (m_bell ? 1 : 0));
    const bool clusterShown = m_topCenterCluster && m_topCenterCluster->isVisible();
    const float clusterWidth = clusterShown ? m_topCenterCluster->rect().width : 0.f;
    float spanX = SidebarManager::dynamicLineGapLeft() + kSpanInset;
    float spanWidth = SidebarManager::dynamicLineGapRight() - kSpanInset - spanX;

    float size = kAvatarSize;
    float gap = kAvatarGap;
    if (line) {
        // One row from the clock to the battery: both sidebar groups, the
        // profiles, the bell and the centre cluster share the real space
        // between them with one common size. The old fixed group positions
        // assumed three buttons per side; with five they ran under the
        // profiles and the battery and some were hidden.
        constexpr float kLineCenterY = 45.f;
        constexpr float kLineGap = 6.f;
        constexpr float kLineMinSize = 34.f;
        constexpr float kClockRight = 174.f;  // clock: margin 24, width 150
        constexpr float kBatteryLeft = 1106.f; // battery: width 150, margin 24
        const float lo = kClockRight + kClusterGap;
        const float hi = kBatteryLeft - kClusterGap;
        const float sideCount = static_cast<float>(m_sidebar.leftButtons().size() +
                                                   m_sidebar.rightButtons().size());
        const float units = sideCount + count;
        const int groups = (m_sidebar.leftButtons().empty() ? 0 : 1) + (m_sidebar.rightButtons().empty() ? 0 : 1) +
                           (count > 0.f ? 1 : 0) + (clusterShown ? 1 : 0);
        const float groupGaps = static_cast<float>(std::max(0, groups - 1)) * kClusterGap;
        const float innerGaps = std::max(0.f, units - static_cast<float>(groups - (clusterShown ? 1 : 0))) * kLineGap;
        // Gap first (tight as soon as the full size does not fit), then the
        // size that fits. Never under kLineMinSize: past that (many profiles)
        // the centre group shrinks its own gap instead of covering the strip.
        const float wideGaps = std::max(0.f, units - static_cast<float>(groups - (clusterShown ? 1 : 0))) * kAvatarGap;
        const bool wideFits = units * kAvatarSize + wideGaps + clusterWidth + groupGaps <= hi - lo;
        gap = wideFits ? kAvatarGap : kLineGap;
        if (units > 0.f && !wideFits)
            size = std::floor((hi - lo - clusterWidth - groupGaps - innerGaps) / units);
        size = std::clamp(size, kLineMinSize, kAvatarSize);
        m_sidebar.placeDynamicLine(lo, hi, size, gap, kLineCenterY);
        spanX = m_sidebar.leftButtons().empty() ? lo : m_sidebar.placedLeftEnd() + kClusterGap - kSpanInset;
        const float spanEnd = m_sidebar.rightButtons().empty() ? hi : m_sidebar.placedRightStart() - kClusterGap + kSpanInset;
        spanX += kSpanInset;
        spanWidth = spanEnd - kSpanInset - spanX;
    }

    for (const auto& avatar : m_userAvatarButtons) {
        avatar->setSize(size, size);
        avatar->setMinWidth(size);
        avatar->setMinHeight(size);
        avatar->setCornerRadius(size * 0.5f);
    }
    if (m_bell) {
        m_bell->setSize(size, size);
        m_bell->setCornerRadius(size * 0.5f);
    }
    float barWidth = count > 0.f ? count * size + (count - 1.f) * gap : 0.f;
    if (line && count > 1.f) {
        const float room = spanWidth - (clusterShown ? clusterWidth + kClusterGap : 0.f);
        if (barWidth > room) {
            gap = std::max(0.f, (room - count * size) / (count - 1.f));
            barWidth = count * size + (count - 1.f) * gap;
        }
    }
    if (m_userAvatarBar) {
        m_userAvatarBar->setGap(gap);
        // Smaller avatars stay on the centre line of the strip beside them.
        m_userAvatarBar->setMarginTop(kAvatarTop + (kAvatarSize - size) * 0.5f);
        m_userAvatarBar->setSize(barWidth, size);
    }

    m_topHud->layout();
    if (!line)
        return;

    const bool barShown = m_userAvatarBar && count > 0.f;
    const float total = barWidth + clusterWidth +
                        (barShown && clusterShown ? kClusterGap : 0.f);
    float x = spanX + (spanWidth - total) * 0.5f;
    if (barShown) {
        nxui::Rect rect = m_userAvatarBar->rect();
        rect.x = x;
        m_userAvatarBar->setRect(rect);
        m_userAvatarBar->layout();
        x += barWidth + kClusterGap;
    }
    if (clusterShown) {
        nxui::Rect rect = m_topCenterCluster->rect();
        rect.x = x;
        m_topCenterCluster->setRect(rect);
        m_topCenterCluster->layout();
    }
}

void WiiUMenuApp::wireUserAvatarNavigation() {
    const bool carousel = isCarouselLayout();
    const bool xmb = isXmbLayout();
    const bool list = isListLayout();
    const bool dynamicLine = carousel;
    auto returnToGrid = [this]() {
        if (!m_grid || m_navigator.route() != switchu::navigation::Route::Home)
            return;
        if (m_grid->isXmb())
            m_grid->syncXmbFocusFromCurrent();
        nxui::Widget* target = m_grid->focusManager().current();
        if (!target) {
            if (isMetroLayout()) {
                auto icon = m_grid->metroSharedIconAt(0);
                if (icon) target = icon.get();
            } else {
                auto icons = m_grid->allIcons();
                if (!icons.empty()) target = icons.front().get();
            }
        }
        if (target)
            focusManager().setFocus(target);
    };
    for (std::size_t i = 0; i < m_userAvatarButtons.size(); ++i) {
        auto* current = m_userAvatarButtons[i].get();
        nxui::Widget* left = current;
        if (i > 0)
            left = m_userAvatarButtons[i - 1].get();
        else if (carousel && !m_sidebar.leftButtons().empty())
            left = m_sidebar.leftButtons().back().get();
        else if ((xmb || list) && !m_sidebar.leftButtons().empty())
            left = m_sidebar.leftButtons().front().get();
        nxui::Widget* right = current;
        if (i + 1 < m_userAvatarButtons.size())
            right = m_userAvatarButtons[i + 1].get();
        else if (m_bell)
            right = m_bell.get();
        else if (m_mediaCenterButton)
            right = m_mediaCenterButton.get();
        else if ((carousel || xmb || list) && !m_sidebar.rightButtons().empty())
            right = m_sidebar.rightButtons().front().get();
        current->setCustomNavigation(nxui::FocusDirection::LEFT, left);
        current->setCustomNavigation(nxui::FocusDirection::RIGHT, right);
        current->setCustomNavigation(nxui::FocusDirection::DOWN, nullptr);
        current->removeAction(static_cast<uint64_t>(nxui::Button::DDown));
        current->removeAction(static_cast<uint64_t>(nxui::Button::LStickD));
        current->removeAction(static_cast<uint64_t>(nxui::Button::RStickD));
        current->addDirectionAction(nxui::FocusDirection::DOWN, returnToGrid);
    }
    if (m_bell) {
        nxui::Widget* left = m_userAvatarButtons.empty() ? nullptr : m_userAvatarButtons.back().get();
        nxui::Widget* right = nullptr;
        if (m_mediaCenterButton)
            right = m_mediaCenterButton.get();
        else if ((carousel || xmb || list) && !m_sidebar.rightButtons().empty())
            right = m_sidebar.rightButtons().front().get();

        m_bell->setCustomNavigation(nxui::FocusDirection::LEFT, left);
        m_bell->setCustomNavigation(nxui::FocusDirection::RIGHT, right);
        m_bell->setCustomNavigation(nxui::FocusDirection::DOWN, nullptr);
        m_bell->removeAction(static_cast<uint64_t>(nxui::Button::DDown));
        m_bell->removeAction(static_cast<uint64_t>(nxui::Button::LStickD));
        m_bell->removeAction(static_cast<uint64_t>(nxui::Button::RStickD));
        m_bell->addDirectionAction(nxui::FocusDirection::DOWN, returnToGrid);
    }
    if (m_mediaCenterButton) {
        nxui::Widget* left = nullptr;
        if (m_bell)
            left = m_bell.get();
        else if (!m_userAvatarButtons.empty())
            left = m_userAvatarButtons.back().get();

        nxui::Widget* right = ((carousel || xmb || list) && !m_sidebar.rightButtons().empty())
            ? m_sidebar.rightButtons().front().get()
            : nullptr;
        if (isMetroLayout() && m_powerButton)
            right = m_powerButton.get();
        if (m_browserButton) {
            m_browserButton->setCustomNavigation(nxui::FocusDirection::LEFT, m_mediaCenterButton.get());
            m_browserButton->setCustomNavigation(nxui::FocusDirection::RIGHT, right);
            m_browserButton->setCustomNavigation(nxui::FocusDirection::DOWN, nullptr);
            m_browserButton->removeAction(static_cast<uint64_t>(nxui::Button::DDown));
            m_browserButton->removeAction(static_cast<uint64_t>(nxui::Button::LStickD));
            m_browserButton->removeAction(static_cast<uint64_t>(nxui::Button::RStickD));
            m_browserButton->addDirectionAction(nxui::FocusDirection::DOWN, returnToGrid);
            right = m_browserButton.get();
        }
        m_mediaCenterButton->setCustomNavigation(nxui::FocusDirection::LEFT, left);
        m_mediaCenterButton->setCustomNavigation(nxui::FocusDirection::RIGHT, right);
        m_mediaCenterButton->setCustomNavigation(nxui::FocusDirection::DOWN, nullptr);
        m_mediaCenterButton->removeAction(static_cast<uint64_t>(nxui::Button::DDown));
        m_mediaCenterButton->removeAction(static_cast<uint64_t>(nxui::Button::LStickD));
        m_mediaCenterButton->removeAction(static_cast<uint64_t>(nxui::Button::RStickD));
        m_mediaCenterButton->addDirectionAction(nxui::FocusDirection::DOWN, returnToGrid);
    }
    if (m_powerButton) {
        m_powerButton->setCustomNavigation(nxui::FocusDirection::LEFT,
            m_browserButton ? static_cast<nxui::Widget*>(m_browserButton.get())
                            : (m_mediaCenterButton ? static_cast<nxui::Widget*>(m_mediaCenterButton.get()) : nullptr));
        m_powerButton->setCustomNavigation(nxui::FocusDirection::RIGHT, nullptr);
        m_powerButton->setCustomNavigation(nxui::FocusDirection::DOWN, nullptr);
        m_powerButton->removeAction(static_cast<uint64_t>(nxui::Button::DDown));
        m_powerButton->removeAction(static_cast<uint64_t>(nxui::Button::LStickD));
        m_powerButton->removeAction(static_cast<uint64_t>(nxui::Button::RStickD));
        m_powerButton->addDirectionAction(nxui::FocusDirection::DOWN, returnToGrid);
    }
    if (dynamicLine && !m_userAvatarButtons.empty()) {
        if (m_grid)
            m_grid->setDynamicLineUpTarget(
                m_userAvatarButtons[m_userAvatarButtons.size() / 2].get());
        m_sidebar.setDynamicLineUpTarget(
            m_userAvatarButtons[m_userAvatarButtons.size() / 2].get());
        m_sidebar.setDynamicLineProfileTargets(m_userAvatarButtons.front().get(),
                                               m_userAvatarButtons.back().get());
    } else {
        m_sidebar.setDynamicLineProfileTargets(nullptr, nullptr);
    }
    if (m_appLayoutMode == AppLayoutMode::Xmb) {
        updateGridXmbContext();
    } else if (m_appLayoutMode == AppLayoutMode::List) {
        updateGridListContext();
    } else if (m_appLayoutMode == AppLayoutMode::Metro) {
        updateGridMetroContext();
    } else if (m_appLayoutMode == AppLayoutMode::Cards) {
        updateGridCardsContext();
    }
}

void WiiUMenuApp::loadNextUserAvatar() {
    if (!m_userAvatarBar || m_pendingProfileIndex >= m_pendingProfileUids.size())
        return;

    const AccountUid uid = m_pendingProfileUids[m_pendingProfileIndex++];
    AccountProfile profile{};
    Result rc = accountGetProfile(&profile, uid);
    if (R_FAILED(rc))
        return;

    auto avatar = std::make_shared<UserAvatarButton>();
    avatar->setSize(56.f, 56.f);
    avatar->setMinWidth(56.f);
    avatar->setMinHeight(56.f);
    avatar->setShrink(0.f);
    avatar->setCornerRadius(28.f);
    avatar->setChromeEnabled(true);
    avatar->setTheme(&m_theme);
    avatar->setUid(uid);
    avatar->setFocusable(true);

    AccountProfileBase base{};
    AccountUserData userData{};
    if (R_SUCCEEDED(accountProfileGet(&profile, &userData, &base)))
        avatar->setNickname(base.nickname);

    u32 imgSize = 0;
    if (R_SUCCEEDED(accountProfileGetImageSize(&profile, &imgSize)) && imgSize > 0) {
        std::vector<uint8_t> imgBuf(imgSize);
        u32 realSize = 0;
        if (R_SUCCEEDED(accountProfileLoadImage(&profile, imgBuf.data(), imgSize, &realSize))
                && realSize > 0) {
            avatar->loadAvatar(app().gpu(), app().renderer(), imgBuf.data(), realSize);
        }
    }

    avatar->setOnActivate([this]() {
        m_audio.playSfx(Sfx::Activate);
        openProfileCarousel();
    });

    accountProfileClose(&profile);
    m_allUserAvatars.push_back(avatar);
    refreshShownUserAvatar();

    if (m_pendingProfileIndex >= m_pendingProfileUids.size())
        appendAddUserButton();
}

WiiUMenuApp::GridLayoutMetrics WiiUMenuApp::computeGridLayoutMetrics() const {
    const int cols = std::clamp(m_config.gridColumns, 3, 8);
    const int rows = std::clamp(m_config.gridRows, 2, 5);
    return computeGridLayoutMetrics(cols, rows);
}

WiiUMenuApp::GridLayoutMetrics WiiUMenuApp::computeGridLayoutMetrics(int cols,
                                                                      int rows,
                                                                      bool applyIconScale) const {
    cols = std::clamp(cols, 3, 8);
    rows = std::clamp(rows, 2, 5);

    const float baseGridW = cols * kGridBaseCellW + (cols - 1) * kGridBasePadX;
    const float baseGridH = rows * kGridBaseCellH + (rows - 1) * kGridBasePadY;

    const float safeW = std::max(1.f, kGridRectW - (kGridSafeSideMargin * 2.f));
    const float safeH = std::max(1.f, kGridRectH - (kGridSafeTopBottomMargin * 2.f));

    const float scaleW = safeW / baseGridW;
    const float scaleH = safeH / baseGridH;
    const float fit = std::min(1.f, std::min(scaleW, scaleH));

    GridLayoutMetrics m;
    m.padX = std::max(8.f, kGridBasePadX * fit);
    m.padY = std::max(8.f, kGridBasePadY * fit);
    float cell = kGridBaseCellW * fit;

    // Player icon size. Smaller simply shrinks the cells. Larger can never
    // come from the default fit alone: at the default 5x3 the grid already
    // fills the safe area, which is why 130 % used to change nothing. It
    // takes the gutters down to their minimum and the space up to the page
    // arrows (centre 152 px from the edge, 54 px wide) and the top bar /
    // title pill instead, so the cap is what the columns and rows allow.
    const float user = applyIconScale ? std::clamp(m_config.iconScalePercent, 80, 130) / 100.f : 1.f;
    if (user < 1.f) {
        cell *= user;
    } else if (user > 1.f) {
        constexpr float kGrownSideMargin = 186.f;
        constexpr float kGrownTopBottomMargin = 8.f;
        constexpr float kGrownPad = 8.f;
        const float roomW = kGridRectW - kGrownSideMargin * 2.f;
        const float roomH = kGridRectH - kGrownTopBottomMargin * 2.f;
        const float maxCell = std::min((roomW - (cols - 1) * kGrownPad) / cols,
                                       (roomH - (rows - 1) * kGrownPad) / rows);
        const float want = cell * user;
        if (want > cell && maxCell > cell) {
            const float grown = std::min(want, maxCell);
            // Gutters shrink in step with the growth actually taken.
            const float t = (grown - cell) / std::max(1.f, want - cell);
            m.padX = std::max(kGrownPad, m.padX + (kGrownPad - m.padX) * t);
            m.padY = std::max(kGrownPad, m.padY + (kGrownPad - m.padY) * t);
            cell = grown;
        }
    }
    // A dense grid is already near the old 88 px floor; a smaller icon size
    // gets a lower one so it still has an effect there.
    const float floorPx = user < 1.f ? 64.f : 88.f;
    m.cellW = std::max(floorPx, cell);
    m.cellH = std::max(floorPx, cell * (kGridBaseCellH / kGridBaseCellW));
    return m;
}

std::pair<int, int> WiiUMenuApp::folderGridDimensions(std::uint32_t folderId) const {
    const auto* folder = m_folderStore.find(folderId);
    const int size = folder ? std::clamp(folder->sizeIndex, 0, 2) : 1;
    switch (size) {
        case 0: return {4, 2};
        case 2: return {6, 4};
        default: return {5, 3};
    }
}

void WiiUMenuApp::reflowHomeGrid() {
    if (!m_grid)
        return;

    // Folder-aware models include synthetic entries which must never be sent
    // to the icon loader as application title IDs. Rebuild them through the
    // same composition path used at startup when grid dimensions change.
    if (!m_allApps.empty() && m_openFolderId == 0) {
        std::uint64_t focused = 0;
        if (auto* current = m_grid->focusManager().current();
            current && current->tag() == "glossy_icon")
            focused = static_cast<GlossyIcon*>(current)->titleId();
        applyDisplayModel(buildRootFolderModel(), focused, false);
        if (m_layoutDirty) saveMenuLayout();
        return;
    }

    const int oldFocusedIndex = m_grid->focusedGlobalIndex();
    const int oldPage = m_grid->currentPage();
    uint64_t focusedTitleId = 0;
    if (oldFocusedIndex >= 0 && oldFocusedIndex < m_model.count())
        focusedTitleId = m_model.at(oldFocusedIndex).titleId;

    std::unordered_map<uint64_t, AppEntry> byId;
    std::vector<uint64_t> appOrder;
    byId.reserve((size_t)std::max(0, m_model.count()));
    appOrder.reserve((size_t)std::max(0, m_model.count()));
    for (const auto& entry : m_model.entries()) {
        if (entry.titleId == 0 || byId.count(entry.titleId))
            continue;
        appOrder.push_back(entry.titleId);
        byId.emplace(entry.titleId, entry);
    }

    std::vector<uint64_t> slots = m_layoutSlots;
    if (slots.empty())
        slots = appOrder;

    std::unordered_set<uint64_t> placed;
    placed.reserve(byId.size());
    for (auto& slotTid : slots) {
        if (slotTid == 0)
            continue;
        if (!byId.count(slotTid) || placed.count(slotTid)) {
            slotTid = 0;
            continue;
        }
        placed.insert(slotTid);
    }

    std::vector<bool> covered = layoutSpanCoverage(slots);
    for (uint64_t tid : appOrder) {
        if (placed.count(tid))
            continue;
        claimFreeLayoutSlot(slots, covered, tid);
        placed.insert(tid);
    }

    const int cols = std::clamp(m_config.gridColumns, 3, 8);
    const int rows = std::clamp(m_config.gridRows, 2, 5);
    const int perPage = std::max(1, cols * rows);
    const int minimum = perPage * (m_config.dynamicPages ? 1 : kMinHomePages);
    int minSlots = std::max(minimum, (int)slots.size());
    if (m_config.dynamicPages) {
        int lastOccupied = -1;
        for (int i = static_cast<int>(slots.size()) - 1; i >= 0; --i) {
            if (slots[static_cast<size_t>(i)] != 0) {
                lastOccupied = i;
                break;
            }
        }
        const int occupiedPages = lastOccupied >= 0 ? (lastOccupied / perPage + 1) : 1;
        minSlots = std::max(perPage, occupiedPages * perPage);
        if ((int)slots.size() > minSlots)
            slots.resize(minSlots);
    }
    int roundedSlots = ((minSlots + perPage - 1) / perPage) * perPage;
    if ((int)slots.size() < roundedSlots)
        slots.resize(roundedSlots, 0);

    // Never from inside a folder. This path rebuilds the saved arrangement out
    // of m_model, which holds the folder's contents while one is open, so it
    // would drop every home entry that is not in the folder -- the second half
    // of the same defect the sort shortcut guard above prevents. Belt and
    // braces: the shortcut is the only caller that could arrive here that way,
    // and the saved layout is not something to lose to a third route.
    if (m_openFolderId == 0 && slots != m_layoutSlots) {
        m_layoutSlots = slots;
        m_layoutDirty = true;
    }

    GridModel rebuiltModel;
    for (uint64_t tid : slots) {
        if (tid == 0) {
            rebuiltModel.addEntry(AppEntry{});
            continue;
        }

        auto it = byId.find(tid);
        if (it != byId.end())
            rebuiltModel.addEntry(it->second);
        else
            rebuiltModel.addEntry(AppEntry{});
    }

    std::vector<std::shared_ptr<GlossyIcon>> icons;
    icons.reserve((size_t)std::max(0, rebuiltModel.count()));
    const auto& oldIcons = m_grid->allIcons();
    for (int i = 0; i < rebuiltModel.count(); ++i) {
        if (i < (int)oldIcons.size() && oldIcons[i] &&
            i < m_model.count() &&
            m_model.at(i).titleId == rebuiltModel.at(i).titleId) {
            icons.push_back(oldIcons[i]);
            if (rebuiltModel.at(i).isFolder()) {
                const auto& entry = rebuiltModel.at(i);
                oldIcons[i]->setFolderPreviewCount(entry.folderPreviewCount);
                oldIcons[i]->setFolderColorIndex(entry.folderColorIndex);
                oldIcons[i]->setFolderCoverTitleId(entry.folderCoverTitleId);
                oldIcons[i]->setFolderStyleIndex(m_config.folderStyle);
                oldIcons[i]->setFolderShowCover(m_config.folderShowCover);
                oldIcons[i]->setFolderCoverTexture(
                    switchu::folders::folderShouldShowCover(
                        m_config.folderStyle, m_config.folderShowCover)
                        ? folderCoverTexture(entry.folderCoverTitleId) : nullptr);
            }
        } else {
            auto icon = makeIcon(rebuiltModel.at(i));
            icon->setBaseColor(m_theme.iconDefault);
            icons.push_back(std::move(icon));
        }
    }

    m_model = std::move(rebuiltModel);
    m_iconStreamer.setIconDataLoader(AppListLoader::loadIconData);
    std::vector<uint64_t> reflowedTitleIds;
    reflowedTitleIds.reserve((size_t)std::max(0, m_model.count()));
    for (int i = 0; i < m_model.count(); ++i)
        reflowedTitleIds.push_back(m_model.at(i).titleId);
    m_iconStreamer.reconcileTitleIds(reflowedTitleIds);

    GridLayoutMetrics gridMetrics = computeGridLayoutMetrics();
    m_grid->setup(std::move(icons), cols, rows,
                  gridMetrics.cellW, gridMetrics.cellH,
                  gridMetrics.padX, gridMetrics.padY);

    int targetIndex = -1;
    if (focusedTitleId != 0)
        targetIndex = findTitleIndex(focusedTitleId);
    if (targetIndex < 0 && oldFocusedIndex >= 0 && m_model.count() > 0)
        targetIndex = std::clamp(oldFocusedIndex, 0, m_model.count() - 1);

    if (targetIndex >= 0)
        m_grid->focusGlobalIndex(targetIndex);
    else
        m_grid->setPage(oldPage);

    for (auto* icon : m_grid->pageIcons()) {
        if (icon)
            icon->forceVisible();
    }

    pumpIconStreamer();

    const bool overlayActive =
        (m_dialog && m_dialog->isActive()) ||
        (m_themeShop && m_themeShop->isActive()) ||
        (m_settings && m_settings->isActive()) ||
        (m_userSelect && m_userSelect->isActive());
    if (!overlayActive) {
        if (auto* cur = m_grid->focusManager().current())
            focusManager().setFocus(cur);
        updateCursor();
    }

    DebugLog::log("[grid] reflowed layout cols=%d rows=%d apps=%d page=%d",
                  cols, rows, m_model.count(), m_grid->currentPage());
}

void WiiUMenuApp::loadMenuLayout() {
    m_layoutSlots.clear();
    m_gameSizes.clear();

    std::ifstream f(kLayoutPath);
    if (!f.is_open())
        return;

    nlohmann::json j;
    try {
        f >> j;
    } catch (...) {
        return;
    }

    if (const auto sizes = j.find("gameSizes");
        sizes != j.end() && sizes->is_array()) {
        for (const auto& item : *sizes) {
            if (!item.is_object()) continue;
            std::uint64_t titleId = 0;
            const std::string encoded = item.value("titleId", std::string());
            if (!hexToTitleId(encoded, titleId) || titleId == 0) continue;
            const int columns = item.value("columns", 1);
            const int rows = item.value("rows", 1);
            if ((columns == 1 && rows == 1) ||
                (columns == 2 && (rows == 1 || rows == 2)))
                m_gameSizes[titleId] = {columns, rows};
        }
    }

    auto it = j.find("slots");
    if (it == j.end() || !it->is_array())
        return;

    for (const auto& v : *it) {
        uint64_t tid = 0;
        if (v.is_string()) {
            std::string s = v.get<std::string>();
            if (!hexToTitleId(s, tid))
                tid = 0;
        } else if (v.is_number_unsigned()) {
            tid = v.get<uint64_t>();
        } else if (v.is_number_integer()) {
            auto raw = v.get<int64_t>();
            tid = raw > 0 ? (uint64_t)raw : 0;
        }
        m_layoutSlots.push_back(tid);
    }
}

void WiiUMenuApp::saveMenuLayout() {
    std::error_code ec;
    std::filesystem::create_directory("sdmc:/config", ec);
    ec.clear();
    std::filesystem::create_directory("sdmc:/config/OmniLaunch", ec);

    nlohmann::json j;
    j["version"] = 1;
    j["slots"] = nlohmann::json::array();
    for (uint64_t tid : m_layoutSlots) {
        if (tid == 0)
            j["slots"].push_back("0");
        else
            j["slots"].push_back(titleIdToHex(tid));
    }
    j["gameSizes"] = nlohmann::json::array();
    for (const auto& [titleId, size] : m_gameSizes) {
        if (size == switchu::widgets::WidgetSize{1, 1}) continue;
        j["gameSizes"].push_back({
            {"titleId", titleIdToHex(titleId)},
            {"columns", size.columns},
            {"rows", size.rows},
        });
    }

    std::ofstream f(kLayoutPath, std::ios::trunc);
    if (!f.is_open())
        return;
    f << j.dump(2);
    m_layoutDirty = false;
}

switchu::widgets::WidgetSize WiiUMenuApp::gameGridSize(
    std::uint64_t titleId, AppLayoutMode mode) const {
    // Neither carousel view honours multi-cell sizes: both are one row of
    // equal items.
    if (mode != AppLayoutMode::Grid)
        return {1, 1};
    const auto found = m_gameSizes.find(titleId);
    if (found == m_gameSizes.end()) return {1, 1};
    const auto size = found->second;
    if ((size.columns == 2 && (size.rows == 1 || size.rows == 2)) ||
        (size.columns == 1 && size.rows == 1))
        return size;
    return {1, 1};
}

void WiiUMenuApp::applyMenuLayoutToPending(std::vector<PendingApp>& apps) {
    composeRootPending(apps);
}

void WiiUMenuApp::composeRootPending(std::vector<PendingApp>& apps) {
    // The one place a chosen name is applied. Everything downstream -- the grid
    // label, the title pill, the A-Z order, folders, the dossier, the widgets --
    // reads these entries, so applying it once here keeps the name from
    // disagreeing with itself in one of them.
    for (auto& pending : apps) {
        if (pending.titleId == 0 || !m_config.hasCustomTitle(pending.titleId))
            continue;
        const std::string chosen = m_config.customTitle(pending.titleId, pending.title);
        // The artwork lookup searches englishTitle, and a title with no usable
        // name of its own carries the hex id there too -- which never matches
        // anything. A name the owner typed is a better search term than that.
        if (pending.englishTitle.empty() || pending.englishTitle == pending.title)
            pending.englishTitle = chosen;
        pending.title = chosen;
    }

    const int cols = std::clamp(m_config.gridColumns, 3, 8);
    const int rows = std::clamp(m_config.gridRows, 2, 5);
    const int perPage = std::max(1, cols * rows);

    m_allApps.clear();
    m_allApps.reserve(apps.size());
    for (const auto& pending : apps) {
        if (pending.titleId == 0)
            continue;
        AppEntry entry;
        entry.id = pending.id;
        entry.title = pending.title;
        entry.englishTitle = pending.englishTitle;
        entry.titleId = pending.titleId;
        entry.viewFlags = pending.viewFlags;
        entry.userRequired = pending.userRequired;
        entry.startupUserKnown = pending.startupUserKnown;
        entry.startupUserAccount = pending.startupUserAccount;
        entry.startupUserAccountOption = pending.startupUserAccountOption;
        entry.kind = GridEntryKind::Application;
        const auto gameSize = gameGridSize(entry.titleId, m_appLayoutMode);
        entry.widgetColumns = gameSize.columns;
        entry.widgetRows = gameSize.rows;
        m_allApps.push_back(std::move(entry));
    }
    normalizeWidgetPlacements();

    std::unordered_map<uint64_t, PendingApp> byId;
    byId.reserve(apps.size() + m_folderStore.all().size() + m_widgetStore.all().size());
    std::vector<uint64_t> itemOrder;
    itemOrder.reserve(apps.size() + m_folderStore.all().size() + m_widgetStore.all().size());
    for (auto& app : apps) {
        if (app.titleId != 0 && m_folderStore.folderForTitle(app.titleId) == 0) {
            const auto gameSize = gameGridSize(app.titleId, m_appLayoutMode);
            app.widgetColumns = gameSize.columns;
            app.widgetRows = gameSize.rows;
            itemOrder.push_back(app.titleId);
            byId.emplace(app.titleId, std::move(app));
        }
    }
    for (const auto& folder : m_folderStore.all()) {
        PendingApp item;
        item.id = "folder:" + std::to_string(folder.id);
        item.title = folder.name;
        item.titleId = folderTitleId(folder.id);
        item.kind = GridEntryKind::Folder;
        item.folderId = folder.id;
        item.folderPreviewCount = static_cast<int>(folder.titleCount());
        item.folderColorIndex = folder.colorIndex;
        item.folderCoverTitleId = switchu::folders::firstCoverTitleId(folder);
        itemOrder.push_back(item.titleId);
        byId.emplace(item.titleId, std::move(item));
    }
    for (const auto& widget : m_widgetStore.all()) {
        if (switchu::widgets::supportedSizes(widget.type, AppLayoutMode::Grid).empty())
            continue;
        PendingApp item;
        item.id = "widget:" + std::to_string(widget.id);
        item.title = widgetTypeLabel(widget.type);
        item.titleId = switchu::widgets::widgetTitleId(widget.id);
        item.kind = GridEntryKind::Widget;
        item.widgetId = widget.id;
        item.widgetType = widget.type;
        const auto effectiveSize = switchu::widgets::validatedSize(
            widget.type, widget.size, AppLayoutMode::Grid);
        item.widgetColumns = effectiveSize.columns;
        item.widgetRows = effectiveSize.rows;
        item.widgetAssetRef = widget.assetRef;
        itemOrder.push_back(item.titleId);
        byId.emplace(item.titleId, std::move(item));
    }

    std::vector<uint64_t> slots = m_layoutSlots;
    if (slots.empty()) {
        slots = itemOrder;
    }

    std::unordered_set<uint64_t> placed;
    placed.reserve(byId.size());
    std::unordered_set<std::uint64_t> hiddenWidgetIds;
    for (auto& slotTid : slots) {
        if (slotTid == 0)
            continue;
        auto it = byId.find(slotTid);
        if (it == byId.end() || placed.count(slotTid)) {
            slotTid = 0;
            continue;
        }
        placed.insert(slotTid);
    }

    std::vector<bool> covered = layoutSpanCoverage(slots);
    for (uint64_t itemId : itemOrder) {
        if (itemId == 0 || placed.count(itemId))
            continue;
        claimFreeLayoutSlot(slots, covered, itemId);
        placed.insert(itemId);
    }

    const int minimum = perPage * (m_config.dynamicPages ? 1 : kMinHomePages);
    int minSlots = std::max(minimum, (int)slots.size());
    if (m_config.dynamicPages) {
        int lastOccupied = -1;
        for (int i = static_cast<int>(slots.size()) - 1; i >= 0; --i) {
            if (slots[static_cast<size_t>(i)] != 0) {
                lastOccupied = i;
                break;
            }
        }
        const int occupiedPages = lastOccupied >= 0 ? (lastOccupied / perPage + 1) : 1;
        minSlots = std::max(perPage, occupiedPages * perPage);
        if ((int)slots.size() > minSlots)
            slots.resize(minSlots);
    }
    int roundedSlots = ((minSlots + perPage - 1) / perPage) * perPage;
    if ((int)slots.size() < roundedSlots)
        slots.resize(roundedSlots, 0);

    std::vector<int> coveredBy(slots.size(), -1);
    if (m_appLayoutMode == AppLayoutMode::Grid) {
        for (int index = 0; index < static_cast<int>(slots.size()); ++index) {
            auto found = byId.find(slots[static_cast<std::size_t>(index)]);
            if (found == byId.end() ||
                (found->second.kind != GridEntryKind::Widget &&
                 found->second.kind != GridEntryKind::Application))
                continue;
            auto& item = found->second;
            int spanColumns = std::max(1, item.widgetColumns);
            int spanRows = std::max(1, item.widgetRows);
            if (spanColumns == 1 && spanRows == 1)
                continue;
            const int pageOffset = index % perPage;
            const int column = pageOffset % cols;
            const int row = pageOffset / cols;
            bool fits = column + spanColumns <= cols && row + spanRows <= rows;
            for (int dy = 0; fits && dy < spanRows; ++dy) {
                for (int dx = 0; dx < spanColumns; ++dx) {
                    const int cell = index + dy * cols + dx;
                    if (cell >= static_cast<int>(slots.size()) ||
                        (cell != index && slots[static_cast<std::size_t>(cell)] != 0) ||
                        coveredBy[static_cast<std::size_t>(cell)] >= 0) {
                        fits = false;
                        break;
                    }
                }
            }
            if (!fits) {
                // Placement normalization normally relocates a large item.
                // Keep a safe 1x1 fallback for malformed legacy layouts.
                item.widgetColumns = 1;
                item.widgetRows = 1;
                coveredBy[static_cast<std::size_t>(index)] = index;
                continue;
            }
            for (int dy = 0; dy < spanRows; ++dy)
                for (int dx = 0; dx < spanColumns; ++dx)
                    coveredBy[static_cast<std::size_t>(index + dy * cols + dx)] = index;
        }
    }

    std::vector<PendingApp> ordered;
    ordered.reserve(slots.size());
    for (int index = 0; index < static_cast<int>(slots.size()); ++index) {
        if (coveredBy[static_cast<std::size_t>(index)] >= 0 &&
            coveredBy[static_cast<std::size_t>(index)] != index) {
            PendingApp continuation;
            continuation.kind = GridEntryKind::WidgetContinuation;
            ordered.push_back(std::move(continuation));
            continue;
        }
        const std::uint64_t tid = slots[static_cast<std::size_t>(index)];
        if (hiddenWidgetIds.count(tid))
            continue;
        if (tid == 0) {
            PendingApp empty;
            empty.kind = GridEntryKind::Empty;
            ordered.push_back(std::move(empty));
            continue;
        }
        auto it = byId.find(tid);
        if (it != byId.end()) {
            ordered.push_back(std::move(it->second));
        } else {
            PendingApp empty;
            empty.kind = GridEntryKind::Empty;
            ordered.push_back(std::move(empty));
        }
    }

    if (slots != m_layoutSlots) {
        m_layoutSlots = std::move(slots);
        m_layoutDirty = true;
    }

    apps = std::move(ordered);
}

GridModel WiiUMenuApp::buildRootFolderModel() {
    normalizeWidgetPlacements();
    // Folders store title ids, not entries, so a member that has gone -- deleted
    // here, or installed on another card -- stays a member forever. The tile
    // then draws a preview cell with no icon behind it, which is the flat
    // coloured square. Pruning against the live catalogue heals the folders
    // already carrying one, which removing it at delete time cannot do.
    {
        bool prunedAny = false;
        for (const auto& folder : m_folderStore.all()) {
            std::vector<std::uint64_t> gone;
            for (std::uint64_t titleId : folder.titleIds) {
                if (titleId == 0) continue;
                const bool known = std::any_of(
                    m_allApps.begin(), m_allApps.end(),
                    [titleId](const AppEntry& app) { return app.titleId == titleId; });
                if (!known) gone.push_back(titleId);
            }
            for (std::uint64_t titleId : gone) {
                DebugLog::log("[folders] pruning missing title %016llX from folder %u",
                              static_cast<unsigned long long>(titleId), folder.id);
                m_folderStore.removeTitle(folder.id, titleId);
                prunedAny = true;
            }
        }
        if (prunedAny)
            m_folderStore.save();
    }
    GridModel model;
    std::unordered_map<std::uint64_t, AppEntry> entries;
    for (const auto& app : m_allApps) {
        if (m_folderStore.folderForTitle(app.titleId) == 0) {
            AppEntry effective = app;
            effective.isFavorite = m_config.isFavorite(app.titleId);
            const auto size = gameGridSize(app.titleId, m_appLayoutMode);
            effective.widgetColumns = size.columns;
            effective.widgetRows = size.rows;
            entries.emplace(effective.titleId, std::move(effective));
        }
    }
    for (const auto& folder : m_folderStore.all()) {
        AppEntry entry;
        entry.id = "folder:" + std::to_string(folder.id);
        entry.title = folder.name;
        entry.titleId = folderTitleId(folder.id);
        entry.kind = GridEntryKind::Folder;
        entry.folderId = folder.id;
        entry.folderPreviewCount = static_cast<int>(folder.titleCount());
        entry.folderColorIndex = folder.colorIndex;
        entry.folderCoverTitleId = switchu::folders::firstCoverTitleId(folder);
        entries.emplace(entry.titleId, std::move(entry));
    }
    for (const auto& widget : m_widgetStore.all()) {
        if (switchu::widgets::supportedSizes(widget.type, AppLayoutMode::Grid).empty())
            continue;
        AppEntry entry;
        entry.id = "widget:" + std::to_string(widget.id);
        entry.title = widgetTypeLabel(widget.type);
        entry.titleId = switchu::widgets::widgetTitleId(widget.id);
        entry.kind = GridEntryKind::Widget;
        entry.widgetId = widget.id;
        entry.widgetType = widget.type;
        // In Grid mode, widgets use their full persisted size from widgetStore.
        // In other modes, widgets are validated against that mode's constraints.
        const auto size = switchu::widgets::validatedSize(
            widget.type, widget.size, AppLayoutMode::Grid);
        entry.widgetColumns = size.columns;
        entry.widgetRows = size.rows;
        entry.widgetAssetRef = widget.assetRef;
        entries.emplace(entry.titleId, std::move(entry));
    }

    const int perPage = std::max(1, std::clamp(m_config.gridColumns, 3, 8) *
                                     std::clamp(m_config.gridRows, 2, 5));
    if (m_layoutSlots.empty()) {
        for (const auto& app : m_allApps)
            if (entries.count(app.titleId)) m_layoutSlots.push_back(app.titleId);
        for (const auto& folder : m_folderStore.all())
            m_layoutSlots.push_back(folderTitleId(folder.id));
        for (const auto& widget : m_widgetStore.all())
            m_layoutSlots.push_back(switchu::widgets::widgetTitleId(widget.id));
    }
    for (auto& slot : m_layoutSlots) {
        if (slot != 0 && entries.find(slot) == entries.end()) {
            if (switchu::widgets::isWidgetTitleId(slot) &&
                m_widgetStore.find(switchu::widgets::widgetIdFromTitleId(slot)) != nullptr) {
                continue;
            }
            slot = 0;
            m_layoutDirty = true;
        }
    }
    std::vector<bool> covered = layoutSpanCoverage(m_layoutSlots);
    for (const auto& pair : entries) {
        if (std::find(m_layoutSlots.begin(), m_layoutSlots.end(), pair.first) ==
            m_layoutSlots.end()) {
            claimFreeLayoutSlot(m_layoutSlots, covered, pair.first);
            m_layoutDirty = true;
        }
    }
    const int minimum = perPage * (m_config.dynamicPages ? 1 : kMinHomePages);
    const int rounded = ((std::max(minimum, static_cast<int>(m_layoutSlots.size())) + perPage - 1) / perPage) * perPage;
    if (static_cast<int>(m_layoutSlots.size()) < rounded) {
        m_layoutSlots.resize(rounded, 0);
        m_layoutDirty = true;
    }

    // R cycles the home view. The 1.2 builder read m_layoutSlots directly, so
    // the hint label changed to A-Z or Recent while every icon stayed where it
    // was. The automatic views are temporary projections: m_layoutSlots keeps
    // the hand-made arrangement on disk untouched, so returning to My order
    // restores exactly what the owner built instead of an approximation.
    //
    // Folders and widgets keep their slots. Sorting them alongside applications
    // moved a 2x1 tile to a position whose second cell was already taken, and
    // the fit check below then degraded it to 1x1: the home grid came back from
    // an A-Z or Recent switch with every wide widget shrunk and rearranged.
    std::vector<std::uint64_t> projected;
    if (m_config.sortMode != 0) {
        const int columns = std::clamp(m_config.gridColumns, 3, 8);
        projected.assign(m_layoutSlots.size(), 0);
        std::vector<bool> reserved(m_layoutSlots.size(), false);

        for (std::size_t index = 0; index < m_layoutSlots.size(); ++index) {
            const std::uint64_t stored = m_layoutSlots[index];
            if (stored == 0)
                continue;
            const auto found = entries.find(stored);
            if (found == entries.end() || found->second.isApplication())
                continue;
            projected[index] = stored;
            // Reserve every cell the tile spans, so a sorted application cannot
            // be dropped into the second half of a 2x1 folder or widget.
            const int spanColumns = std::max(1, found->second.widgetColumns);
            const int spanRows = std::max(1, found->second.widgetRows);
            for (int dy = 0; dy < spanRows; ++dy) {
                for (int dx = 0; dx < spanColumns; ++dx) {
                    const std::size_t cell =
                        index + static_cast<std::size_t>(dy * columns + dx);
                    if (cell < reserved.size())
                        reserved[cell] = true;
                }
            }
        }

        // Rank by the personal arrangement first so the sort below, being
        // stable, keeps it wherever the sort key ties.
        std::unordered_map<std::uint64_t, int> personalRank;
        personalRank.reserve(entries.size());
        int rank = 0;
        for (std::uint64_t stored : m_layoutSlots)
            if (stored != 0 && personalRank.find(stored) == personalRank.end())
                personalRank.emplace(stored, rank++);

        std::vector<std::uint64_t> apps;
        apps.reserve(entries.size());
        for (const auto& pair : entries)
            if (pair.second.isApplication())
                apps.push_back(pair.first);
        std::sort(apps.begin(), apps.end(),
                  [&](std::uint64_t a, std::uint64_t b) {
            const auto rankA = personalRank.find(a);
            const auto rankB = personalRank.find(b);
            const int valueA = rankA == personalRank.end()
                ? std::numeric_limits<int>::max() : rankA->second;
            const int valueB = rankB == personalRank.end()
                ? std::numeric_limits<int>::max() : rankB->second;
            if (valueA != valueB) return valueA < valueB;
            return a < b;
        });

        const int mode = m_config.sortMode;
        std::stable_sort(apps.begin(), apps.end(),
                         [&](std::uint64_t a, std::uint64_t b) {
            if (mode == 4) {
                const auto playedA = m_config.playtimeOf(a);
                const auto playedB = m_config.playtimeOf(b);
                // Never-played entries sort last rather than first as a zero
                // duration would; ties retain the owner's personal order.
                if (playedA != playedB) return playedA > playedB;
                return false;
            }
            if (mode == 3) {
                const bool favA = m_config.isFavorite(a);
                const bool favB = m_config.isFavorite(b);
                if (favA != favB) return favA > favB;
                return false;
            }
            if (mode == 2) {
                const auto recentA = m_config.lastOpenedAt(a);
                const auto recentB = m_config.lastOpenedAt(b);
                // Never-opened entries sort last rather than first as a zero
                // timestamp would.
                if (recentA != recentB) return recentA > recentB;
                return false;
            }
            // Compared the way a person reads them, so "apple" and "Apple" land
            // together instead of in two separate blocks of the alphabet.
            const std::string& labelA = entries.at(a).title;
            const std::string& labelB = entries.at(b).title;
            const std::size_t shared = std::min(labelA.size(), labelB.size());
            for (std::size_t i = 0; i < shared; ++i) {
                const unsigned char charA = static_cast<unsigned char>(
                    std::tolower(static_cast<unsigned char>(labelA[i])));
                const unsigned char charB = static_cast<unsigned char>(
                    std::tolower(static_cast<unsigned char>(labelB[i])));
                if (charA != charB) return charA < charB;
            }
            return labelA.size() < labelB.size();
        });

        // First fit: each application takes the first spot where its whole tile
        // fits inside one page (PoloNX #151). Filling cells in sequence dropped a
        // larger tile where its other cells were taken or ran off the page, and
        // the fit check below then shrank it to 1x1. Pages are appended when the
        // saved layout is shorter than the catalogue, rather than apps vanishing.
        const int gridRows = std::clamp(m_config.gridRows, 2, 5);
        auto fitsAt = [&](std::size_t index, int spanColumns, int spanRows) {
            const int local = static_cast<int>(index % static_cast<std::size_t>(perPage));
            if (local % columns + spanColumns > columns ||
                local / columns + spanRows > gridRows)
                return false;
            for (int dy = 0; dy < spanRows; ++dy)
                for (int dx = 0; dx < spanColumns; ++dx) {
                    const std::size_t cell =
                        index + static_cast<std::size_t>(dy * columns + dx);
                    if (cell >= reserved.size() || reserved[cell]) return false;
                }
            return true;
        };
        for (const std::uint64_t id : apps) {
            const auto& entry = entries.at(id);
            const int spanColumns = std::clamp(entry.widgetColumns, 1, columns);
            const int spanRows = std::clamp(entry.widgetRows, 1, gridRows);
            for (std::size_t index = 0;; ++index) {
                if (index >= projected.size()) {
                    projected.resize(projected.size() + static_cast<std::size_t>(perPage), 0);
                    reserved.resize(projected.size(), false);
                }
                if (!fitsAt(index, spanColumns, spanRows)) continue;
                projected[index] = id;
                for (int dy = 0; dy < spanRows; ++dy)
                    for (int dx = 0; dx < spanColumns; ++dx)
                        reserved[index + static_cast<std::size_t>(dy * columns + dx)] = true;
                break;
            }
        }
        DebugLog::log("[grid] sort=%d projected=%zu apps=%zu", mode,
                      projected.size(), apps.size());
    }
    m_lastProjectedSlots = projected;
    const std::vector<std::uint64_t>& slots =
        m_config.sortMode == 0 ? m_layoutSlots : projected;

    const int columns = std::clamp(m_config.gridColumns, 3, 8);
    const int rows = std::clamp(m_config.gridRows, 2, 5);
    std::vector<int> coveredBy(slots.size(), -1);
    if (m_appLayoutMode == AppLayoutMode::Grid) {
        for (int index = 0; index < static_cast<int>(slots.size()); ++index) {
            auto found = entries.find(slots[static_cast<std::size_t>(index)]);
            if (found == entries.end() ||
                (!found->second.isWidget() && !found->second.isApplication()))
                continue;
            auto& entry = found->second;
            const int spanColumns = std::max(1, entry.widgetColumns);
            const int spanRows = std::max(1, entry.widgetRows);
            if (spanColumns == 1 && spanRows == 1) continue;
            const int local = index % perPage;
            const int column = local % columns;
            const int row = local / columns;
            bool fits = column + spanColumns <= columns && row + spanRows <= rows;
            for (int dy = 0; fits && dy < spanRows; ++dy) {
                for (int dx = 0; dx < spanColumns; ++dx) {
                    const int cell = index + dy * columns + dx;
                    if (cell >= static_cast<int>(slots.size()) ||
                        (cell != index && slots[static_cast<std::size_t>(cell)] != 0) ||
                        coveredBy[static_cast<std::size_t>(cell)] >= 0) {
                        fits = false;
                        break;
                    }
                }
            }
            if (!fits) {
                entry.widgetColumns = 1;
                entry.widgetRows = 1;
                coveredBy[static_cast<std::size_t>(index)] = index;
                continue;
            }
            for (int dy = 0; dy < spanRows; ++dy)
                for (int dx = 0; dx < spanColumns; ++dx)
                    coveredBy[static_cast<std::size_t>(index + dy * columns + dx)] = index;
        }
    }

    for (int index = 0; index < static_cast<int>(slots.size()); ++index) {
        const auto storedTitleId = slots[static_cast<std::size_t>(index)];
        if (switchu::widgets::isWidgetTitleId(storedTitleId)) {
            const auto* widget = m_widgetStore.find(
                switchu::widgets::widgetIdFromTitleId(storedTitleId));
            if (widget && switchu::widgets::supportedSizes(
                    widget->type, m_appLayoutMode).empty())
                continue;
        }
        if (coveredBy[static_cast<std::size_t>(index)] >= 0 &&
            coveredBy[static_cast<std::size_t>(index)] != index) {
            AppEntry continuation;
            continuation.kind = GridEntryKind::WidgetContinuation;
            model.addEntry(std::move(continuation));
            continue;
        }
        const auto titleId = slots[static_cast<std::size_t>(index)];
        auto found = entries.find(titleId);
        if (found != entries.end()) {
            model.addEntry(found->second);
        } else {
            model.addEntry({});
        }
    }
    if (isCarouselLayout() || isXmbLayout() || isListLayout() || isMetroLayout())
        return compactDynamicLineEntries(model, m_appLayoutMode == AppLayoutMode::Flow || m_appLayoutMode == AppLayoutMode::Shelf || m_appLayoutMode == AppLayoutMode::Deck || m_appLayoutMode == AppLayoutMode::Cover || m_appLayoutMode == AppLayoutMode::Cards || m_appLayoutMode == AppLayoutMode::Xmb || m_appLayoutMode == AppLayoutMode::List || m_appLayoutMode == AppLayoutMode::Metro);
    return model;
}

GridModel WiiUMenuApp::buildOpenFolderModel(std::uint32_t folderId) const {
    GridModel model;
    const auto* folder = m_folderStore.find(folderId);
    if (!folder)
        return model;
    const auto [folderCols, folderRows] = folderGridDimensions(folderId);
    const int perPage = std::max(1, folderCols * folderRows);
    const int occupied = (static_cast<int>(folder->titleIds.size()) + perPage - 1) /
                         perPage;
    const int pages = std::clamp(std::max(folder->pageCount, occupied),
                                 1, switchu::folders::kMaxFolderPages);
    std::vector<std::uint64_t> slots = folder->titleIds;
    slots.resize(static_cast<std::size_t>(pages * perPage), 0);
    std::vector<int> coveredBy(slots.size(), -1);
    std::unordered_map<int, AppEntry> anchors;

    for (int index = 0; index < static_cast<int>(slots.size()); ++index) {
        const std::uint64_t titleId = slots[static_cast<std::size_t>(index)];
        if (titleId == 0) continue;
        auto found = std::find_if(m_allApps.begin(), m_allApps.end(),
            [titleId](const AppEntry& app) { return app.titleId == titleId; });
        if (found == m_allApps.end()) {
            DebugLog::log("[folders] missing title ignored folder=%u tid=%016lX",
                          folderId, static_cast<unsigned long>(titleId));
            continue;
        }

        AppEntry entry = *found;
        entry.isFavorite = m_config.isFavorite(titleId);
        const auto size = gameGridSize(titleId, m_appLayoutMode);
        entry.widgetColumns = std::max(1, size.columns);
        entry.widgetRows = std::max(1, size.rows);
        const int local = index % perPage;
        const int column = local % folderCols;
        const int row = local / folderCols;
        bool fits = column + entry.widgetColumns <= folderCols &&
                    row + entry.widgetRows <= folderRows;
        for (int dy = 0; fits && dy < entry.widgetRows; ++dy) {
            for (int dx = 0; dx < entry.widgetColumns; ++dx) {
                const int cell = index + dy * folderCols + dx;
                if (cell >= static_cast<int>(slots.size()) ||
                    (cell != index && slots[static_cast<std::size_t>(cell)] != 0) ||
                    coveredBy[static_cast<std::size_t>(cell)] >= 0) {
                    fits = false;
                    break;
                }
            }
        }
        if (!fits) {
            entry.widgetColumns = 1;
            entry.widgetRows = 1;
        }
        anchors.emplace(index, entry);
        for (int dy = 0; dy < entry.widgetRows; ++dy)
            for (int dx = 0; dx < entry.widgetColumns; ++dx)
                coveredBy[static_cast<std::size_t>(index + dy * folderCols + dx)] = index;
    }

    for (int index = 0; index < static_cast<int>(slots.size()); ++index) {
        if (coveredBy[static_cast<std::size_t>(index)] >= 0 &&
            coveredBy[static_cast<std::size_t>(index)] != index) {
            AppEntry continuation;
            continuation.kind = GridEntryKind::WidgetContinuation;
            model.addEntry(std::move(continuation));
            continue;
        }
        const auto anchor = anchors.find(index);
        if (anchor != anchors.end())
            model.addEntry(anchor->second);
        else
            model.addEntry({});
    }
    return model;
}

WiiUMenuApp::StreamPump WiiUMenuApp::gridStreamPump() const {
    StreamPump pump;
    if (!m_grid)
        return pump;
    if (m_appLayoutMode == AppLayoutMode::Xmb) {
        // XMB walks one long column, so "one icon per page, page == the index
        // the selection sits on" is the window the streamer needs. It was
        // missing from this test and fell through to the branch below,
        // reporting a page index and page size that describe a grid it is not
        // drawing: the streamer then evicted everything the bar had on screen.
        // That is what emptied the icons after returning from DBI, and why only
        // some of them came back on the next visit.
        pump.page = std::max(0, m_grid->xmbStreamCenterIndex());
        pump.perPage = 1;
        return pump;
    }
    if (isCarouselLayout() || isListLayout() || isMetroLayout()) {
        pump.page = std::max(0, m_grid->focusedGlobalIndex());
        pump.perPage = 1;
        return pump;
    }
    pump.page = m_grid->currentPage();
    pump.perPage = m_grid->iconsPerPage();
    return pump;
}

void WiiUMenuApp::startActivityPrefetch() {
    m_activityPrefetchPending = false;
    std::vector<std::pair<std::uint64_t, std::string>> installed;
    if (!m_allApps.empty()) {
        for (const auto& app : m_allApps) {
            if (app.titleId != 0 && (app.isApplication() || m_config.isGamePort(app.titleId)))
                installed.emplace_back(app.titleId, app.title);
        }
    } else {
        for (int i = 0; i < m_model.count(); ++i) {
            const auto& entry = m_model.at(i);
            if (entry.titleId != 0 && (entry.isApplication() || m_config.isGamePort(entry.titleId)))
                installed.emplace_back(entry.titleId, entry.title);
        }
    }
    m_activityLogManager.resetCancel();
    m_threadPool.submit([this, installed = std::move(installed)]() {
        m_activityLogManager.refresh(installed);
    });
}

void WiiUMenuApp::pumpIconStreamer() {
    if (!m_grid)
        return;
    const StreamPump pump = gridStreamPump();
    m_iconStreamer.onPageChanged(pump.page, pump.perPage,
                                 app().gpu(), app().renderer(), m_grid->allIcons());
}

void WiiUMenuApp::updateGridXmbContext() {
    if (!m_grid) return;
    ensureXmbTextures();
    IconGrid::XmbContext ctx;
    ctx.fontNormal = &m_fontNormal;
    ctx.fontSmall = &m_fontSmall;

    const auto pick = [](nxui::Texture& preferred, nxui::Texture* fallback) -> nxui::Texture* {
        return preferred.valid() ? &preferred : fallback;
    };

    // Look the icons up by entry, not by slot: the sidebar order is user-set.
    const auto sidebarIcon = [this](int id) -> nxui::Texture* {
        AppletButton* button = m_sidebar.buttonForId(id);
        return button ? button->icon() : nullptr;
    };
    nxui::Texture* sidebarAlbum = sidebarIcon(0);
    nxui::Texture* sidebarMii = sidebarIcon(1);
    nxui::Texture* sidebarSettings = sidebarIcon(4);
    nxui::Texture* sidebarControllers = sidebarIcon(6);
    nxui::Texture* sidebarPower = sidebarIcon(9);
    nxui::Texture* sidebarThemes = sidebarIcon(8);

    ctx.texAlbum = pick(m_xmbAlbumTex, sidebarAlbum);
    ctx.texSettings = pick(m_xmbSettingsTex, sidebarSettings);
    ctx.texControllers = pick(m_xmbControllersTex, sidebarControllers);
    ctx.texPower = pick(m_xmbPowerTex, sidebarPower);
    ctx.texThemes = pick(m_xmbThemesTex, sidebarThemes);
    ctx.texMii = pick(m_xmbMiiTex, sidebarMii);
    ctx.texMediaCenter = pick(m_xmbMediaCenterTex, ctx.texAlbum);
    ctx.texUser = m_userAvatarButtons.empty() ? ctx.texMii : m_userAvatarButtons[0]->avatarTexture();
    ctx.texNetwork = pick(m_xmbNetworkTex, ctx.texSettings);
    ctx.texBrowser = pick(m_xmbBrowserTex, ctx.texNetwork);
    ctx.texGames = &m_gameCardTex;
    ctx.texHomebrew = pick(m_xmbHomebrewTex, ctx.texAlbum);

    if (!m_userAvatarButtons.empty()) {
        ctx.upTarget = m_userAvatarButtons[m_userAvatarButtons.size() / 2].get();
    } else if (m_mediaCenterButton) {
        ctx.upTarget = m_mediaCenterButton.get();
    }
    for (const auto& btn : m_sidebar.leftButtons()) {
        if (btn && btn->isVisible() && btn->isFocusable())
            ctx.leftTargets.push_back(btn.get());
    }
    for (const auto& btn : m_sidebar.rightButtons()) {
        if (btn && btn->isVisible() && btn->isFocusable())
            ctx.rightTargets.push_back(btn.get());
    }

    ctx.onOpenSettings = [this]() {
        m_audio.playSfx(Sfx::ModalShow);
        createSettings();
        if (m_settings) {
            m_settingsReturnFocus = focusManager().current();
            m_navigator.navigate(switchu::navigation::Route::Settings);
            if (m_themeShop && m_themeShop->isActive()) m_themeShop->hide();
            m_settings->show();
            focusManager().setFocus(m_settings.get());
        }
    };
    ctx.onOpenThemeShop = [this]() {
        m_audio.playSfx(Sfx::ModalShow);
        m_fastReturnRequested = false;
        createThemeShop();
        if (m_themeShop) {
            m_themeShopReturnFocus = focusManager().current();
            m_navigator.navigate(switchu::navigation::Route::ThemeShop);
            if (m_settings && m_settings->isActive()) m_settings->hide();
            m_themeShop->beginStateRefreshBatch();
            publishUpdateState();
            refreshThemeShopState(false);
            m_themeShop->endStateRefreshBatch();
            m_themeShop->setLayoutModeState(m_appLayoutMode);
            m_themeShop->show();
            focusManager().setFocus(m_themeShop.get());
        }
    };
    ctx.onOpenControllers = [this]() { m_launcher.launchControllerPairing(); };
    ctx.onOpenPower = [this]() {
        if (!m_dialog) return;
        auto& i18n = nxui::I18n::instance();
        m_audio.playSfx(Sfx::ModalShow);
        m_dialogReturnFocus = focusManager().current();
        m_dialog->show(
            i18n.tr("power.title", "Power"),
            i18n.tr("power.choose_action", "Choose a power action."),
            {
                {i18n.tr("button.cancel", "Cancel"), [this]() { }, true},
                {i18n.tr("power.sleep", "Sleep"), [this]() {
#ifdef SWITCHU_MENU
                    m_homeCore.enterSleep();
#endif
                }},
                {i18n.tr("power.reboot", "Restart"), [this]() {
#ifdef SWITCHU_MENU
                    m_launcher.reboot();
#endif
                }},
                {i18n.tr("power.shutdown", "Turn Off"), [this]() {
#ifdef SWITCHU_MENU
                    m_launcher.shutdown();
#endif
                }}
            }
        );
    };
    ctx.onOpenAlbum = [this]() { m_launcher.launchAlbum(); };
    ctx.onOpenMediaCenter = [this]() {
        m_audio.playSfx(Sfx::Activate);
        toggleMediaCenter();
    };
    ctx.onOpenUserPage = [this]() {
        AccountUid uids[8] = {};
        s32 total = 0;
        accountListAllUsers(uids, 8, &total);
        m_launcher.launchUserPage(total > 0 ? uids[0] : AccountUid{});
    };
    ctx.onOpenMiiEditor = [this]() { m_launcher.launchMiiEditor(); };
    ctx.onOpenNetConnect = [this]() { m_launcher.launchNetConnect(); };
    // No integrated browser launch path exists yet. Do not expose a second
    // Internet Settings shortcut under a false Web Browser label; layoutXmb()
    // only adds the browser row when this callback is present.
    ctx.onOpenWebBrowser = {};
    ctx.onOpenHbMenu = [this]() { openHomebrewLauncher(); };

    m_grid->setXmbContext(ctx);
}

void WiiUMenuApp::updateGridListContext() {
    if (!m_grid) return;
    IconGrid::ListContext ctx;
    ctx.fontNormal = &m_fontNormal;
    ctx.fontSmall = &m_fontSmall;
    m_grid->setListContext(ctx);
    m_grid->setGameDetailProvider([this](std::uint64_t titleId) {
        return getGameDetailInfo(titleId);
    });
}

void WiiUMenuApp::updateGridCardsContext() {
    if (!m_grid) return;
    IconGrid::CardsContext ctx;
    ctx.fontNormal = &m_fontNormal;
    ctx.fontSmall = &m_fontSmall;
    ctx.onOptions = [this]() {
        showIconOptions();
    };
    ctx.onSort = [this]() {
        cycleSortMode();
    };
    ctx.onApplet = [this]() {
        m_launcher.launchAlbum();
    };
    ctx.onPlay = [this]() {
        if (auto* cur = focusManager().current()) {
            if (cur->tag() == "glossy_icon") {
                auto* icon = static_cast<GlossyIcon*>(cur);
                icon->activate();
            }
        }
    };
    ctx.onSfxNavigate = [this]() {
        m_audio.playSfx(Sfx::Navigate);
    };
    m_grid->setCardsContext(ctx);
    m_grid->setGameDetailProvider([this](std::uint64_t titleId) {
        return getGameDetailInfo(titleId, false);
    });
}

// The Metro view hides the whole top HUD except the centre cluster, so the
// shutdown tile only exists there. In Metro mode, the buttons sit on the top right
// (x=778) alongside the media center button. Do not let m_topHud collapse them to x=0.
void WiiUMenuApp::applyMetroPowerButton(bool isMetro) {
    if (!m_powerButton) return;
    m_powerButton->setVisible(isMetro);
    m_powerButton->setFocusable(isMetro);
    if (m_grid)
        m_grid->setMetroUpTarget(isMetro ? static_cast<nxui::Widget*>(m_browserButton ? static_cast<nxui::Widget*>(m_browserButton.get()) : m_mediaCenterButton.get()) : nullptr);
    if (m_topCenterCluster) {
        if (isMetro) {
            m_topCenterCluster->setRect({778.f, 18.f, 186.f, 48.f}); // media + browser + power, right edge 964
            m_topCenterCluster->layout();
        } else {
            m_topCenterCluster->setSize(120.f, 48.f); // media + browser
            m_topCenterCluster->layout();
            if (m_topHud) layoutTopHud();
        }
    }
}
void WiiUMenuApp::updateGridMetroContext() {
    if (!m_grid) return;
    ensureMetroTextures();
    updateGridXmbContext();
    IconGrid::MetroContext ctx;
    ctx.fontNormal = &m_fontNormal;
    ctx.fontSmall = &m_fontSmall;
    if (!m_userAvatarButtons.empty() && m_userAvatarButtons[0]) {
        ctx.username = m_userAvatarButtons[0]->nickname();
    }
    ctx.texThemes = &m_metroThemesTex;
    ctx.texControllers = &m_metroControllersTex;
    ctx.texAlbum = &m_metroAlbumTex;
    ctx.texMusic = &m_metroMusicTex;
    ctx.texSettings = &m_metroSettingsTex;
    ctx.texHomebrew = &m_metroHomebrewTex;
    m_grid->setMetroContext(ctx);
    m_grid->setMetroTileSpans(m_config.metroTileSpans);
    m_grid->onMetroTileSpanChanged([this](std::uint64_t titleId, int spanW, int spanH) {
        m_config.metroTileSpans[titleId] = {spanW, spanH};
        m_config.save();
        if (spanW > 1 || spanH > 1) {
            std::vector<AppEntry> batch;
            evaluateMetroArtwork(titleId, spanW, spanH,
                                 switchu::menu::metro_art::Origin::Explicit, batch);
            submitMetroArtwork(std::move(batch));
            ensureGameArtwork(titleId);
            syncGameArtworkTextures(titleId);
        } else {
            syncGameArtworkTextures(titleId);
        }
    });
    // Every configured expanded title that still lacks the artwork its tile
    // draws goes into one scrape; the scraper accepts a whole vector of apps.
    std::vector<AppEntry> bootBatch;
    for (const auto& kv : m_config.metroTileSpans) {
        if (kv.second.first > 1 || kv.second.second > 1) {
            evaluateMetroArtwork(kv.first, kv.second.first, kv.second.second,
                                 switchu::menu::metro_art::Origin::Boot, bootBatch);
            ensureGameArtwork(kv.first);
            syncGameArtworkTextures(kv.first);
        }
    }
    submitMetroArtwork(std::move(bootBatch));
}

// Decides, for one expanded tile, whether it needs a scrape and whether that
// scrape starts now or waits behind a busy scraper. The decision is made by the
// pure Scheduler (core/MetroArtworkTrigger.hpp, host-tested); this function only
// gathers the inputs and logs. No URL, key or header is ever logged.
void WiiUMenuApp::evaluateMetroArtwork(std::uint64_t titleId, int spanW, int spanH,
                                       switchu::menu::metro_art::Origin origin,
                                       std::vector<AppEntry>& startBatch) {
    namespace art = switchu::menu::metro_art;
    const AppEntry* entry = nullptr;
    for (const auto& app : m_allApps) {
        if (app.titleId == titleId) { entry = &app; break; }
    }
    const bool proxy = m_config.steamGridDbApiKey.empty();
    const bool heroValid = SteamGridDbManager::probeArtwork(
        SteamGridDbManager::heroPath(titleId),
        SteamGridDbManager::ArtworkKind::Hero) == SteamGridDbManager::ArtworkStatus::Valid;
    const bool iconValid = SteamGridDbManager::probeArtwork(
        SteamGridDbManager::iconPath(titleId),
        SteamGridDbManager::ArtworkKind::Icon) == SteamGridDbManager::ArtworkStatus::Valid;
    const art::Need need = art::neededKind({spanW, spanH, heroValid, iconValid, proxy});
    const char* originName = origin == art::Origin::Explicit ? "explicit" : "boot";

    art::Decision decision;
    if (entry == nullptr && need != art::Need::None) {
        // The app list may not be loaded yet at boot; nothing is recorded, so a
        // later rebuild can still act on the title.
        decision = {art::Action::Skip, "no-app"};
    } else {
        decision = m_metroArt.trigger(titleId, need, origin, m_steamGridDb.running(),
                                      m_steamGridDbWasRunning);
    }
    if (decision.action == art::Action::Start && entry != nullptr)
        startBatch.push_back(*entry);
    if (decision.action == art::Action::Skip) {
        DebugLog::log("[metro-art] tid=%016llX span=%dx%d need=%s hero=%d icon=%d proxy=%d origin=%s action=skip:%s",
                      static_cast<unsigned long long>(titleId), spanW, spanH, art::needName(need),
                      heroValid ? 1 : 0, iconValid ? 1 : 0, proxy ? 1 : 0, originName,
                      decision.reason);
    } else {
        DebugLog::log("[metro-art] tid=%016llX span=%dx%d need=%s hero=%d icon=%d proxy=%d origin=%s action=%s",
                      static_cast<unsigned long long>(titleId), spanW, spanH, art::needName(need),
                      heroValid ? 1 : 0, iconValid ? 1 : 0, proxy ? 1 : 0, originName,
                      art::actionName(decision.action));
    }
}

// Starts one scrape for the whole batch through the same submission path as the
// manual scan. A refused start queues the titles instead of dropping
// them, and records no attempt.
void WiiUMenuApp::submitMetroArtwork(std::vector<AppEntry> apps) {
    if (apps.empty()) return;
    std::vector<std::uint64_t> ids;
    ids.reserve(apps.size());
    for (const auto& app : apps) ids.push_back(app.titleId);
    if (!startSteamGridDbScrapeWithInputs(apps, SteamGridDbManager::ScrapeScope::GlobalIncremental)) {
        m_metroArt.startRefused(ids);
        DebugLog::log("[metro-art] start refused; queued n=%zu", ids.size());
        return;
    }
    m_artworkRun.beginRun();
    m_metroArt.started(ids);
    DebugLog::log("[metro-art] started n=%zu", ids.size());
}

// Releases the uploaded textures of the given titles, and drops any decode that
// could still publish pre-scrape pixels for them. Every holder is detached
// BEFORE the GPU wait and the erase: the tiles, and the move-mode ghost, which
// copies the same texture pointers. The ordering matches the release path in
// syncWidgetPageAssets(): no texture is destroyed while a frame may use it, and
// no pointer to a destroyed texture stays reachable.
void WiiUMenuApp::invalidateGameArtworkTextures(const std::vector<std::uint64_t>& ids) {
    if (ids.empty()) return;
    // An invalidation always follows a source change (or a view change): the
    // title deserves a fresh attempt, so its failure budget starts over.
    for (const std::uint64_t id : ids) m_gameArtworkBackoff.reset(id);
    const auto has = [&ids](std::uint64_t id) {
        return std::find(ids.begin(), ids.end(), id) != ids.end();
    };
    // A decode that read the files before the scrape finished must not publish.
    // The cancel takes only the gate mutex, never TitleGuard, and waits for any
    // publication already holding it.
    if (m_gameArtworkDecode && has(m_gameArtworkDecode->titleId)) {
        const auto decode = m_gameArtworkDecode;
        decode->publicationGate.cancel();
    }
    if (m_gameArtworkReady && has(m_gameArtworkReady->titleId)) {
        m_gameArtworkReady.reset();
        m_gameArtworkUploadTextures = {};
        m_gameArtworkUploadStage = 0;
    }
    bool resident = false;
    for (const std::uint64_t id : ids) {
        if (m_gameArtwork.count(id)) { resident = true; break; }
    }
    if (!resident) return;
    if (m_grid) {
        for (const auto& icon : m_grid->allIcons()) {
            if (icon && has(icon->titleId()))
                icon->setWideGameTextures(nullptr, nullptr, nullptr);
        }
    }
    if (m_editGhostIcon && has(m_editGhostIcon->titleId()))
        m_editGhostIcon->setWideGameTextures(nullptr, nullptr, nullptr);
    app().gpu().waitIdle();
    for (const std::uint64_t id : ids) m_gameArtwork.erase(id);
#ifdef NXUI_BACKEND_DEKO3D
    app().renderer().reclaimReleasedTextureSlotsAfterIdle();
#endif
}

// Called once per frame by syncSteamGridDb() with the SAME status snapshot it
// just processed, so a manual run's terminal result is never overwritten by a
// start made in this call. The scheduler consumes each terminal result exactly
// once, whoever started the run: it reloads an automatic run's titles, records
// an early stop (service rejection or cancel) even when nothing is queued, and
// only then submits the queued titles as one batch.
void WiiUMenuApp::consumeMetroArtworkResult(const SteamGridDbManager::Status& st) {
    namespace art = switchu::menu::metro_art;
    if (m_steamGridDbWasRunning && m_metroArt.runActive()) {
        // A manual run took the scraper before our terminal result was consumed.
        const std::vector<std::uint64_t> abandoned = m_metroArt.abandonRun();
        const std::vector<std::uint64_t> stale = m_artworkRun.unhandled(abandoned);
        invalidateGameArtworkTextures(stale);
        for (const std::uint64_t id : stale) {
            ensureGameArtwork(id);
            syncGameArtworkTextures(id);
        }
        // No beginRun() here. The ledger belongs to the run that
        // most recently started, and every run start resets it (submitMetroArtwork
        // and startSteamGridDbScrape). When a manual run took the scraper
        // mid-run, the ledger already holds that run's handled titles; resetting
        // it in this branch made the manual batch end sweep -- and decode a
        // second time -- artwork the run had just published.
    }
    const art::RunEnd end{st.finished, st.running, st.completed, st.total, st.message,
                          st.revision};
    const auto terminal = m_metroArt.onStatus(end);
    if (terminal.handled) {
        if (terminal.ownedRun) {
            // Only the titles this run has not handled yet can still
            // hold pre-scan pixels. A title that finished early was already
            // invalidated and decoded by the per-title path; sweeping it again
            // erased its fresh texture and decoded it twice.
            const std::vector<std::uint64_t> stale = m_artworkRun.unhandled(terminal.runTitles);
            invalidateGameArtworkTextures(stale);
            for (const std::uint64_t id : stale) {
                ensureGameArtwork(id);
                syncGameArtworkTextures(id);
            }
            m_artworkRun.beginRun();
        }
        DebugLog::log("[metro-art] run ended owned=%d early=%d completed=%d total=%d queued=%zu",
                      terminal.ownedRun ? 1 : 0, terminal.stoppedEarly ? 1 : 0, st.completed,
                      st.total, m_metroArt.queued());
    }
}

// A manual scrape calls SteamGridDbManager::start() directly, and start()
// replaces the status. Input runs before the frame update, so an automatic
// run's terminal result (possibly an early stop) could be overwritten before
// syncSteamGridDb() ever read it. Consume it here, before the manual start,
// without draining the automatic queue: the manual request goes first.
void WiiUMenuApp::settleMetroArtworkBeforeManualStart() {
    if (m_steamGridDb.running()) return;
    consumeMetroArtworkResult(m_steamGridDb.status());
}

void WiiUMenuApp::drainMetroArtwork(const SteamGridDbManager::Status& st) {
    namespace art = switchu::menu::metro_art;
    consumeMetroArtworkResult(st);
    if (st.running || m_steamGridDb.running()) return;

    std::vector<AppEntry> apps;
    for (const std::uint64_t id : m_metroArt.takeQueued(false, m_steamGridDbWasRunning)) {
        const auto span = m_config.metroTileSpans.find(id);
        if (span == m_config.metroTileSpans.end()) continue;
        const bool proxy = m_config.steamGridDbApiKey.empty();
        const bool heroValid = SteamGridDbManager::probeArtwork(
            SteamGridDbManager::heroPath(id),
            SteamGridDbManager::ArtworkKind::Hero) == SteamGridDbManager::ArtworkStatus::Valid;
        const bool iconValid = SteamGridDbManager::probeArtwork(
            SteamGridDbManager::iconPath(id),
            SteamGridDbManager::ArtworkKind::Icon) == SteamGridDbManager::ArtworkStatus::Valid;
        if (art::neededKind({span->second.first, span->second.second, heroValid, iconValid,
                             proxy}) == art::Need::None)
            continue;
        for (const auto& app : m_allApps) {
            if (app.titleId == id) { apps.push_back(app); break; }
        }
    }
    if (!apps.empty()) DebugLog::log("[metro-art] drained n=%zu", apps.size());
    submitMetroArtwork(std::move(apps));
}

void WiiUMenuApp::cycleCurrentMetroTileSize() {
    if (!m_grid || m_appLayoutMode != AppLayoutMode::Metro) return;
    const int focused = m_grid->focusedGlobalIndex();
    if (focused >= 0) {
        auto icon = m_grid->metroSharedIconAt(focused);
        if (icon && icon->titleId() != 0 && icon->titleId() < 0xF000000000000000ULL) {
            int nextW = 1, nextH = 1;
            auto it = m_config.metroTileSpans.find(icon->titleId());
            int curW = (it != m_config.metroTileSpans.end()) ? it->second.first : 1;
            int curH = (it != m_config.metroTileSpans.end()) ? it->second.second : 1;
            if (curW == 1 && curH == 1) { nextW = 2; nextH = 1; }
            else if (curW == 2 && curH == 1) { nextW = 2; nextH = 2; }
            else { nextW = 1; nextH = 1; }

            if (nextW > 1 || nextH > 1) {
                // The scrape decision is made once, by the span-change callback
                // that m_grid->cycleMetroTileSize() fires below.
                ensureGameArtwork(icon->titleId());
                const auto artwork = m_gameArtwork.find(icon->titleId());
                if (artwork != m_gameArtwork.end()) {
                    icon->setWideGameTextures(artwork->second.hero.get(), artwork->second.logo.get(), artwork->second.icon.get());
                }
            } else {
                icon->setWideGameTextures(nullptr, nullptr, nullptr);
            }
        }
        m_grid->cycleMetroTileSize(focused);
        m_audio.playSfx(Sfx::Navigate);
    }
}

IconGrid::GameDetailInfo WiiUMenuApp::getGameDetailInfo(std::uint64_t titleId, bool includeSummary) {
    IconGrid::GameDetailInfo info;
    if (titleId == 0) return info;

    // 1. Local control cache (Publisher, Version)
    switchu::control_cache::Meta meta{};
    if (switchu::control_cache::readMeta(titleId, meta)) {
        if (meta.publisher[0] != '\0') info.publisher = meta.publisher;
        if (meta.display_version[0] != '\0') info.version = meta.display_version;
    }

    // Storage: Check if game card or SD
    auto* cur = focusManager().current();
    if (cur && cur->tag() == "glossy_icon") {
        auto* icon = static_cast<GlossyIcon*>(cur);
        if (icon->titleId() == titleId && icon->isGameCard()) {
            info.storage = "Game Card";
        } else {
            info.storage = "Installed";
        }
    }

    // 2. Play stats from ActivityLogManager
    const auto* stats = m_activityLogManager.findTitleStats(titleId);
    if (stats) {
        if (stats->totalPlaytimeSeconds > 0) {
            std::uint64_t mins = stats->totalPlaytimeSeconds / 60;
            if (mins < 60) {
                info.playtime = std::to_string(mins) + " mins";
            } else {
                std::uint64_t hrs = mins / 60;
                std::uint64_t remM = mins % 60;
                info.playtime = remM == 0 ? (std::to_string(hrs) + " hrs")
                                          : (std::to_string(hrs) + " hrs " + std::to_string(remM) + " mins");
            }
        }
        if (stats->totalLaunches > 0) {
            info.playCount = std::to_string(stats->totalLaunches) + (stats->totalLaunches == 1 ? " play" : " plays");
        }
        if (stats->lastPlayedTimestamp > 0) {
            std::time_t t = static_cast<std::time_t>(stats->lastPlayedTimestamp);
            std::tm tmVal{};
            #if defined(_WIN32)
            localtime_s(&tmVal, &t);
            #else
            localtime_r(&t, &tmVal);
            #endif
            char dateBuf[32];
            std::strftime(dateBuf, sizeof(dateBuf), "%Y-%m-%d", &tmVal);
            info.lastPlayed = dateBuf;
        }
    }

    // 3. Synopsis / Summary
    if (includeSummary)
        info.summary = getOrFetchSummary(titleId);

    return info;
}

std::string WiiUMenuApp::getOrFetchSummary(std::uint64_t titleId) {
    if (titleId == 0) return {};

    // 1. In-memory cache
    {
        std::lock_guard<std::mutex> lock(m_summaryMutex);
        auto it = m_summaryCache.find(titleId);
        if (it != m_summaryCache.end()) {
            return it->second;
        }
    }

    // 2. SD card cache: sdmc:/config/OmniLaunch/metadata/<hexTitleId>.txt
    char hexBuf[17];
    std::snprintf(hexBuf, sizeof(hexBuf), "%016llX", static_cast<unsigned long long>(titleId));
    std::string path = std::string("sdmc:/config/OmniLaunch/metadata/") + hexBuf + ".txt";

    std::ifstream file(path);
    if (file.is_open()) {
        std::string summary((std::istreambuf_iterator<char>(file)),
                             std::istreambuf_iterator<char>());
        if (!summary.empty()) {
            std::lock_guard<std::mutex> lock(m_summaryMutex);
            m_summaryCache[titleId] = summary;
            return summary;
        }
    }

    return {};
}

void WiiUMenuApp::triggerSummaryFetchIfNeeded(std::uint64_t titleId) {
    if (titleId == 0) return;

    // Check memory cache, pending state, and cooldown
    std::uint64_t requestTicket = 0;
    {
        std::lock_guard<std::mutex> lock(m_summaryMutex);
        if (m_summaryCache.find(titleId) != m_summaryCache.end())
            return;
        if (m_summaryPending.find(titleId) != m_summaryPending.end())
            return;
        auto coolIt = m_summaryFailedCooldown.find(titleId);
        if (coolIt != m_summaryFailedCooldown.end() && coolIt->second > 0.f)
            return;
        requestTicket = ++m_nextSummaryTicket;
        m_summaryTickets[titleId] = requestTicket;
        m_summaryPending.insert(titleId);
    }

    // Get title name
    std::string titleName;
    for (const auto& app : m_allApps) {
        if (app.titleId == titleId) {
            titleName = app.title;
            break;
        }
    }
    if (titleName.empty()) {
        for (int i = 0; i < m_model.count(); ++i) {
            if (m_model.at(i).titleId == titleId && !m_model.at(i).title.empty()) {
                titleName = m_model.at(i).title;
                break;
            }
        }
    }
    if (titleName.empty()) {
        switchu::control_cache::Meta meta{};
        if (switchu::control_cache::readMeta(titleId, meta) && meta.name[0] != '\0') {
            titleName = meta.name;
        }
    }

    char hexBuf[17];
    std::snprintf(hexBuf, sizeof(hexBuf), "%016llX", static_cast<unsigned long long>(titleId));
    std::string path = std::string("sdmc:/config/OmniLaunch/metadata/") + hexBuf + ".txt";

    // Snapshot parameters on UI thread to prevent data races with concurrent unmark/edits
    const std::string platform = m_config.isGamePort(titleId)
        ? m_config.gamePortPlatform(titleId)
        : "nintendo-switch";
    const std::string queryTitle = m_config.isGamePort(titleId)
        ? m_config.gamePortSearchTitle(titleId, titleName)
        : titleName;
    const std::string langTag = nxui::I18n::instance().activeLanguageTag();

    m_threadPool.submit([this, titleId, titleName, path, platform, queryTitle, langTag, requestTicket]() {
        auto isValidRequest = [&]() {
            auto ticketIt = m_summaryTickets.find(titleId);
            return ticketIt != m_summaryTickets.end() && ticketIt->second == requestTicket &&
                   m_summaryPending.find(titleId) != m_summaryPending.end();
        };
        // Check SD cache first
        std::ifstream file(path);
        if (file.is_open()) {
            std::string diskSummary((std::istreambuf_iterator<char>(file)),
                                     std::istreambuf_iterator<char>());
            if (!diskSummary.empty()) {
                std::lock_guard<std::mutex> lock(m_summaryMutex);
                if (isValidRequest()) {
                    m_summaryCache[titleId] = diskSummary;
                    m_summaryPending.erase(titleId);
                }
                return;
            }
        }

        if (!titleName.empty()) {
            DebugLog::log("[metadata] Fetching summary for '%s' (0x%016llX)...", titleName.c_str(), (unsigned long long)titleId);
            try {
                auto makeSummaryQuery = [](const std::string& t, const std::string& p, const std::string& l) {
                    return "?title=" + urlEncode(t)
                        + "&platform=" + urlEncode(p)
                        + "&language=" + urlEncode(l);
                };
                std::string query = makeSummaryQuery(queryTitle, platform, langTag);
                // Same policy as GameMetadataClient (details/MetadataFailure.hpp): a 401/403
                // or 429 from the primary authority never triggers the legacy host.
                const metadata::Transport getTransport = [](const std::string& url) {
                    return themeshop::http::getText(url);
                };
                const std::string responseText = metadata::getWithFallback(
                    getTransport,
                    std::string(switchu::endpoints::kMetadataBaseUrl) + "/v1/metadata" + query,
                    std::string(switchu::endpoints::kLegacyApiBaseUrl) + "/v1/metadata" + query).body;
                nlohmann::json json = nlohmann::json::parse(responseText);

                std::string summary;
                if (json.contains("summary") && json["summary"].is_string()) {
                    summary = json["summary"].get<std::string>();
                } else if (json.contains("storyline") && json["storyline"].is_string()) {
                    summary = json["storyline"].get<std::string>();
                }

                if (summary.empty() && !json.value("found", false)) {
                    const std::string alias = SteamGridDbManager::expandQueryAlias(queryTitle);
                    if (!alias.empty() && alias != queryTitle) {
                        const std::string aliasQuery = makeSummaryQuery(alias, platform, langTag);
                        std::string aliasResp;
                        try {
                            aliasResp = metadata::getWithFallback(
                                getTransport,
                                std::string(switchu::endpoints::kMetadataBaseUrl) + "/v1/metadata" + aliasQuery,
                                std::string(switchu::endpoints::kLegacyApiBaseUrl) + "/v1/metadata" + aliasQuery).body;
                        } catch (const themeshop::http::Cancelled&) {
                            throw;
                        } catch (const std::exception& aliasEx) {
                            // The alias is optional; but an auth/rate rejection of the
                            // alias request is still a service-level failure, not "absent".
                            const auto k = metadata::classify(aliasEx).kind;
                            if (k == metadata::Failure::AuthRejected || k == metadata::Failure::RateLimited)
                                throw;
                        }
                        if (!aliasResp.empty()) {
                            try {
                                const nlohmann::json aliasJson = nlohmann::json::parse(aliasResp);
                                if (aliasJson.contains("summary") && aliasJson["summary"].is_string()) {
                                    summary = aliasJson["summary"].get<std::string>();
                                } else if (aliasJson.contains("storyline") && aliasJson["storyline"].is_string()) {
                                    summary = aliasJson["storyline"].get<std::string>();
                                }
                            } catch (...) {}
                        }
                    }
                }

                std::lock_guard<std::mutex> lock(m_summaryMutex);
                if (!isValidRequest()) {
                    return; // Request was cancelled, unmarked or superseded!
                }

                if (!summary.empty()) {
                    std::filesystem::create_directories("sdmc:/config/OmniLaunch/metadata");
                    std::ofstream out(path);
                    if (out.is_open()) {
                        out << summary;
                    }
                    m_summaryCache[titleId] = summary;
                    m_summaryPending.erase(titleId);
                    DebugLog::log("[metadata] Saved summary for '%s' (%zu chars)", titleName.c_str(), summary.size());
                } else {
                    DebugLog::log("[metadata] No summary in response for '%s'", titleName.c_str());
                    m_summaryFailedCooldown[titleId] = 60.f;
                    m_summaryPending.erase(titleId);
                }
                return;
            } catch (const themeshop::http::Cancelled&) {
                // Cancellation is not a failure: no cooldown, nothing persisted.
                std::lock_guard<std::mutex> lock(m_summaryMutex);
                if (isValidRequest()) m_summaryPending.erase(titleId);
                return;
            } catch (const std::exception& e) {
                const metadata::Classified cls = metadata::classify(e);
                DebugLog::log("[metadata] Summary fetch failed for '%s': %s (class=%d)",
                              titleName.c_str(), e.what(), static_cast<int>(cls.kind));
                std::lock_guard<std::mutex> lock(m_summaryMutex);
                if (isValidRequest()) {
                    // Transient/auth failures only delay the next attempt. The disk
                    // cache and m_summaryCache are NOT touched, so a rejected request can
                    // never be remembered as "this game has no summary".
                    m_summaryFailedCooldown[titleId] = metadata::cooldownSeconds(cls);
                    m_summaryPending.erase(titleId);
                }
                return;
            } catch (...) {
                DebugLog::log("[metadata] Summary fetch failed for '%s': unknown error", titleName.c_str());
                std::lock_guard<std::mutex> lock(m_summaryMutex);
                if (isValidRequest()) {
                    m_summaryFailedCooldown[titleId] = 60.f;
                    m_summaryPending.erase(titleId);
                }
                return;
            }
        }
        std::lock_guard<std::mutex> lock(m_summaryMutex);
        if (isValidRequest()) {
            m_summaryPending.erase(titleId);
        }
    });
}

void WiiUMenuApp::applyDisplayModel(GridModel model, std::uint64_t focusId, bool animate,
                                    const IconAppearOptions& appear) {
    if (!m_grid)
        return;
    const auto isImageAssetWidget = [](switchu::widgets::WidgetType type) {
        return type == switchu::widgets::WidgetType::ImagePin ||
               type == switchu::widgets::WidgetType::RandomScreenshot;
    };
    // Image widgets own GPU textures, sometimes several animation frames.
    // Preserve their icon object across a reflow/move: destroying it directly
    // after the previous frame was submitted can release image memory still in
    // use by Deko3D and crash the menu.
    const auto previousIcons = m_grid->allIcons();
    // Safely detach focus from previous icons before replacing them
    for (const auto& oldIcon : previousIcons) {
        if (oldIcon) {
            if (focusManager().current() == oldIcon.get())
                focusManager().setFocus(nullptr);
            if (m_grid->focusManager().current() == oldIcon.get())
                m_grid->focusManager().setFocus(nullptr);
        }
    }
    for (int i = 0; i < m_model.count() && i < static_cast<int>(previousIcons.size()); ++i) {
        const auto& entry = m_model.at(i);
        if (entry.isWidget() && isImageAssetWidget(entry.widgetType) &&
            entry.titleId != 0 && previousIcons[static_cast<std::size_t>(i)])
            m_retainedImagePins[entry.titleId] = {
                entry.widgetAssetRef,
                previousIcons[static_cast<std::size_t>(i)]->widgetImageAssetPath(),
                previousIcons[static_cast<std::size_t>(i)]};
    }
    m_model = std::move(model);
    // Retention only bridges a reflow/move of the current model. Keeping pins
    // from a closed folder or another page tree would keep every GIF frame
    // alive indefinitely.
    for (auto it = m_retainedImagePins.begin(); it != m_retainedImagePins.end();) {
        bool stillPresent = false;
        for (int i = 0; i < m_model.count(); ++i) {
            const auto& entry = m_model.at(i);
            if (entry.titleId == it->first && entry.isWidget() &&
                isImageAssetWidget(entry.widgetType)) {
                stillPresent = true;
                break;
            }
        }
        if (!stillPresent)
            it = m_retainedImagePins.erase(it);
        else
            ++it;
    }
    std::vector<std::shared_ptr<GlossyIcon>> icons;
    std::vector<std::uint64_t> titleIds;
    icons.reserve(m_model.count());
    titleIds.reserve(m_model.count());
    for (int i = 0; i < m_model.count(); ++i) {
        const auto& entry = m_model.at(i);
        std::shared_ptr<GlossyIcon> icon;
        if (entry.isWidget() && isImageAssetWidget(entry.widgetType)) {
            const auto found = m_retainedImagePins.find(entry.titleId);
            const std::string resolvedPath =
                entry.widgetType == switchu::widgets::WidgetType::RandomScreenshot
                    ? randomScreenshotPath(entry.widgetId)
                    : resolveWidgetAssetRef(entry.widgetAssetRef);
            if (found != m_retainedImagePins.end() &&
                found->second.assetRef == entry.widgetAssetRef &&
                found->second.assetPath == resolvedPath) {
                icon = found->second.icon;
                if (icon)
                    icon->setGridSpan(entry.widgetColumns, entry.widgetRows);
            }
        }
        if (!icon)
            icon = makeIcon(entry);
        icon->setBaseColor(m_theme.iconDefault);
        icon->setBorderColor(m_theme.panelBorder);
        icon->setHighlightColor(m_theme.panelHighlight);
        icon->setCornerRadius(m_theme.iconCornerRadius);
        icon->setLoadingColor(m_theme.cursorNormal);
        icons.push_back(std::move(icon));
        titleIds.push_back(entry.isApplication() ? entry.titleId : 0);
    }
    m_iconStreamer.reconcileTitleIds(titleIds);
    int columns = std::clamp(m_config.gridColumns, 3, 8);
    int rows = std::clamp(m_config.gridRows, 2, 5);
    if (m_openFolderId != 0)
        std::tie(columns, rows) = folderGridDimensions(m_openFolderId);
    auto metrics = computeGridLayoutMetrics(columns, rows, m_openFolderId == 0);
    if (m_openFolderId != 0) {
        // Reserve a real title band above and a title-pill band below. Scaling
        // the cells, rather than merely shrinking the grid rect, prevents the
        // centered first/last rows from escaping those bands.
        metrics.cellW *= 0.92f;
        metrics.cellH *= 0.92f;
        metrics.padX *= 0.92f;
        metrics.padY *= 0.92f;
    }
    // Inside a folder there is no sidebar to the left or right of the grid, so
    // the edge columns are free to flip the page instead.
    const bool inFolder = (m_openFolderId != 0);
    m_grid->setEdgePaging(inFolder);
    m_grid->setSlideTransition(true);
    // When inside an open folder, force Grid presentation so games inside are cleanly navigable
    m_grid->setLayoutMode(inFolder ? AppLayoutMode::Grid : m_appLayoutMode);
    // The line is a ring, so the streamer's window has to wrap with it.
    m_iconStreamer.setRingMode(isCarouselLayout());
    m_grid->setup(std::move(icons), columns, rows, metrics.cellW, metrics.cellH,
                  metrics.padX, metrics.padY);
    if (m_appLayoutMode == AppLayoutMode::Xmb) {
        updateGridXmbContext();
    } else if (m_appLayoutMode == AppLayoutMode::List) {
        updateGridListContext();
    } else if (m_appLayoutMode == AppLayoutMode::Metro) {
        updateGridMetroContext();
    } else if (m_appLayoutMode == AppLayoutMode::Cards) {
        updateGridCardsContext();
    }
    applyPlaytimeBadges();
    wireFocusCallback();

    const bool isMetro = (m_appLayoutMode == AppLayoutMode::Metro);
    if (m_background)    m_background->setVisible(!isMetro);
    if (m_clock)         m_clock->setVisible(!isMetro);
    if (m_userAvatarBar) m_userAvatarBar->setVisible(!isMetro);
    if (m_battery)       m_battery->setVisible(!isMetro);
    if (m_leftSidebar)   m_leftSidebar->setVisible(!isMetro);
    if (m_rightSidebar)  m_rightSidebar->setVisible(!isMetro);
    if (m_pageIndicator) m_pageIndicator->setVisible(m_appLayoutMode != AppLayoutMode::Xmb && m_appLayoutMode != AppLayoutMode::List && m_appLayoutMode != AppLayoutMode::Cards && !isMetro);
    const bool hidePill = (m_openFolderId == 0) && (m_appLayoutMode == AppLayoutMode::Xmb || m_appLayoutMode == AppLayoutMode::List || m_appLayoutMode == AppLayoutMode::Cards || isMetro);
    if (m_titlePill && hidePill) m_titlePill->setVisible(false);
    if (m_mediaCenterButton) m_mediaCenterButton->setMetroStyle(isMetro);
    if (m_browserButton) m_browserButton->setMetroStyle(isMetro);
    applyMetroPowerButton(isMetro);
    m_grid->onEdgePage([this](int dir) { flipPageFromEdge(dir); });
    m_grid->onEdgePageHold([this](int dir) -> bool {
        if (app().navHoldFrames() < 12)
            return false;
        flipPageFromEdge(dir);
        return true;
    });
    m_grid->onFocusChanged([this](nxui::Widget* w) {
        if (w) focusManager().setFocus(w);
    });
    m_grid->onPageSwitched([this]() {
        if (m_editMode && m_editTargetIndex >= 0) {
            const int perPage = std::max(1, m_grid->iconsPerPage());
            const int local = m_editTargetIndex % perPage;
            m_editTargetIndex = m_grid->currentPage() * perPage + local;
            if (m_editTargetIndex >= m_model.count())
                m_editTargetIndex = std::max(0, m_model.count() - 1);
            if (m_editGhostIcon)
                m_editGhostTargetRect = m_grid->gridSpanRect(
                    m_editTargetIndex,
                    m_editGhostIcon->gridSpanColumns(),
                    m_editGhostIcon->gridSpanRows());
        }
        pumpIconStreamer();
        if (auto* target = m_grid->focusManager().current())
            focusManager().setFocus(target);
        updateCursor();
    });
    if (!focusTitle(focusId)) {
        if (auto* first = m_grid->focusManager().current())
            focusManager().setFocus(first);
    }
    pumpIconStreamer();
    m_widgetAssetPage = -1;
    if (animate) m_grid->startAppearAnimation(appear);
    else for (auto& icon : m_grid->allIcons()) icon->forceVisible();
    if (m_openFolderId != 0) {
        const nxui::Rect panel = folderPanelRect();
        if (m_folderZoom) m_folderZoom->retarget(panel);
        placeFolderHeader(panel);
    }
    // Safety net for any rebuild while moving: never leave an out-of-range
    // placement index (that pins the ghost at the origin).
    if (m_editMode && (m_editTargetIndex < 0 || m_editTargetIndex >= m_model.count()))
        syncEditPlacementAfterModelChange(m_openFolderId != 0);
    syncEditJiggle();
    updateCursor();
}

// Text entry is drawn by the menu itself. TextEntryScreen carries why the
// system keyboard cannot be used from a library applet.
void WiiUMenuApp::createTextEntry() {
    if (m_textEntry) return;
    m_textEntry = std::make_shared<TextEntryScreen>();
    if (m_overlayLayer) m_overlayLayer->addChild(m_textEntry);
    m_textEntry->setFont(&m_fontNormal);
    m_textEntry->setSmallFont(&m_fontSmall);
    m_textEntry->setTheme(&m_theme);
    m_textEntry->onKeySfx([this]() { m_audio.playSfx(Sfx::Activate); });
    m_textEntry->onNavigateSfx([this]() { m_audio.playSfx(Sfx::Navigate); });
    m_textEntry->onCloseSfx([this]() { m_audio.playSfx(Sfx::ModalHide); });
    m_textEntry->onAccessibilityAnnouncement([this](const std::string& text) {
        m_accessibility.announce(text);
    });
}

void WiiUMenuApp::requestTextEntry(const std::string& title, const std::string& guide,
                                   const std::string& initial, int maxLength,
                                   bool password,
                                   std::function<void(const std::string&)> onAccept,
                                   std::function<void()> onCancel) {
    if (m_contextMenu && m_contextMenu->isActive())
        m_contextMenu->hide(false);
    createTextEntry();
    if (!m_textEntry)
        return;
    // Created in onCreate, before the overlays that can sit above it, so it is
    // moved to the end of the tree before being shown. Same ordering fix the
    // dialogs and the controller test carry.
    raiseOverlay(m_textEntry);
    nxui::Widget* returnFocus = focusManager().current();
    DebugLog::log("[textentry] requestTextEntry returnFocus=%p", (void*)returnFocus);
    auto restoreFocus = [this, returnFocus]() {
        nxui::Widget* target = isCurrentFocusableWidget(returnFocus)
            ? returnFocus : nullptr;
        // Whatever had focus may be gone by now, and leaving focus on the closed
        // keyboard is what dragged the selection ring along with it.
        if (!target && m_grid)
            target = m_grid->focusManager().current();
        if (target) {
            m_suppressNextNavigateSfx = true;
            focusManager().setFocus(target);
        }
        // The ring was hidden while the keyboard was up and its target was never
        // moved, so showing it again animated it down from the panel's own rect
        // -- the keyboard-sized selection left behind on close. Snap it instead.
        if (m_cursor && target)
            m_cursor->moveTo(target->focusRect().expanded(4.f), 0.f);
        DebugLog::log("[textentry] restoreFocus target=%p returnFocus=%p m_dialog=%p fellBackToGrid=%d",
                      (void*)target, (void*)returnFocus, (void*)m_dialog.get(),
                      (target && target != returnFocus) ? 1 : 0);
    };
    m_textEntry->onAccept([this, onAccept, restoreFocus](const std::string& value) {
        DebugLog::log("[textentry] onAccept fired");
        restoreFocus();
        if (onAccept) onAccept(value);
        DebugLog::log("[textentry] onAccept callback returned");
    });

    m_textEntry->onCancel([restoreFocus, onCancel]() {
        restoreFocus();
        if (onCancel) onCancel();
    });

    TextEntryScreen::Request request;
    request.title = title;
    request.guide = guide;
    request.initial = initial;
    request.maxLength = maxLength;
    request.password = password;
    m_audio.playSfx(Sfx::ModalShow);
    m_textEntry->show(request);
    focusManager().setFocus(m_textEntry.get());
    DebugLog::log("[textentry] show() called, focus set to m_textEntry=%p isActive=%d",
                  (void*)m_textEntry.get(), m_textEntry->isActive());
}
// A folder is still worth having when the keyboard cannot be reached, so one is
// created under the first free default name instead of the action doing nothing.
std::string WiiUMenuApp::defaultFolderName() const {
    const std::string base = nxui::I18n::instance().tr("folder.default_name", "Folder");
    auto taken = [this](const std::string& candidate) {
        for (const auto& folder : m_folderStore.all())
            if (folder.name == candidate)
                return true;
        return false;
    };
    if (!taken(base))
        return base;
    for (int suffix = 2; suffix < 1000; ++suffix) {
        const std::string candidate = base + " " + std::to_string(suffix);
        if (!taken(candidate))
            return candidate;
    }
    return base;
}

bool WiiUMenuApp::saveFoldersOrReport(const char* operation) {
    if (m_folderStore.save())
        return true;
    DebugLog::log("[folders] operation failed op=%s", operation ? operation : "unknown");
    m_folderStore.load();
    auto& i18n = nxui::I18n::instance();
    m_dialog->show(i18n.tr("folder.error_title", "Folder error"),
                   i18n.tr("folder.save_error", "The folder change could not be saved."),
                   {{i18n.tr("button.ok", "OK"), {}, true}});
    focusManager().setFocus(m_dialog.get());
    return false;
}

// FolderStore::addTitle() and removeTitle() existed from the 1.2 merge with no
// caller and no way in: a folder could be created but nothing could be put in
// it. Y only ever swapped two icons, because moving is a placement, not a
// membership change. This is the membership change, offered from the dossier.
void WiiUMenuApp::showFolderAssignment(std::uint64_t titleId, const std::string& title) {
#ifdef SWITCHU_MENU
    if (!m_dialog || titleId == 0)
        return;
    auto& i18n = nxui::I18n::instance();
    raiseOverlay(m_dialog);
    // Only return to the dossier if that is where this came from; homebrew
    // reaches here from a plain dialog with no dossier behind it.
    m_dialogReturnFocus = (m_gameDetails && m_gameDetails->isActive())
        ? m_gameDetails.get() : m_dialogReturnFocus;
    m_audio.playSfx(Sfx::ModalShow);

    const std::uint32_t current = m_folderStore.folderForTitle(titleId);
    if (current != 0) {
        const auto* folder = m_folderStore.find(current);
        const std::string name = folder ? folder->name : std::string();
        m_dialog->show(i18n.tr("folder.remove_game", "Remove from folder"),
                       i18n.tr("folder.remove_game_desc",
                               "Move this software back to the HOME menu.") + "\n" + name,
                       {{i18n.tr("button.cancel", "Cancel"), [] {}, true},
                        {i18n.tr("folder.remove_game", "Remove from folder"),
                         [this, titleId]() { removeTitleFromFolder(titleId); }, true}},
                       0, {});
        focusManager().setFocus(m_dialog.get());
        return;
    }

    if (m_folderStore.all().empty()) {
        m_dialog->show(i18n.tr("folder.no_folder_title", "No folder"),
                       i18n.tr("folder.no_folder", "Create a folder first."),
                       {{i18n.tr("button.ok", "OK"), {}, true}}, 0, {});
        focusManager().setFocus(m_dialog.get());
        return;
    }

    // One button per folder. The dialog scrolls, so a long list stays reachable.
    std::vector<OverlayDialog::ButtonDef> buttons;
    buttons.push_back({i18n.tr("button.cancel", "Cancel"), [] {}, true});
    for (const auto& folder : m_folderStore.all()) {
        const std::uint32_t folderId = folder.id;
        buttons.push_back({folder.name,
                           [this, folderId, titleId]() {
                               assignTitleToFolder(folderId, titleId);
                           }, true});
    }
    m_dialog->show(i18n.tr("folder.choose", "Choose a folder"),
                   i18n.tr("folder.add_game_desc", "Choose a folder for this software.")
                       + "\n" + title,
                   std::move(buttons), 0, {});
    focusManager().setFocus(m_dialog.get());
#else
    (void)titleId;
    (void)title;
#endif
}

void WiiUMenuApp::assignTitleToFolder(std::uint32_t folderId, std::uint64_t titleId) {
    if (!m_folderStore.addTitle(folderId, titleId))
        return;
    if (!saveFoldersOrReport("add to folder"))
        return;
    // The tile has to decode again with the new member list.
    m_folderPreviews.clear();
    if (m_folderPreviewDecode) m_folderPreviewDecode->cancelled.store(true);
    m_folderPreviewDecode.reset();
    m_folderPreviewUploadStage = 0;
    m_folderPreviewDecoded = false;
    // The title leaves the home arrangement: its slot frees up and the folder
    // tile is what represents it from now on.
    for (auto& slot : m_layoutSlots)
        if (slot == titleId)
            slot = 0;
    m_layoutDirty = true;
    saveMenuLayout();
    m_audio.playSfx(Sfx::ConfirmPositive);
    applyDisplayModel(buildRootFolderModel(), folderTitleId(folderId), false);
}

void WiiUMenuApp::removeTitleFromFolder(std::uint64_t titleId) {
    const std::uint32_t folderId = m_folderStore.folderForTitle(titleId);
    if (folderId == 0 || !m_folderStore.removeTitle(folderId, titleId))
        return;
    if (!saveFoldersOrReport("remove from folder"))
        return;
    // The tile has to decode again with the new member list.
    m_folderPreviews.clear();
    if (m_folderPreviewDecode) m_folderPreviewDecode->cancelled.store(true);
    m_folderPreviewDecode.reset();
    m_folderPreviewUploadStage = 0;
    m_folderPreviewDecoded = false;
    m_layoutDirty = true;
    m_audio.playSfx(Sfx::ConfirmPositive);
    if (m_openFolderId == folderId)
        applyDisplayModel(buildOpenFolderModel(m_openFolderId), 0, false);
    else
        applyDisplayModel(buildRootFolderModel(), titleId, false);
}

void WiiUMenuApp::createFolder(int targetSlot) {
    auto& i18n = nxui::I18n::instance();
    requestTextEntry(i18n.tr("folder.create", "Create folder"),
                     i18n.tr("folder.name_guide", "Enter a folder name"),
                     defaultFolderName(), 48, false,
                     [this, targetSlot](const std::string& typed) {
                         finishCreateFolder(targetSlot, typed);
                     });
}

void WiiUMenuApp::finishCreateFolder(int targetSlot, const std::string& typed) {
    auto& i18n = nxui::I18n::instance();
    (void)i18n;
    // An empty field still produces a folder rather than silently doing nothing.
    const std::string name = typed.empty() ? defaultFolderName() : typed;
    DebugLog::log("[folders] create requested slot=%d", targetSlot);
    const std::uint32_t id = m_folderStore.create(name);
    if (id == 0 || !saveFoldersOrReport("create")) return;
    if (targetSlot >= 0 && targetSlot < static_cast<int>(m_layoutSlots.size()) &&
        m_layoutSlots[static_cast<std::size_t>(targetSlot)] == 0) {
        m_layoutSlots[static_cast<std::size_t>(targetSlot)] = folderTitleId(id);
        m_layoutDirty = true;
        saveMenuLayout();
    }
    m_audio.playSfx(Sfx::ConfirmPositive);
    applyDisplayModel(buildRootFolderModel(), folderTitleId(id), true);
}

std::string WiiUMenuApp::widgetTypeLabel(switchu::widgets::WidgetType type) const {
    auto& i18n = nxui::I18n::instance();
    switch (type) {
        case switchu::widgets::WidgetType::Clock:
            return i18n.tr("widget.clock", "Clock");
        case switchu::widgets::WidgetType::RecentlyPlayed:
            return i18n.tr("widget.recently_played", "Recently played");
        case switchu::widgets::WidgetType::RecentPlaytime:
            return i18n.tr("widget.recent_playtime", "Recent playtime");
        case switchu::widgets::WidgetType::RandomScreenshot:
            return i18n.tr("widget.random_screenshot", "Random screenshot");
        case switchu::widgets::WidgetType::ImagePin:
            return i18n.tr("widget.image_pin", "Image pin");
        case switchu::widgets::WidgetType::Batteries:
            return i18n.tr("widget.batteries", "Batteries");
        case switchu::widgets::WidgetType::HomebrewApps:
            return i18n.tr("cards.page_homebrew", "Homebrew");
        case switchu::widgets::WidgetType::SystemApplets:
            return i18n.tr("widget.system_applets", "System");
    }
    return i18n.tr("widget.title", "Widget");
}

std::string WiiUMenuApp::widgetDurationLabel(std::uint64_t seconds) const {
    auto& i18n = nxui::I18n::instance();
    if (seconds == 0)
        return i18n.tr("widget.no_playtime", "No recent playtime");
    const std::uint64_t hours = seconds / 3600;
    const std::uint64_t minutes = (seconds % 3600) / 60;
    if (hours > 0)
        return std::to_string(hours) + " h " + std::to_string(minutes) + " min";
    return std::to_string(std::max<std::uint64_t>(1, minutes)) + " min";
}

void WiiUMenuApp::refreshRecentActivityDuration() {
    const std::uint64_t titleId = m_widgetStore.recentActivity().titleId;
    if (titleId != 0 && !isNativeApplicationId(titleId) && !m_config.isGamePort(titleId)) {
        m_widgetStore.clearRecentActivity();
        m_widgetStore.save();
        return;
    }
    m_widgetStore.updateRecentDuration(
        static_cast<std::int64_t>(std::time(nullptr)));
#ifdef SWITCHU_MENU
    // Read from the play time cache rather than from pdm. This runs while the
    // menu is being created -- the moment the player is waiting through after
    // pressing HOME -- and a pdm query costs about a quarter of a second there,
    // for a total that is stored but never drawn. The cache is filled by the
    // batch that already runs for the most-played view, so the figure arrives
    // on its own; until it does, the wall-clock estimate stands.
    constexpr std::uint64_t kNanosecondsPerSecond = 1000000000ULL;
    const std::uint64_t cached =
        m_config.playtimeOf(m_widgetStore.recentActivity().titleId);
    if (cached != 0)
        m_widgetStore.setTotalSeconds(cached / kNanosecondsPerSecond);
#endif
}

void WiiUMenuApp::ensureRecentWidgetAssets(std::uint64_t titleId) {
    if (titleId == 0 || m_recentWidgetAssetTitleId == titleId ||
        m_appLayoutMode == AppLayoutMode::Xmb || isCarouselLayout() || isListLayout()) return;
    if (m_recentWidgetAssetDecode) {
        const auto decode = m_recentWidgetAssetDecode;
        decode->publicationGate.cancel();
    }
    m_recentWidgetAssetTitleId = titleId;
    const std::string heroPath = SteamGridDbManager::heroPath(titleId);
    const std::string logoPath = SteamGridDbManager::validLogoPath(titleId);
    m_recentWidgetAssetReady.reset();
    m_recentWidgetAssetUploadStage = 0;

    auto state = std::make_shared<RecentWidgetAssetDecodeState>();
    state->titleId = titleId;
    state->bindingGeneration = SteamGridDbManager::currentBindingGeneration(titleId);
    const std::uint64_t bindingGeneration = state->bindingGeneration;
    m_recentWidgetAssetDecode = state;
    // The widget job publishes under the same guard as the
    // Metro job. Its hero (640x360) and logo (384x192) share keys with Metro, so
    // a cancelled decode, or one whose title was rebound while it ran, must not
    // stamp the disk cache -- and with per-staging temporaries it can no longer
    // publish or remove another job's staged bytes either.
    //
    // The widget job uses the shared publication gate. The
    // gate serializes cancel() with commit(): commit takes TitleGuard then the
    // gate mutex, re-checks cancellation and the binding generation, and
    // publishes under both; cancel takes only the gate mutex. Lock order is
    // always TitleGuard then gate mutex; the UI takes only the gate mutex, so no
    // cycle exists. The UI wait is the critical section after the gate mutex:
    // the binding-generation read (metadata mutex), publishSidecar (source
    // stat, cache remove/rename, temporary cleanup on failure) and its report
    // collection. That is the scope of work, not a wall-clock guarantee; publish
    // telemetry runs after the commit section returns, outside both locks.
    const steamgriddb::artwork::CommitSection commitSection =
        [state, titleId, bindingGeneration](
            const steamgriddb::artwork::PublishAction& publish) {
            return state->publicationGate.commit(titleId, bindingGeneration, publish);
        };
    m_recentWidgetAssetFuture = m_threadPool.submit(
        [state, heroPath, logoPath, titleId, commitSection]() {
            const auto started = std::chrono::steady_clock::now();
            std::error_code error;
            if (std::filesystem::is_regular_file(heroPath, error) &&
                !state->publicationGate.cancelled()) {
                state->hero = steamgriddb::artwork::decode(heroPath, 640, 360, true,
                                                           commitSection);
            }
            error.clear();
            if (std::filesystem::is_regular_file(logoPath, error) &&
                !state->publicationGate.cancelled()) {
                state->logo = steamgriddb::artwork::decode(logoPath, 384, 192, false,
                                                           commitSection);
            }
            if (!state->publicationGate.cancelled()) {
                const auto iconData = AppListLoader::loadIconData(titleId);
                if (!state->publicationGate.cancelled())
                    state->icon = IconStreamer::decodeIconData(iconData);
            }
            state->elapsedMs = std::chrono::duration_cast<std::chrono::milliseconds>(
                std::chrono::steady_clock::now() - started).count();
        });
    DebugLog::log("[widget-recent-assets] queued title=0x%016lX",
                  static_cast<unsigned long>(titleId));
}

void WiiUMenuApp::syncRecentWidgetTextures() {
    if (!m_grid) return;
    const bool matches = m_recentWidgetLoadedTitleId != 0 &&
                         m_recentWidgetLoadedTitleId == m_recentWidgetAssetTitleId;
    for (const auto& icon : m_grid->allIcons()) {
        if (!icon || icon->entryKind() != GridEntryKind::Widget)
            continue;
        if (icon->widgetType() != switchu::widgets::WidgetType::RecentlyPlayed &&
            icon->widgetType() != switchu::widgets::WidgetType::RecentPlaytime)
            continue;
        if (icon->widgetGameTitleId() != m_recentWidgetAssetTitleId)
            continue;
        icon->setWidgetGameTextures(
            m_recentWidgetAssetTitleId,
            matches ? m_recentWidgetHero.get() : nullptr,
            matches ? m_recentWidgetLogo.get() : nullptr,
            matches ? m_recentWidgetIcon.get() : nullptr);
    }
}

void WiiUMenuApp::pollRecentWidgetAssets() {
    if (!m_recentWidgetAssetReady && m_recentWidgetAssetFuture.valid() &&
        m_recentWidgetAssetFuture.wait_for(std::chrono::seconds(0)) ==
            std::future_status::ready) {
        try {
            m_recentWidgetAssetFuture.get();
            auto decoded = std::move(m_recentWidgetAssetDecode);
            if (decoded && !decoded->publicationGate.cancelled() &&
                decoded->titleId == m_recentWidgetAssetTitleId) {
                DebugLog::log(
                    "[widget-recent-assets] decoded title=0x%016lX hero=%zu logo=%zu icon=%zu in %ldms",
                    static_cast<unsigned long>(decoded->titleId),
                    decoded->hero.rgba.size(), decoded->logo.rgba.size(),
                    decoded->icon.rgba.size(), static_cast<long>(decoded->elapsedMs));
                m_recentWidgetAssetReady = std::move(decoded);
                m_recentWidgetAssetUploadStage = 0;
            }
        } catch (const std::exception& ex) {
            DebugLog::log("[widget-recent-assets] decode failed: %s", ex.what());
            m_recentWidgetAssetDecode.reset();
        } catch (...) {
            DebugLog::log("[widget-recent-assets] decode failed: unknown exception");
            m_recentWidgetAssetDecode.reset();
        }
    }

    if (!m_recentWidgetAssetReady || m_appLayoutMode == AppLayoutMode::Xmb || isCarouselLayout() || isListLayout())
        return;

    auto& decoded = *m_recentWidgetAssetReady;
    if (m_recentWidgetAssetUploadStage == 0) {
        auto texture = std::make_unique<nxui::Texture>();
        if (!decoded.hero.rgba.empty() && texture->loadFromPixels(
                app().gpu(), app().renderer(), decoded.hero.rgba.data(),
                decoded.hero.width, decoded.hero.height))
            m_recentWidgetHero = std::move(texture);
        else
            m_recentWidgetHero.reset();
        decoded.hero.rgba.clear();
    } else if (m_recentWidgetAssetUploadStage == 1) {
        auto texture = std::make_unique<nxui::Texture>();
        if (!decoded.logo.rgba.empty() && texture->loadFromPixels(
                app().gpu(), app().renderer(), decoded.logo.rgba.data(),
                decoded.logo.width, decoded.logo.height))
            m_recentWidgetLogo = std::move(texture);
        else
            m_recentWidgetLogo.reset();
        decoded.logo.rgba.clear();
    } else if (m_recentWidgetAssetUploadStage == 2) {
        auto texture = std::make_unique<nxui::Texture>();
        if (!decoded.icon.rgba.empty() && texture->loadFromPixels(
                app().gpu(), app().renderer(), decoded.icon.rgba.data(),
                decoded.icon.w, decoded.icon.h))
            m_recentWidgetIcon = std::move(texture);
        else
            m_recentWidgetIcon.reset();
        decoded.icon.rgba.clear();
    }

    m_recentWidgetLoadedTitleId = decoded.titleId;
    ++m_recentWidgetAssetUploadStage;
    syncRecentWidgetTextures();
    if (m_recentWidgetAssetUploadStage >= 3) {
        DebugLog::log("[widget-recent-assets] upload complete title=0x%016lX",
                      static_cast<unsigned long>(decoded.titleId));
        m_recentWidgetAssetReady.reset();
        m_recentWidgetAssetUploadStage = 0;
    }
}

void WiiUMenuApp::ensureGameArtwork(std::uint64_t titleId) {
    if (titleId == 0) return;
    // A decode that keeps throwing keeps its fallback until the
    // bounded backoff allows another attempt. Without this the next frame
    // resubmitted the same title immediately.
    if (!m_gameArtworkBackoff.canRequest(titleId, m_artworkFrame)) return;
    auto it = m_gameArtwork.find(titleId);
    if (it != m_gameArtwork.end()) {
        if (it->second.hero != nullptr) return;
        std::error_code ec;
        if (!std::filesystem::is_regular_file(SteamGridDbManager::heroPath(titleId), ec))
            return;
        m_gameArtwork.erase(it);
    }
    // A decode that was cancelled (its title was invalidated) must not satisfy
    // this request: the ledger remembers it and pollGameArtworkAssets() decodes
    // the title again once the cancelled one has ended.
    switchu::menu::game_art::EnsureState request;
    if (m_gameArtworkDecode) {
        request.decodeActive = true;
        request.decodeTitle = m_gameArtworkDecode->titleId;
        request.decodeCancelled = m_gameArtworkDecode->publicationGate.cancelled();
    }
    if (m_gameArtworkReady) {
        request.readyActive = true;
        request.readyTitle = m_gameArtworkReady->titleId;
    }
    request.queued = std::find(m_gameArtworkDecodeQueue.begin(), m_gameArtworkDecodeQueue.end(),
                               titleId) != m_gameArtworkDecodeQueue.end();
    if (m_gameArtworkRequests.ensure(titleId, request) !=
        switchu::menu::game_art::EnsureAction::Queue)
        return;
    m_gameArtworkDecodeQueue.push_back(titleId);
    startNextGameArtworkDecode();
}

void WiiUMenuApp::startNextGameArtworkDecode() {
    if (m_gameArtworkFuture.valid() || m_gameArtworkDecode || m_gameArtworkReady ||
        m_gameArtworkDecodeQueue.empty())
        return;
    const std::uint64_t titleId = m_gameArtworkDecodeQueue.front();
    m_gameArtworkDecodeQueue.erase(m_gameArtworkDecodeQueue.begin());
    auto state = std::make_shared<GameArtworkDecodeState>();
    state->titleId = titleId;
    state->bindingGeneration = SteamGridDbManager::currentBindingGeneration(titleId);
    m_gameArtworkDecode = state;
    const std::string heroPath = SteamGridDbManager::heroPath(titleId);
    const std::string logoPath = SteamGridDbManager::validLogoPath(titleId);
    const std::string iconPath = SteamGridDbManager::iconPath(titleId);
    // The decoded sidecar is published only while this job is still
    // wanted (not cancelled, generation unchanged) and under the same per-title
    // guard the artwork replacement path holds, so a replacement cannot land
    // between the source-identity check and the rename. A cancelled job's pixels
    // never reach the disk cache.
    //
    // The cancelled check and the publish are serialized by
    // the shared publication gate. commit takes TitleGuard first and the gate
    // mutex second; cancel takes only the gate mutex, and no path takes them in
    // the opposite order. A cancel that returns therefore guarantees this job
    // can no longer publish. The UI wait is the critical section after the gate
    // mutex: the binding-generation read (metadata mutex), publishSidecar
    // (source stat, cache remove/rename, temporary cleanup on failure) and its
    // report collection. That is the scope of work, not a wall-clock guarantee;
    // publish telemetry runs after the commit section returns, outside both
    // locks.
    const steamgriddb::artwork::CommitSection commitSection =
        [state, titleId](const steamgriddb::artwork::PublishAction& publish) {
            return state->publicationGate.commit(titleId, state->bindingGeneration, publish);
        };
    m_gameArtworkFuture = m_threadPool.submit([state, heroPath, logoPath, iconPath, titleId,
                                               commitSection]() {
        const auto started = std::chrono::steady_clock::now();
        std::error_code error;
        if (std::filesystem::is_regular_file(heroPath, error) &&
            !state->publicationGate.cancelled()) {
            state->hero = steamgriddb::artwork::decode(heroPath, 640, 360, true,
                                                       commitSection);
        }
        error.clear();
        if (std::filesystem::is_regular_file(logoPath, error) &&
            !state->publicationGate.cancelled()) {
            state->logo = steamgriddb::artwork::decode(logoPath, 384, 192, false,
                                                       commitSection);
        }
        error.clear();
        if (std::filesystem::is_regular_file(iconPath, error) &&
            !state->publicationGate.cancelled()) {
            state->icon = steamgriddb::artwork::decode(iconPath, 512, 512, true,
                                                       commitSection);
        } else if (!state->publicationGate.cancelled()) {
            const auto iconData = AppListLoader::loadIconData(titleId);
            if (!iconData.empty() && !state->publicationGate.cancelled()) {
                int w = 0, h = 0, ch = 0;
                stbi_uc* raw = stbi_load_from_memory(iconData.data(), (int)iconData.size(), &w, &h, &ch, 4);
                if (raw && w > 0 && h > 0) {
                    state->icon.width = w;
                    state->icon.height = h;
                    state->icon.rgba.assign(raw, raw + static_cast<std::size_t>(w) * h * 4);
                    stbi_image_free(raw);
                }
            }
        }
        state->elapsedMs = std::chrono::duration_cast<std::chrono::milliseconds>(
            std::chrono::steady_clock::now() - started).count();
    });
    DebugLog::log("[game-artwork] queued title=0x%016lX remaining=%zu",
                  static_cast<unsigned long>(titleId),
                  m_gameArtworkDecodeQueue.size());
}

void WiiUMenuApp::syncGameArtworkTextures(std::uint64_t titleId) {
    if (!m_grid) return;
    const auto artwork = m_gameArtwork.find(titleId);
    for (const auto& icon : m_grid->allIcons()) {
        if (!icon || icon->entryKind() != GridEntryKind::Application || icon->titleId() != titleId)
            continue;
        bool isExpanded = (icon->gridSpanColumns() > 1 || icon->gridSpanRows() > 1);
        if (m_appLayoutMode == AppLayoutMode::Metro) {
            auto it = m_config.metroTileSpans.find(titleId);
            if (it != m_config.metroTileSpans.end()) {
                isExpanded = (it->second.first > 1 || it->second.second > 1);
            }
        }
        if (isExpanded) {
            if (artwork != m_gameArtwork.end()) {
                icon->setWideGameTextures(artwork->second.hero.get(),
                                          artwork->second.logo.get(),
                                          artwork->second.icon.get());
            }
        } else {
            icon->setWideGameTextures(nullptr, nullptr, nullptr);
        }
    }
}

void WiiUMenuApp::pollGameArtworkAssets() {
    if (!m_gameArtworkReady && m_gameArtworkFuture.valid() &&
        m_gameArtworkFuture.wait_for(std::chrono::seconds(0)) ==
            std::future_status::ready) {
        try {
            m_gameArtworkFuture.get();
            auto decoded = std::move(m_gameArtworkDecode);
            // The ledger decides the outcome: a cancelled decode never publishes,
            // and a title requested again while it was cancelled is decoded again.
            const auto completion = decoded
                ? m_gameArtworkRequests.finish(decoded->titleId, decoded->publicationGate.cancelled())
                : switchu::menu::game_art::RequestLedger::Completion{};
            if (completion.requeue) {
                DebugLog::log("[game-artwork] requeue tid=%016llX reason=cancelled-in-flight",
                              static_cast<unsigned long long>(decoded->titleId));
                if (std::find(m_gameArtworkDecodeQueue.begin(), m_gameArtworkDecodeQueue.end(),
                              decoded->titleId) == m_gameArtworkDecodeQueue.end())
                    m_gameArtworkDecodeQueue.insert(m_gameArtworkDecodeQueue.begin(),
                                                    decoded->titleId);
            }
            if (completion.publish) {
                DebugLog::log(
                    "[game-artwork] decoded title=0x%016lX hero=%zu logo=%zu icon=%zu in %ldms",
                    static_cast<unsigned long>(decoded->titleId),
                    decoded->hero.rgba.size(), decoded->logo.rgba.size(),
                    decoded->icon.rgba.size(),
                    static_cast<long>(decoded->elapsedMs));
                m_gameArtworkReady = std::move(decoded);
                m_gameArtworkUploadTextures = {};
                m_gameArtworkUploadStage = 0;
            }
        } catch (const std::exception& ex) {
            DebugLog::log("[game-artwork] decode failed: %s", ex.what());
            const std::uint64_t failedTitle =
                m_gameArtworkDecode ? m_gameArtworkDecode->titleId : 0;
            if (m_gameArtworkDecode)
                m_gameArtworkRequests.finish(m_gameArtworkDecode->titleId, true, true);
            m_gameArtworkDecode.reset();
            if (failedTitle != 0) {
                const std::uint64_t retryFrame =
                    m_gameArtworkBackoff.noteFailure(failedTitle, m_artworkFrame);
                DebugLog::log("[game-artwork] backoff tid=%016llX failures=%u retry=%s frame=%llu",
                              static_cast<unsigned long long>(failedTitle),
                              m_gameArtworkBackoff.failures(failedTitle),
                              retryFrame == 0 ? "exhausted" : "scheduled",
                              static_cast<unsigned long long>(retryFrame));
            }
        } catch (...) {
            DebugLog::log("[game-artwork] decode failed: unknown exception");
            const std::uint64_t failedTitle =
                m_gameArtworkDecode ? m_gameArtworkDecode->titleId : 0;
            if (m_gameArtworkDecode)
                m_gameArtworkRequests.finish(m_gameArtworkDecode->titleId, true, true);
            m_gameArtworkDecode.reset();
            if (failedTitle != 0) {
                const std::uint64_t retryFrame =
                    m_gameArtworkBackoff.noteFailure(failedTitle, m_artworkFrame);
                DebugLog::log("[game-artwork] backoff tid=%016llX failures=%u retry=%s frame=%llu",
                              static_cast<unsigned long long>(failedTitle),
                              m_gameArtworkBackoff.failures(failedTitle),
                              retryFrame == 0 ? "exhausted" : "scheduled",
                              static_cast<unsigned long long>(retryFrame));
            }
        }
    }

    // Let recent-widget artwork finish first. This keeps the combined handoff
    // capped to one large texture upload on these frames.
    if (!m_gameArtworkReady) {
        startNextGameArtworkDecode();
        return;
    }
    if (m_recentWidgetAssetReady)
        return;

    auto& decoded = *m_gameArtworkReady;
    constexpr std::uint64_t kTextImageReserve = 4u * 1024u * 1024u;
    if (m_gameArtworkUploadStage == 0) {
        auto texture = std::make_unique<nxui::Texture>();
        if (!decoded.hero.rgba.empty() &&
            app().gpu().imageMemoryAvailable() >
                kTextImageReserve + decoded.hero.rgba.size() &&
            texture->loadFromPixels(
                app().gpu(), app().renderer(), decoded.hero.rgba.data(),
                decoded.hero.width, decoded.hero.height))
            m_gameArtworkUploadTextures.hero = std::move(texture);
        decoded.hero.rgba.clear();
    } else if (m_gameArtworkUploadStage == 1) {
        auto texture = std::make_unique<nxui::Texture>();
        if (!decoded.logo.rgba.empty() &&
            app().gpu().imageMemoryAvailable() >
                kTextImageReserve + decoded.logo.rgba.size() &&
            texture->loadFromPixels(
                app().gpu(), app().renderer(), decoded.logo.rgba.data(),
                decoded.logo.width, decoded.logo.height))
            m_gameArtworkUploadTextures.logo = std::move(texture);
        decoded.logo.rgba.clear();
    } else {
        auto texture = std::make_unique<nxui::Texture>();
        if (!decoded.icon.rgba.empty() &&
            app().gpu().imageMemoryAvailable() >
                kTextImageReserve + decoded.icon.rgba.size() &&
            texture->loadFromPixels(
                app().gpu(), app().renderer(), decoded.icon.rgba.data(),
                decoded.icon.width, decoded.icon.height))
            m_gameArtworkUploadTextures.icon = std::move(texture);
        decoded.icon.rgba.clear();
    }
    ++m_gameArtworkUploadStage;
    if (m_gameArtworkUploadStage >= 3) {
        const std::uint64_t titleId = decoded.titleId;
        m_gameArtwork[titleId] = std::move(m_gameArtworkUploadTextures);
        m_gameArtworkReady.reset();
        m_gameArtworkUploadStage = 0;
        syncGameArtworkTextures(titleId);
        DebugLog::log("[game-artwork] upload complete title=0x%016lX",
                      static_cast<unsigned long>(titleId));
        startNextGameArtworkDecode();
    }
}

bool WiiUMenuApp::saveWidgetsOrReport(const char* operation) {
    if (m_widgetStore.save()) return true;
    DebugLog::log("[widgets] operation failed op=%s",
                  operation ? operation : "unknown");
    m_widgetStore.load();
    auto& i18n = nxui::I18n::instance();
    m_dialogReturnFocus = m_contextMenuReturnFocus;
    m_dialog->show(i18n.tr("widget.error_title", "Widget error"),
                   i18n.tr("widget.save_error", "The widget change could not be saved."),
                   {{i18n.tr("button.ok", "OK"), {}, true}});
    focusManager().setFocus(m_dialog.get());
    return false;
}

bool WiiUMenuApp::canPlaceWidget(int targetSlot,
                                 switchu::widgets::WidgetSize size,
                                 std::uint32_t ignoringWidgetId) const {
    return canPlaceGridItem(targetSlot, size,
        ignoringWidgetId == 0 ? 0 :
            switchu::widgets::widgetTitleId(ignoringWidgetId));
}

bool WiiUMenuApp::canPlaceGridItem(int targetSlot,
                                   switchu::widgets::WidgetSize size,
                                   std::uint64_t ignoringTitleId,
                                   std::uint64_t alsoIgnoringTitleId) const {
    if (targetSlot < 0)
        return false;
    if (targetSlot >= static_cast<int>(m_layoutSlots.size())) {
        const_cast<WiiUMenuApp*>(this)->m_layoutSlots.resize(
            static_cast<size_t>(targetSlot + 1), 0);
        const_cast<WiiUMenuApp*>(this)->m_layoutDirty = true;
    }
    size = isCarouselLayout() ? switchu::widgets::WidgetSize{1, 1} : size;
    const int columns = std::clamp(m_config.gridColumns, 3, 8);
    const int rows = std::clamp(m_config.gridRows, 2, 5);
    const int perPage = columns * rows;
    const int local = targetSlot % perPage;
    const int targetColumn = local % columns;
    const int targetRow = local / columns;
    if (targetColumn + size.columns > columns || targetRow + size.rows > rows)
        return false;

    std::vector<bool> occupied(m_layoutSlots.size(), false);
    for (int index = 0; index < static_cast<int>(m_layoutSlots.size()); ++index) {
        const std::uint64_t value = m_layoutSlots[static_cast<std::size_t>(index)];
        if (value == 0) continue;
        if (value == ignoringTitleId || value == alsoIgnoringTitleId) continue;
        if (index < m_model.count() && m_model.at(index).kind == GridEntryKind::Empty) continue;
        const std::uint32_t widgetId = switchu::widgets::widgetIdFromTitleId(value);
        const auto* widget = widgetId != 0 ? m_widgetStore.find(widgetId) : nullptr;
        if (isCarouselLayout()) {
            occupied[static_cast<std::size_t>(index)] = true;
            continue;
        }
        const auto widgetSize = widget
            ? switchu::widgets::validatedSize(
                widget->type, widget->size, AppLayoutMode::Grid)
            : gameGridSize(value, AppLayoutMode::Grid);
        const int widgetLocal = index % perPage;
        const int widgetColumn = widgetLocal % columns;
        const int widgetRow = widgetLocal / columns;
        if (widgetColumn + widgetSize.columns > columns ||
            widgetRow + widgetSize.rows > rows) {
            occupied[static_cast<std::size_t>(index)] = true;
            continue;
        }
        for (int dy = 0; dy < widgetSize.rows; ++dy) {
            for (int dx = 0; dx < widgetSize.columns; ++dx) {
                const int cell = index + dy * columns + dx;
                if (cell < static_cast<int>(occupied.size()))
                    occupied[static_cast<std::size_t>(cell)] = true;
            }
        }
    }

    for (int dy = 0; dy < size.rows; ++dy) {
        for (int dx = 0; dx < size.columns; ++dx) {
            const int cell = targetSlot + dy * columns + dx;
            if (cell >= static_cast<int>(occupied.size()) ||
                occupied[static_cast<std::size_t>(cell)])
                return false;
        }
    }
    return true;
}

// A 2x1 or larger tile stores its id in its anchor cell only; every other cell
// it covers stays 0, which is also what an empty cell holds. Placing a new
// entry by looking for the first 0 therefore dropped it inside a widget's own
// footprint. normalizeWidgetPlacements() then found that widget no longer fit
// where it was, moved it to the first free cell anywhere in the layout, and set
// m_layoutDirty -- so the arrangement was rewritten to disk. Creating a folder
// or filing a game into one is enough to start it, and each rebuild evicted
// another tile: a home screen with four 2x1 widgets across the top two rows
// came back with two of them on page three.
std::vector<bool> WiiUMenuApp::layoutSpanCoverage(
    const std::vector<std::uint64_t>& slots) const {
    const int columns = std::clamp(m_config.gridColumns, 3, 8);
    std::vector<bool> covered(slots.size(), false);
    for (std::size_t index = 0; index < slots.size(); ++index) {
        const std::uint64_t titleId = slots[index];
        if (titleId == 0)
            continue;
        switchu::widgets::WidgetSize size{1, 1};
        if (const auto* widget = m_widgetStore.find(
                switchu::widgets::widgetIdFromTitleId(titleId))) {
            if (switchu::widgets::supportedSizes(widget->type,
                                                 AppLayoutMode::Grid).empty())
                continue;
            size = switchu::widgets::validatedSize(widget->type, widget->size,
                                                   AppLayoutMode::Grid);
        } else {
            const bool isGame = std::any_of(
                m_allApps.begin(), m_allApps.end(),
                [titleId](const AppEntry& app) { return app.titleId == titleId; });
            if (!isGame)
                continue;
            size = gameGridSize(titleId, AppLayoutMode::Grid);
        }
        if (size.columns <= 1 && size.rows <= 1)
            continue;
        // The saved layout is always the grid arrangement, so spans are
        // measured against AppLayoutMode::Grid even while the dynamic line
        // view, where everything is 1x1, is the one on screen.
        for (int dy = 0; dy < size.rows; ++dy) {
            for (int dx = 0; dx < size.columns; ++dx) {
                if (dy == 0 && dx == 0)
                    continue;
                const std::size_t cell =
                    index + static_cast<std::size_t>(dy * columns + dx);
                if (cell < covered.size())
                    covered[cell] = true;
            }
        }
    }
    return covered;
}

void WiiUMenuApp::claimFreeLayoutSlot(std::vector<std::uint64_t>& slots,
                                      std::vector<bool>& covered,
                                      std::uint64_t titleId) const {
    for (std::size_t index = 0; index < slots.size(); ++index) {
        if (slots[index] != 0 || covered[index])
            continue;
        slots[index] = titleId;
        return;
    }
    slots.push_back(titleId);
    covered.push_back(false);
}

void WiiUMenuApp::normalizeWidgetPlacements() {
    if (m_layoutSlots.empty()) return;
    const int columns = std::clamp(m_config.gridColumns, 3, 8);
    const int rows = std::clamp(m_config.gridRows, 2, 5);
    const int perPage = std::max(1, columns * rows);

    struct Placement {
        std::uint64_t titleId = 0;
        int anchor = -1;
        switchu::widgets::WidgetSize size;
    };
    std::vector<Placement> placements;
    for (int index = 0; index < static_cast<int>(m_layoutSlots.size()); ++index) {
        const std::uint64_t titleId = m_layoutSlots[static_cast<std::size_t>(index)];
        const auto* widget = m_widgetStore.find(
            switchu::widgets::widgetIdFromTitleId(titleId));
        switchu::widgets::WidgetSize size{1, 1};
        if (widget) {
            const auto sizes = switchu::widgets::supportedSizes(
                widget->type, AppLayoutMode::Grid);
            if (sizes.empty()) continue;
            size = switchu::widgets::validatedSize(
                widget->type, widget->size, AppLayoutMode::Grid);
        } else {
            const bool isGame = std::any_of(m_allApps.begin(), m_allApps.end(),
                [titleId](const AppEntry& app) { return app.titleId == titleId; });
            if (!isGame) continue;
            size = gameGridSize(titleId, AppLayoutMode::Grid);
        }
        if (size.columns > 1 || size.rows > 1)
            placements.push_back({titleId, index, size});
    }
    if (placements.empty()) return;

    std::vector<bool> reserved(m_layoutSlots.size(), false);
    for (int index = 0; index < static_cast<int>(m_layoutSlots.size()); ++index) {
        const std::uint64_t titleId = m_layoutSlots[static_cast<std::size_t>(index)];
        reserved[static_cast<std::size_t>(index)] = titleId != 0;
        if (const auto* widget = m_widgetStore.find(
                switchu::widgets::widgetIdFromTitleId(titleId));
            widget && switchu::widgets::supportedSizes(
                widget->type, AppLayoutMode::Grid).empty())
            reserved[static_cast<std::size_t>(index)] = false;
    }
    std::vector<bool> occupied(m_layoutSlots.size(), false);

    auto fits = [&](int anchor, switchu::widgets::WidgetSize size) {
        if (anchor < 0 || anchor >= static_cast<int>(m_layoutSlots.size()))
            return false;
        const int local = anchor % perPage;
        const int column = local % columns;
        const int row = local / columns;
        if (column + size.columns > columns || row + size.rows > rows)
            return false;
        for (int dy = 0; dy < size.rows; ++dy) {
            for (int dx = 0; dx < size.columns; ++dx) {
                const int cell = anchor + dy * columns + dx;
                if (cell >= static_cast<int>(reserved.size()) ||
                    reserved[static_cast<std::size_t>(cell)] ||
                    occupied[static_cast<std::size_t>(cell)])
                    return false;
            }
        }
        return true;
    };
    auto occupy = [&](int anchor, switchu::widgets::WidgetSize size) {
        for (int dy = 0; dy < size.rows; ++dy)
            for (int dx = 0; dx < size.columns; ++dx)
                occupied[static_cast<std::size_t>(anchor + dy * columns + dx)] = true;
    };

    for (const auto& placement : placements) {
        reserved[static_cast<std::size_t>(placement.anchor)] = false;
        int target = fits(placement.anchor, placement.size) ? placement.anchor : -1;
        if (target < 0) {
            for (int candidate = 0;
                 candidate < static_cast<int>(m_layoutSlots.size()); ++candidate) {
                if (fits(candidate, placement.size)) {
                    target = candidate;
                    break;
                }
            }
        }
        if (target < 0) {
            const std::size_t oldSize = m_layoutSlots.size();
            m_layoutSlots.resize(oldSize + static_cast<std::size_t>(perPage), 0);
            reserved.resize(m_layoutSlots.size(), false);
            occupied.resize(m_layoutSlots.size(), false);
            for (int candidate = static_cast<int>(oldSize);
                 candidate < static_cast<int>(m_layoutSlots.size()); ++candidate) {
                if (fits(candidate, placement.size)) {
                    target = candidate;
                    break;
                }
            }
        }
        if (target < 0) {
            reserved[static_cast<std::size_t>(placement.anchor)] = true;
            continue;
        }
        if (target != placement.anchor) {
            m_layoutSlots[static_cast<std::size_t>(placement.anchor)] = 0;
            m_layoutSlots[static_cast<std::size_t>(target)] = placement.titleId;
            m_layoutDirty = true;
        }
        reserved[static_cast<std::size_t>(target)] = true;
        occupy(target, placement.size);
    }
}

std::string WiiUMenuApp::resolveWidgetAssetRef(const std::string& assetRef) const {
    if (assetRef.empty() || assetRef.find("..") != std::string::npos ||
        assetRef.find('\\') != std::string::npos)
        return {};
    if (assetRef.rfind("widget:", 0) == 0) {
        const std::string relative = assetRef.substr(7);
        return relative.empty() ? std::string()
            : std::string(switchu::widgets::WidgetStore::kAssetRoot) + "/" + relative;
    }
    if (assetRef.rfind("theme:", 0) == 0) {
        const std::string relative = assetRef.substr(6);
        if (relative.empty() || m_effectivePreset.installPath.empty()) return {};
        return m_effectivePreset.installPath + "/" + relative;
    }
    return {};
}

std::string WiiUMenuApp::folderPreviewSignature(
    const switchu::folders::Folder& folder) const {
    std::string signature;
    signature.reserve(folder.titleIds.size() * 17);
    std::size_t count = 0;
    for (std::uint64_t titleId : folder.titleIds) {
        if (titleId == 0)
            continue;
        char buffer[18]{};
        std::snprintf(buffer, sizeof(buffer), "%016llX:",
                      static_cast<unsigned long long>(titleId));
        signature += buffer;
        if (++count >= 9)
            break;
    }
    return signature;
}

// One folder is decoded at a time and its icons are uploaded one per frame, for
// the same reason the icon streamer does: a burst of uploads inside one frame is
// what the GPU budget here cannot absorb.
void WiiUMenuApp::syncFolderPreviews() {
#ifdef SWITCHU_MENU
    if (!m_grid)
        return;

    // Finished decode: take the pixels and upload them a texture at a time.
    // get() invalidates the future, so readiness is remembered in a flag; testing
    // valid() again on the next frame was false and the upload stopped dead after
    // the first icon, which is why a folder of three games drew one large one.
    if (m_folderPreviewDecode && !m_folderPreviewDecoded &&
        m_folderPreviewFuture.valid() &&
        m_folderPreviewFuture.wait_for(std::chrono::seconds(0)) ==
            std::future_status::ready) {
        try {
            m_folderPreviewFuture.get();
            m_folderPreviewDecoded = true;
        } catch (...) {
            m_folderPreviewDecode.reset();
        }
    }
    if (m_folderPreviewDecoded) {
        if (m_folderPreviewDecode && !m_folderPreviewDecode->cancelled.load()) {
            auto& decode = *m_folderPreviewDecode;
            auto& assets = m_folderPreviews[decode.folderId];
            if (m_folderPreviewUploadStage == 0) {
                assets.signature = decode.signature;
                assets.textures.clear();
                // Every icon drops its borrowed pointers before the old set is
                // released, so nothing can render a freed texture.
                for (const auto& icon : m_grid->allIcons())
                    if (icon && icon->entryKind() == GridEntryKind::Folder)
                        icon->setFolderPreview({});
            }
            if (m_folderPreviewUploadStage < decode.icons.size()) {
                auto& source = decode.icons[m_folderPreviewUploadStage];
                auto texture = std::make_unique<nxui::Texture>();
                if (!source.rgba.empty() &&
                    texture->loadFromPixels(app().gpu(), app().renderer(),
                                            source.rgba.data(), source.w, source.h))
                    assets.textures.push_back(std::move(texture));
                else
                    assets.textures.push_back(nullptr);
                source.rgba.clear();
                ++m_folderPreviewUploadStage;
            } else {
                DebugLog::log("[folder-preview] folder=%u icons=%zu",
                              decode.folderId, assets.textures.size());
                m_folderPreviewDecode.reset();
                m_folderPreviewUploadStage = 0;
                m_folderPreviewDecoded = false;
            }
        } else {
            m_folderPreviewDecode.reset();
            m_folderPreviewUploadStage = 0;
            m_folderPreviewDecoded = false;
        }
    }

    // Hand the current textures to the tiles, and find one that still needs a
    // decode. Only folders on screen are worth the work.
    std::uint32_t wanted = 0;
    std::string wantedSignature;
    for (const auto& icon : m_grid->allIcons()) {
        if (!icon || icon->entryKind() != GridEntryKind::Folder)
            continue;
        const std::uint32_t folderId =
            static_cast<std::uint32_t>(icon->titleId() - kFolderTitleIdPrefix);
        const auto* folder = m_folderStore.find(folderId);
        if (!folder)
            continue;
        const std::string signature = folderPreviewSignature(*folder);
        const auto found = m_folderPreviews.find(folderId);
        if (found != m_folderPreviews.end() && found->second.signature == signature) {
            std::vector<nxui::Texture*> textures;
            textures.reserve(found->second.textures.size());
            for (const auto& texture : found->second.textures)
                textures.push_back(texture.get());
            icon->setFolderPreview(std::move(textures));
            continue;
        }
        icon->setFolderPreview({});
        if (wanted == 0 && !signature.empty()) {
            wanted = folderId;
            wantedSignature = signature;
        }
    }

    if (wanted == 0 || m_folderPreviewDecode)
        return;

    const auto* folder = m_folderStore.find(wanted);
    if (!folder)
        return;
    std::vector<std::uint64_t> members;
    for (std::uint64_t titleId : folder->titleIds) {
        if (titleId == 0)
            continue;
        members.push_back(titleId);
        if (members.size() >= 9)
            break;
    }
    if (members.empty())
        return;

    auto decode = std::make_shared<FolderPreviewDecode>();
    decode->folderId = wanted;
    decode->signature = wantedSignature;
    m_folderPreviewDecode = decode;
    m_folderPreviewUploadStage = 0;
    m_folderPreviewDecoded = false;
    m_folderPreviewFuture = m_threadPool.submit([decode, members]() {
        decode->icons.reserve(members.size());
        for (std::uint64_t titleId : members) {
            if (decode->cancelled.load())
                return;
            decode->icons.push_back(
                IconStreamer::decodeIconData(AppListLoader::loadIconData(titleId)));
        }
    });
#endif
}

// Widget tiles are built once per model rebuild, so the values that move while
// the menu is open have to be pushed in every frame.
void WiiUMenuApp::syncWidgetIconContent() {
    if (!m_grid || m_appLayoutMode == AppLayoutMode::Xmb || isCarouselLayout() || isListLayout())
        return;
    const auto& recent = m_widgetStore.recentActivity();
    if (recent.titleId != 0)
        ensureRecentWidgetAssets(recent.titleId);
    for (const auto& icon : m_grid->allIcons()) {
        if (!icon || icon->entryKind() != GridEntryKind::Widget)
            continue;
        icon->setConsoleBattery(m_consoleBatteryPercent, m_consoleBatteryCharging);
        // The playtime tile draws the game icon in the same way the
        // recently-played one does, and it was never fed, so its icon slot stayed
        // an empty rounded rectangle.
        const auto kind = icon->widgetType();
        if (kind == switchu::widgets::WidgetType::RecentlyPlayed ||
            kind == switchu::widgets::WidgetType::RecentPlaytime) {
            icon->setWidgetGameTextures(m_recentWidgetLoadedTitleId,
                                        m_recentWidgetHero.get(),
                                        m_recentWidgetLogo.get(),
                                        m_recentWidgetIcon.get());
        }
    }
}

void WiiUMenuApp::syncWidgetPageAssets() {
    if (!m_grid || m_grid->allIcons().empty()) return;

    const auto& icons = m_grid->allIcons();
    m_widgetAssetCurrentScratch.assign(icons.size(), 0);
    m_widgetAssetKeepScratch.assign(icons.size(), 0);
    auto& current = m_widgetAssetCurrentScratch;
    auto& keep = m_widgetAssetKeepScratch;
    const bool dynamicLine = isCarouselLayout();
    const bool isMetro = (m_appLayoutMode == AppLayoutMode::Metro);
    const int page = dynamicLine
        ? std::max(0, m_grid->focusedGlobalIndex())
        : m_grid->currentPage();
    const bool pageChanged = page != m_widgetAssetPage;
    const bool sliding = m_grid->isTransitioning();
    const bool transitionEnded = m_widgetAssetsWereSliding && !sliding;
    m_widgetAssetPage = page;
    m_widgetAssetsWereSliding = sliding;

    if (isMetro) {
        const float scrollY = m_grid->metroScrollY();
        for (const auto& t : m_grid->metroTiles()) {
            if (t.itemIndex < 6) continue;
            const int iconIndex = t.itemIndex - 6;
            if (iconIndex < 0 || iconIndex >= static_cast<int>(icons.size())) continue;
            const float drawY = t.y - scrollY;
            const bool visibleNow = (drawY + t.h >= IconGrid::kMetroWallTop - 40.f &&
                                     drawY <= IconGrid::kMetroWallBot + 40.f);
            const bool keepNearby = (drawY + t.h >= IconGrid::kMetroWallTop - 600.f &&
                                     drawY <= IconGrid::kMetroWallBot + 600.f);
            if (visibleNow) {
                current[static_cast<std::size_t>(iconIndex)] = true;
                keep[static_cast<std::size_t>(iconIndex)] = true;
            } else if (keepNearby) {
                keep[static_cast<std::size_t>(iconIndex)] = true;
            }
        }
    } else if (dynamicLine) {
        // The visible row wraps: index zero is next to the last icon. Keep the
        // same five-neighbour window on each side across that seam as well.
        const int count = static_cast<int>(icons.size());
        for (int distance = -5; distance <= 5; ++distance) {
            const int index = (page + distance + count) % count;
            keep[static_cast<std::size_t>(index)] = true;
            current[static_cast<std::size_t>(index)] = true;
        }
    } else {
        const int perPage = std::max(1, m_grid->iconsPerPage());
        const int totalPages = std::max(1, m_grid->totalPages());
        const auto markPage = [&](int wantedPage, bool visibleNow) {
            if (wantedPage < 0 || wantedPage >= totalPages) return;
            const int begin = wantedPage * perPage;
            const int end = std::min(begin + perPage,
                                     static_cast<int>(icons.size()));
            for (int i = begin; i < end; ++i) {
                keep[static_cast<std::size_t>(i)] = true;
                if (visibleNow)
                    current[static_cast<std::size_t>(i)] = true;
            }
        };
        markPage(page, true);
        // Adjacent pages are warmed progressively while idle. Normal page
        // changes therefore never decode a GIF in the middle of the slide.
        markPage(page - 1, false);
        markPage(page + 1, false);
    }

    // Each wide game card owns a 640x360 hero and a 384x192 logo. Loading
    // those textures while constructing the complete grid made their lifetime
    // global and exhausted the 32 MiB Deko image budget. Keep only the page
    // being rendered (plus the outgoing page during a slide) resident.
    std::unordered_set<std::uint64_t> currentGameArtwork;
    std::unordered_set<std::uint64_t> retainedGameArtwork;
    for (std::size_t i = 0; i < icons.size(); ++i) {
        const auto* icon = icons[i].get();
        if (!icon || icon->entryKind() != GridEntryKind::Application)
            continue;
        bool isExpanded = (icon->gridSpanColumns() > 1 || icon->gridSpanRows() > 1);
        if (isMetro) {
            auto it = m_config.metroTileSpans.find(icon->titleId());
            if (it != m_config.metroTileSpans.end()) {
                isExpanded = (it->second.first > 1 || it->second.second > 1);
            }
        }
        if (!isExpanded)
            continue;
        if (current[i]) {
            currentGameArtwork.insert(icon->titleId());
            retainedGameArtwork.insert(icon->titleId());
        } else if ((sliding || isMetro) && keep[i]) {
            retainedGameArtwork.insert(icon->titleId());
        }
        if (icon == m_editSourceIcon)
            retainedGameArtwork.insert(icon->titleId());
    }

    m_gameArtworkDecodeQueue.erase(
        std::remove_if(m_gameArtworkDecodeQueue.begin(), m_gameArtworkDecodeQueue.end(),
            [&currentGameArtwork](std::uint64_t titleId) {
                return !currentGameArtwork.count(titleId);
            }),
        m_gameArtworkDecodeQueue.end());
    if (m_gameArtworkDecode &&
        !currentGameArtwork.count(m_gameArtworkDecode->titleId)) {
        const auto decode = m_gameArtworkDecode;
        const bool wasCancelled = decode->publicationGate.cancel();
        if (!wasCancelled) {
            DebugLog::log("[game-artwork] cancelled tid=%016llX",
                          static_cast<unsigned long long>(decode->titleId));
        }
    }
    // A title that left the page is no longer wanted: drop its deferred request
    // and its retry budget, so the backoff state stays bounded by the page.
    m_gameArtworkRequests.retain([&currentGameArtwork](std::uint64_t titleId) {
        return currentGameArtwork.count(titleId) != 0;
    });
    m_gameArtworkBackoff.retain([&currentGameArtwork](std::uint64_t titleId) {
        return currentGameArtwork.count(titleId) != 0;
    });
    if (m_gameArtworkReady &&
        !currentGameArtwork.count(m_gameArtworkReady->titleId)) {
        m_gameArtworkReady.reset();
        m_gameArtworkUploadTextures = {};
        m_gameArtworkUploadStage = 0;
    }

    std::vector<std::uint64_t> releaseGameArtwork;
    for (const auto& entry : m_gameArtwork) {
        if (!retainedGameArtwork.count(entry.first))
            releaseGameArtwork.push_back(entry.first);
    }
    if (!releaseGameArtwork.empty()) {
        for (const auto& icon : icons) {
            if (icon && std::find(releaseGameArtwork.begin(),
                                  releaseGameArtwork.end(), icon->titleId()) !=
                            releaseGameArtwork.end())
                icon->setWideGameTextures(nullptr, nullptr, nullptr);
        }
        app().gpu().waitIdle();
        for (const std::uint64_t titleId : releaseGameArtwork)
            m_gameArtwork.erase(titleId);
#ifdef NXUI_BACKEND_DEKO3D
        app().renderer().reclaimReleasedTextureSlotsAfterIdle();
#endif
        DebugLog::log("[game-artwork] released=%zu page=%d gpu=%llu/%llu",
                      releaseGameArtwork.size(), page,
                      static_cast<unsigned long long>(app().gpu().imageMemoryUsed()),
                      static_cast<unsigned long long>(app().gpu().imageMemoryBudget()));
    }
    for (std::size_t i = 0; i < icons.size(); ++i) {
        auto* icon = icons[i].get();
        if (!icon || !current[i] ||
            icon->entryKind() != GridEntryKind::Application)
            continue;
        bool isExpanded = (icon->gridSpanColumns() > 1 || icon->gridSpanRows() > 1);
        if (isMetro) {
            auto it = m_config.metroTileSpans.find(icon->titleId());
            if (it != m_config.metroTileSpans.end()) {
                isExpanded = (it->second.first > 1 || it->second.second > 1);
            }
        }
        if (!isExpanded)
            continue;
        const auto artwork = m_gameArtwork.find(icon->titleId());
        if (artwork != m_gameArtwork.end())
            icon->setWideGameTextures(artwork->second.hero.get(),
                                      artwork->second.logo.get(),
                                      artwork->second.icon.get());
        else
            ensureGameArtwork(icon->titleId());
    }

    if (pageChanged || transitionEnded) {
        for (std::size_t i = 0; i < icons.size(); ++i) {
            if (current[i] && icons[i])
                icons[i]->allowWidgetImageAssetRetry();
        }
    }

    // Decoding is performed by the worker pool. Keep the Deko side deliberately
    // small: at most two finished frames are uploaded per UI frame.
    int animationUploads = 0;
    for (const auto& icon : icons) {
        if (!icon || !icon->isWidgetImageAssetLoading()) continue;
        if (animationUploads >= 2) break;
        if (icon->pollWidgetImageAssetLoad(app().gpu(), app().renderer()))
            ++animationUploads;
    }

    bool currentNeedsMemory = false;
    for (std::size_t i = 0; i < icons.size(); ++i) {
        const auto* icon = icons[i].get();
        if (current[i] && icon && icon->hasWidgetImageAsset() &&
            !icon->isWidgetImageAssetLoaded() &&
            !icon->widgetImageAssetLoadAttempted()) {
            currentNeedsMemory = true;
            break;
        }
    }

    // Do not release the outgoing page until its last transition frame has
    // completed. Destruction of Deko image memory also requires the queue to
    // be idle because the preceding frame may still reference it.
    std::vector<GlossyIcon*> release;
    constexpr std::uint64_t kCurrentPageReserve = 12u * 1024u * 1024u;
    const bool reclaimPrefetchForCurrent = !sliding && currentNeedsMemory &&
        app().gpu().imageMemoryAvailable() < kCurrentPageReserve;
    if (!sliding) {
        for (std::size_t i = 0; i < icons.size(); ++i) {
            auto* icon = icons[i].get();
            const bool retainedForSmoothPaging = keep[i] &&
                !(reclaimPrefetchForCurrent && !current[i]);
            if (!icon || retainedForSmoothPaging || icon == m_editSourceIcon ||
                !icon->hasWidgetImageAsset() ||
                (!icon->isWidgetImageAssetLoaded() &&
                 !icon->isWidgetImageAssetLoading()))
                continue;
            release.push_back(icon);
        }
    }
    if (!release.empty()) {
        const bool releasesGpuMemory = std::any_of(
            release.begin(), release.end(),
            [](const GlossyIcon* icon) {
                return icon && icon->isWidgetImageAssetLoaded();
            });
        if (releasesGpuMemory)
            app().gpu().waitIdle();
        bool released = false;
        for (auto* icon : release)
            released = icon->unloadWidgetImageAsset() || released;
#ifdef NXUI_BACKEND_DEKO3D
        if (released)
            app().renderer().reclaimReleasedTextureSlotsAfterIdle();
#endif
        DebugLog::log("[widget-assets] released=%zu page=%d gpu=%llu/%llu",
                      release.size(), page,
                      static_cast<unsigned long long>(app().gpu().imageMemoryUsed()),
                      static_cast<unsigned long long>(app().gpu().imageMemoryBudget()));
    }

    // Visible assets have priority and are all attempted before rendering.
    // A failure is remembered until the page changes, preventing an expensive
    // GIF decode loop when the fixed GPU budget is genuinely exhausted.
    for (std::size_t i = 0; i < icons.size(); ++i) {
        auto* icon = icons[i].get();
        if (!current[i] || !icon || !icon->hasWidgetImageAsset() ||
            icon->isWidgetImageAssetLoaded() ||
            icon->widgetImageAssetLoadAttempted())
            continue;
        icon->startWidgetImageAssetLoad(
            m_threadPool, app().gpu(), app().renderer());
    }

    if (sliding) return;

    // Decode at most one off-screen asset per frame. Keep enough space for
    // text and for a reasonably-sized current-page animation; prefetching is
    // opportunistic and must never starve the UI itself.
    constexpr std::uint64_t kPrefetchReserve = 8u * 1024u * 1024u;
    if (app().gpu().imageMemoryAvailable() <= kPrefetchReserve) return;
    for (std::size_t i = 0; i < icons.size(); ++i) {
        auto* icon = icons[i].get();
        if (!keep[i] || current[i] || !icon ||
            !icon->hasWidgetImageAsset() || icon->isWidgetImageAssetLoaded() ||
            icon->widgetImageAssetLoadAttempted())
            continue;
        icon->startWidgetImageAssetLoad(
            m_threadPool, app().gpu(), app().renderer());
        break;
    }
}

std::vector<std::pair<std::string, std::string>>
WiiUMenuApp::listWidgetAssets(bool screenshotsOnly) const {
    std::vector<std::pair<std::string, std::string>> result;
    std::unordered_set<std::string> seen;
    auto supported = [](std::string extension) {
        std::transform(extension.begin(), extension.end(), extension.begin(),
            [](unsigned char ch) { return static_cast<char>(std::tolower(ch)); });
        return extension == ".png" || extension == ".jpg" || extension == ".jpeg"
            || extension == ".webp" || extension == ".gif";
    };
    auto scan = [&](const std::string& root, const std::string& referencePrefix,
                    const std::string& relativeBase) {
        std::error_code ec;
        if (root.empty() || !std::filesystem::is_directory(root, ec)) return;
        std::filesystem::recursive_directory_iterator iterator(
            root, std::filesystem::directory_options::skip_permission_denied, ec);
        const std::filesystem::recursive_directory_iterator end;
        for (; !ec && iterator != end && result.size() < 64; iterator.increment(ec)) {
            if (!iterator->is_regular_file(ec) || !supported(iterator->path().extension().string()))
                continue;
            std::string relative = iterator->path().string().substr(root.size());
            while (!relative.empty() && relative.front() == '/') relative.erase(relative.begin());
            if (relative.empty()) continue;
            std::string stored = referencePrefix + relativeBase + relative;
            if (!seen.insert(stored).second) continue;
            result.emplace_back(iterator->path().filename().string(), std::move(stored));
        }
    };

    const std::string widgetRoot = switchu::widgets::WidgetStore::kAssetRoot;
    if (screenshotsOnly) {
        scan(widgetRoot + "/screenshots", "widget:", "screenshots/");
    } else {
        scan(widgetRoot, "widget:", "");
    }
    if (!m_effectivePreset.installPath.empty()) {
        const std::string& themeRoot = m_effectivePreset.installPath;
        if (screenshotsOnly) {
            scan(themeRoot + "/widgets/screenshots", "theme:", "widgets/screenshots/");
            scan(themeRoot + "/screenshots", "theme:", "screenshots/");
        } else {
            scan(themeRoot + "/widgets", "theme:", "widgets/");
            scan(themeRoot + "/assets/widgets", "theme:", "assets/widgets/");
        }
    }
    std::sort(result.begin(), result.end(), [](const auto& left, const auto& right) {
        return left.first < right.first;
    });
    return result;
}

std::string WiiUMenuApp::randomScreenshotPath(std::uint32_t widgetId) const {
    const auto assets = listWidgetAssets(true);
    if (assets.empty()) return {};
    const std::uint64_t bucket = static_cast<std::uint64_t>(std::time(nullptr)) / 60u;
    const std::size_t index = static_cast<std::size_t>(
        (bucket * 11400714819323198485ull + widgetId) % assets.size());
    return resolveWidgetAssetRef(assets[index].second);
}

void WiiUMenuApp::showAddContextMenu(int targetSlot, const nxui::Rect& anchor) {
    if (!m_contextMenu || m_openFolderId != 0) return;
    auto& i18n = nxui::I18n::instance();
    if (!m_contextMenu->isActive())
        m_contextMenuReturnFocus = focusManager().current();
    m_contextMenu->show(anchor, i18n.tr("add.title", "Add"), {
        {i18n.tr("folder.create", "Create new folder"),
         [this, targetSlot]() {
             m_contextMenu->hide();
             createFolder(targetSlot);
         }},
        {i18n.tr("widget.create", "Create new widget"),
         [this, targetSlot, anchor]() { showWidgetTypeMenu(targetSlot, anchor); }},
    });
    m_audio.playSfx(Sfx::ModalShow);
    focusManager().setFocus(m_contextMenu.get());
}

void WiiUMenuApp::showWidgetTypeMenu(int targetSlot, const nxui::Rect& anchor) {
    auto& i18n = nxui::I18n::instance();
    std::vector<ContextMenu::Item> items;
    for (auto type : {switchu::widgets::WidgetType::Clock,
                      switchu::widgets::WidgetType::RecentlyPlayed,
                      switchu::widgets::WidgetType::RecentPlaytime,
                      switchu::widgets::WidgetType::ImagePin,
                      switchu::widgets::WidgetType::Batteries,
                      switchu::widgets::WidgetType::HomebrewApps,
                      switchu::widgets::WidgetType::SystemApplets}) {
        if (switchu::widgets::supportedSizes(type, m_appLayoutMode).empty())
            continue;
        items.push_back({widgetTypeLabel(type),
            [this, targetSlot, anchor, type]() {
                showWidgetSizeMenu(targetSlot, anchor, type);
            }});
    }
    m_contextMenu->show(anchor, i18n.tr("widget.choose_type", "Choose widget"),
                        std::move(items), 0,
                        [this, targetSlot, anchor]() {
                            showAddContextMenu(targetSlot, anchor);
                        });
    focusManager().setFocus(m_contextMenu.get());
}

void WiiUMenuApp::showWidgetSizeMenu(int targetSlot, const nxui::Rect& anchor,
                                     switchu::widgets::WidgetType type) {
    auto& i18n = nxui::I18n::instance();
    std::vector<ContextMenu::Item> items;
    for (const auto size : switchu::widgets::supportedSizes(type, m_appLayoutMode)) {
        const bool available = canPlaceWidget(targetSlot, size);
        const std::string label = std::to_string(size.columns) + "x"
            + std::to_string(size.rows)
            + (available ? std::string() : " - " + i18n.tr("widget.no_space", "No space"));
        items.push_back({label, [this, targetSlot, anchor, type, size]() {
            if (type == switchu::widgets::WidgetType::ImagePin)
                showWidgetAssetMenu(targetSlot, anchor, type, size);
            else
                createWidget(targetSlot, type, size);
        }, available});
    }
    m_contextMenu->show(anchor, i18n.tr("widget.choose_size", "Choose size"),
                        std::move(items), 0,
                        [this, targetSlot, anchor]() {
                            showWidgetTypeMenu(targetSlot, anchor);
                        });
    focusManager().setFocus(m_contextMenu.get());
}

void WiiUMenuApp::showWidgetAssetMenu(int targetSlot, const nxui::Rect& anchor,
                                      switchu::widgets::WidgetType type,
                                      switchu::widgets::WidgetSize size) {
    auto assets = listWidgetAssets(false);
    auto& i18n = nxui::I18n::instance();
    std::vector<ContextMenu::Item> items;
    items.reserve(assets.size() + 1);
    items.push_back({"Search SteamGridDB...", [this, targetSlot, anchor, size]() {
        if (m_contextMenu) m_contextMenu->hide(false);
        requestTextEntry("Search SteamGridDB", "Image Pin", "", 128, false,
                         [this, targetSlot, anchor, size](const std::string& query) {
            if (!query.empty())
                openImagePinSteamGridDbPicker(targetSlot, anchor, size, query);
            else
                showWidgetAssetMenu(targetSlot, anchor,
                                    switchu::widgets::WidgetType::ImagePin, size);
        },
        [this, targetSlot, anchor, size]() {
            showWidgetAssetMenu(targetSlot, anchor,
                                switchu::widgets::WidgetType::ImagePin, size);
        });
    }});
    for (auto& [label, reference] : assets) {
        items.push_back({label, [this, targetSlot, type, size, reference]() {
            createWidget(targetSlot, type, size, reference);
        }});
    }
    m_contextMenu->show(anchor, i18n.tr("widget.choose_image", "Choose image"),
                        std::move(items), 0,
                        [this, targetSlot, anchor, type]() {
                            showWidgetSizeMenu(targetSlot, anchor, type);
                        });
    focusManager().setFocus(m_contextMenu.get());
}

void WiiUMenuApp::createWidget(int targetSlot, switchu::widgets::WidgetType type,
                               switchu::widgets::WidgetSize size,
                               const std::string& assetRef) {
    size = switchu::widgets::validatedSize(type, size, m_appLayoutMode);
    if (size.columns <= 0 || size.rows <= 0) return;
    if (!canPlaceWidget(targetSlot, size)) return;
    const std::uint32_t id = m_widgetStore.create(type, size, assetRef);
    if (id == 0 || !saveWidgetsOrReport("create")) return;
    m_layoutSlots[static_cast<std::size_t>(targetSlot)] =
        switchu::widgets::widgetTitleId(id);
    m_layoutDirty = true;
    saveMenuLayout();
    if (m_contextMenu) m_contextMenu->hide();
    m_audio.playSfx(Sfx::ConfirmPositive);
    applyDisplayModel(buildRootFolderModel(), switchu::widgets::widgetTitleId(id), true);
}

void WiiUMenuApp::showWidgetOptionsMenu(std::uint32_t widgetId, int slot,
                                        const nxui::Rect& anchor) {
    const auto* widget = m_widgetStore.find(widgetId);
    if (!widget || !m_contextMenu) return;
    m_contextMenuReturnFocus = focusManager().current();
    auto& i18n = nxui::I18n::instance();
    std::vector<ContextMenu::Item> items;
    for (const auto size : switchu::widgets::supportedSizes(widget->type, m_appLayoutMode)) {
        const bool available = canPlaceWidget(slot, size, widgetId);
        const std::string label = i18n.tr("widget.resize", "Resize") + " "
            + std::to_string(size.columns) + "x" + std::to_string(size.rows);
        items.push_back({label, [this, widgetId, size]() {
            if (!m_widgetStore.setSize(widgetId, size)) {
                m_contextMenu->hide();
                return;
            }
            if (!saveWidgetsOrReport("resize")) return;
            m_contextMenu->hide();
            applyDisplayModel(buildRootFolderModel(),
                              switchu::widgets::widgetTitleId(widgetId), false);
        }, available});
    }
    items.push_back({i18n.tr("widget.delete", "Delete widget"),
        [this, widgetId]() {
            if (!m_widgetStore.remove(widgetId) || !saveWidgetsOrReport("delete")) return;
            const auto pseudoId = switchu::widgets::widgetTitleId(widgetId);
            m_retainedImagePins.erase(pseudoId);
            std::replace(m_layoutSlots.begin(), m_layoutSlots.end(), pseudoId,
                         std::uint64_t{0});
            m_layoutDirty = true;
            saveMenuLayout();
            m_contextMenu->hide();
            applyDisplayModel(buildRootFolderModel(), 0, false);
            m_audio.playSfx(Sfx::ConfirmPositive);
        }});
    m_contextMenu->show(anchor, widgetTypeLabel(widget->type), std::move(items));
    m_audio.playSfx(Sfx::ModalShow);
    focusManager().setFocus(m_contextMenu.get());
}

void WiiUMenuApp::renameFolder(std::uint32_t folderId) {
    const auto* folder = m_folderStore.find(folderId);
    if (!folder) return;
    const std::string oldName = folder->name;
    auto& i18n = nxui::I18n::instance();
    requestTextEntry(i18n.tr("folder.rename", "Rename"),
                     i18n.tr("folder.rename_guide", "Rename folder"),
                     oldName, 48, false,
                     [this, folderId, oldName](const std::string& name) {
                         if (name.empty() || name == oldName) return;
                         m_folderStore.rename(folderId, name);
                         if (!saveFoldersOrReport("rename")) return;
                         if (m_openFolderId == folderId && m_folderHeaderLabel)
                             m_folderHeaderLabel->setText(name);
                         else
                             applyDisplayModel(buildRootFolderModel(),
                                               folderTitleId(folderId), false);
                     });
}

void WiiUMenuApp::requestOpenFolder(std::uint32_t folderId, std::uint64_t focusTitleId) {
    if (!m_folderStore.find(folderId) || m_folderCaptureRequested) return;
    m_requestedFolderId = folderId;
    m_folderOpenFocusTitleId = focusTitleId;
    m_folderCaptureRequested = true;
    m_folderCaptureReady = false;
    m_folderZoomOriginRect = folderTileRect(folderId);
    if (m_cursor) m_cursor->setVisible(false);
}

void WiiUMenuApp::flipPageFromEdge(int dir) {
    if (!m_grid || m_grid->isTransitioning())
        return;
    const int total = m_grid->totalPages();
    if (total <= 1) {
        // Pages wrap here, so the only edge is a grid of one page; a nudge
        // says there is nowhere to go (PoloNX #106).
        m_grid->bumpEdge(dir);
        return;
    }

    int target = (m_grid->currentPage() + dir + total) % total;

    const int cols = std::max(1, m_grid->columns());
    const int perPage = std::max(1, m_grid->iconsPerPage());
    const int global = m_grid->focusedGlobalIndex();
    const int row = global >= 0 ? (global % perPage) / cols : 0;

    m_grid->startPageTransition(target);
    kickPageArrow(dir);

    // Carry on along the same row, entering from the opposite edge.
    const int col = (dir > 0) ? 0 : cols - 1;
    if (m_grid->focusGlobalIndex(target * perPage + row * cols + col)) {
        if (auto* focused = m_grid->focusManager().current())
            focusManager().setFocus(focused);
    }
    m_audio.playSfx(Sfx::PageChange);
}

void WiiUMenuApp::snapCursorToFocus() {
    if (m_cursor && focusManager().current())
        m_cursor->moveTo(focusManager().current()->focusRect().expanded(4.f), 0.01f);
    updateCursor();
}

nxui::Rect WiiUMenuApp::folderTileRect(std::uint32_t folderId) const {
    if (!m_grid)
        return {};
    const std::uint64_t tid = folderTitleId(folderId);
    for (const auto& icon : m_grid->allIcons()) {
        if (icon && icon->titleId() == tid)
            return icon->focusRect();
    }
    return {};
}

void WiiUMenuApp::syncPageIndicator() {
    if (!m_pageIndicator || !m_grid)
        return;
    // Neither carousel view pages, so the page pill has nothing to report.
    if (isCarouselLayout() || isXmbLayout() || isListLayout()) {
        m_pageIndicator->setVisible(false);
        return;
    }
    const int total = m_grid->totalPages();
    m_pageIndicator->setVisible(total > 1); // a lone page would draw an empty pill
    m_pageIndicator->setPageCount(total);
    m_pageIndicator->setCurrentPage(m_grid->currentPage());
}

// R cycles the enabled views on the unobstructed Home route:
// Grid -> DynamicLine -> Flow -> Shelf -> Deck -> Grid. Grid stays reachable from every view, so
// it remains the escape hatch if a newer view misbehaves.
void WiiUMenuApp::toggleAppLayoutMode() {
    if (m_openFolderId != 0)
        return;
    switch (m_appLayoutMode) {
        case AppLayoutMode::Grid:        setAppLayoutMode(AppLayoutMode::DynamicLine); break;
        case AppLayoutMode::DynamicLine: setAppLayoutMode(AppLayoutMode::Flow);        break;
        case AppLayoutMode::Flow:        setAppLayoutMode(AppLayoutMode::Shelf);       break;
        case AppLayoutMode::Shelf:       setAppLayoutMode(AppLayoutMode::Deck);        break;
        case AppLayoutMode::Deck:        setAppLayoutMode(AppLayoutMode::Cover);       break;
        case AppLayoutMode::Cover:       setAppLayoutMode(AppLayoutMode::Xmb);         break;
        case AppLayoutMode::Xmb:         setAppLayoutMode(AppLayoutMode::List);        break;
        case AppLayoutMode::List:        setAppLayoutMode(AppLayoutMode::Metro);       break;
        case AppLayoutMode::Metro:       setAppLayoutMode(AppLayoutMode::Grid);        break;
        case AppLayoutMode::Cards:       setAppLayoutMode(AppLayoutMode::Grid);        break;
    }
}

void WiiUMenuApp::configureDynamicLineNavigation() {
    // Both carousel views use the single-row sidebar arrangement and the same
    // UP/DOWN escape targets.
    const bool dynamicLine = isCarouselLayout();
    m_sidebar.setDynamicLineLayout(dynamicLine);
    layoutTopHud();

    if (m_grid) {
        std::vector<nxui::Widget*> leftTargets;
        std::vector<nxui::Widget*> rightTargets;
        leftTargets.reserve(m_sidebar.leftButtons().size());
        rightTargets.reserve(m_sidebar.rightButtons().size());
        for (const auto& button : m_sidebar.leftButtons())
            leftTargets.push_back(button.get());
        for (const auto& button : m_sidebar.rightButtons())
            rightTargets.push_back(button.get());
        m_grid->setGridSideTargets(std::move(leftTargets), std::move(rightTargets));
        // UP leaves the row for the profile strip on the home line, but an open
        // folder puts its name up there instead and that name is the rename
        // control. Sending UP past it to the avatars behind the folder is what
        // made the name unreachable in this view.
        nxui::Widget* upTarget = nullptr;
        if (dynamicLine || isListLayout()) {
            if (m_openFolderId != 0 && m_folderHeader && m_folderHeader->isFocusable())
                upTarget = m_folderHeader.get();
            else if (!m_userAvatarButtons.empty())
                upTarget = m_userAvatarButtons[m_userAvatarButtons.size() / 2].get();
        }
        m_grid->setDynamicLineUpTarget(upTarget);
        m_grid->setDynamicLineDownTarget(nullptr);
    }

    const bool hasEscapeNavigation = dynamicLine || isXmbLayout() || isListLayout();
    if (!hasEscapeNavigation) {
        m_sidebar.setDynamicLineDownAction({});
        wireUserAvatarNavigation();
        return;
    }

    wireUserAvatarNavigation();

    if (isXmbLayout() || isListLayout()) {
        auto returnFromLeftSidebar = [this]() {
            if (!m_grid || m_navigator.route() != switchu::navigation::Route::Home)
                return;
            if (isXmbLayout())
                m_grid->setXmbPosition(0, -1);
            if (auto* cur = m_grid->focusManager().current())
                focusManager().setFocus(cur);
        };
        auto returnFromRightSidebar = [this]() {
            if (!m_grid || m_navigator.route() != switchu::navigation::Route::Home)
                return;
            if (isXmbLayout())
                m_grid->setXmbPosition(m_grid->xmbColumnCount() - 1, -1);
            if (auto* cur = m_grid->focusManager().current())
                focusManager().setFocus(cur);
        };

        nxui::Widget* leftUpTarget = !m_userAvatarButtons.empty()
            ? static_cast<nxui::Widget*>(m_userAvatarButtons.front().get())
            : nullptr;
        for (std::size_t i = 0; i < m_sidebar.leftButtons().size(); ++i) {
            auto& btn = m_sidebar.leftButtons()[i];
            if (!btn) continue;
            btn->removeAction(static_cast<uint64_t>(nxui::Button::DDown));
            btn->removeAction(static_cast<uint64_t>(nxui::Button::LStickD));
            btn->removeAction(static_cast<uint64_t>(nxui::Button::RStickD));
            btn->removeAction(static_cast<uint64_t>(nxui::Button::DUp));
            btn->removeAction(static_cast<uint64_t>(nxui::Button::LStickU));
            btn->removeAction(static_cast<uint64_t>(nxui::Button::RStickU));
            btn->removeAction(static_cast<uint64_t>(nxui::Button::DLeft));
            btn->removeAction(static_cast<uint64_t>(nxui::Button::LStickL));
            btn->removeAction(static_cast<uint64_t>(nxui::Button::RStickL));
            btn->removeAction(static_cast<uint64_t>(nxui::Button::DRight));
            btn->removeAction(static_cast<uint64_t>(nxui::Button::LStickR));
            btn->removeAction(static_cast<uint64_t>(nxui::Button::RStickR));

            nxui::Widget* up = (i > 0)
                ? static_cast<nxui::Widget*>(m_sidebar.leftButtons()[i - 1].get())
                : (leftUpTarget ? leftUpTarget : btn.get());
            nxui::Widget* down = (i + 1 < m_sidebar.leftButtons().size())
                ? static_cast<nxui::Widget*>(m_sidebar.leftButtons()[i + 1].get())
                : btn.get();

            btn->setCustomNavigation(nxui::FocusDirection::UP, up);
            btn->setCustomNavigation(nxui::FocusDirection::DOWN, down);
            btn->setCustomNavigation(nxui::FocusDirection::LEFT, btn.get());
            btn->setCustomNavigation(nxui::FocusDirection::RIGHT, nullptr);
            btn->addDirectionAction(nxui::FocusDirection::RIGHT, returnFromLeftSidebar);
        }

        nxui::Widget* rightUpTarget = m_browserButton
            ? static_cast<nxui::Widget*>(m_browserButton.get())
            : m_mediaCenterButton
            ? static_cast<nxui::Widget*>(m_mediaCenterButton.get())
            : (!m_userAvatarButtons.empty()
                ? static_cast<nxui::Widget*>(m_userAvatarButtons.back().get())
                : nullptr);
        for (std::size_t i = 0; i < m_sidebar.rightButtons().size(); ++i) {
            auto& btn = m_sidebar.rightButtons()[i];
            if (!btn) continue;
            btn->removeAction(static_cast<uint64_t>(nxui::Button::DDown));
            btn->removeAction(static_cast<uint64_t>(nxui::Button::LStickD));
            btn->removeAction(static_cast<uint64_t>(nxui::Button::RStickD));
            btn->removeAction(static_cast<uint64_t>(nxui::Button::DUp));
            btn->removeAction(static_cast<uint64_t>(nxui::Button::LStickU));
            btn->removeAction(static_cast<uint64_t>(nxui::Button::RStickU));
            btn->removeAction(static_cast<uint64_t>(nxui::Button::DLeft));
            btn->removeAction(static_cast<uint64_t>(nxui::Button::LStickL));
            btn->removeAction(static_cast<uint64_t>(nxui::Button::RStickL));
            btn->removeAction(static_cast<uint64_t>(nxui::Button::DRight));
            btn->removeAction(static_cast<uint64_t>(nxui::Button::LStickR));
            btn->removeAction(static_cast<uint64_t>(nxui::Button::RStickR));

            nxui::Widget* up = (i > 0)
                ? static_cast<nxui::Widget*>(m_sidebar.rightButtons()[i - 1].get())
                : (rightUpTarget ? rightUpTarget : btn.get());
            nxui::Widget* down = (i + 1 < m_sidebar.rightButtons().size())
                ? static_cast<nxui::Widget*>(m_sidebar.rightButtons()[i + 1].get())
                : btn.get();

            btn->setCustomNavigation(nxui::FocusDirection::UP, up);
            btn->setCustomNavigation(nxui::FocusDirection::DOWN, down);
            btn->setCustomNavigation(nxui::FocusDirection::RIGHT, btn.get());
            btn->setCustomNavigation(nxui::FocusDirection::LEFT, nullptr);
            btn->addDirectionAction(nxui::FocusDirection::LEFT, returnFromRightSidebar);
        }
    }

    if (dynamicLine) {
        m_sidebar.setDynamicLineDownAction([this]() {
            if (!m_grid || !isCarouselLayout() ||
                m_navigator.route() != switchu::navigation::Route::Home)
                return;
            auto* target = m_grid->focusManager().current();
            if (target && isCurrentFocusableWidget(target))
                focusManager().setFocus(target);
        });
    } else {
        m_sidebar.setDynamicLineDownAction({});
    }
}

void WiiUMenuApp::setAppLayoutMode(AppLayoutMode mode) {
    if (m_openFolderId != 0)
        return;
    if (m_appLayoutMode == mode && m_grid && m_grid->layoutMode() == mode)
        return;
    m_appLayoutMode = mode;
    m_config.appLayoutMode = mode;
    if (m_configSaveFuture.valid())
        m_configSaveFuture.wait();
    m_configSaveFuture = m_threadPool.submit([config = m_config]() {
        config.save();
    });

    const bool rebuildRoot = m_grid && m_openFolderId == 0;
    if (m_grid && !rebuildRoot) {
        if (m_appLayoutMode == AppLayoutMode::Xmb) {
            updateGridXmbContext();
        } else if (m_appLayoutMode == AppLayoutMode::List) {
            updateGridListContext();
        } else if (m_appLayoutMode == AppLayoutMode::Metro) {
            updateGridMetroContext();
        } else if (m_appLayoutMode == AppLayoutMode::Cards) {
            updateGridCardsContext();
        }
        m_grid->setLayoutMode(m_appLayoutMode);
        // Both carousel views are one wrapping row, so the icon streamer holds
        // a window around the cursor instead of a page.
        m_iconStreamer.setRingMode(isCarouselLayout());
    }
    if (m_steamGridDbBackdrop)
        m_steamGridDbBackdrop->setLayoutMode(m_appLayoutMode);
    if (m_titlePill) {
        const float targetPillY = (m_appLayoutMode == AppLayoutMode::Deck) ? 275.f
                                : (m_appLayoutMode == AppLayoutMode::Cover) ? 545.f
                                : 630.f;
        m_titlePill->setTargetY(targetPillY, false);
    }
    if (m_themeShop)
        m_themeShop->setLayoutModeState(m_appLayoutMode);

    const bool isMetro = (m_appLayoutMode == AppLayoutMode::Metro);
    if (m_background)    m_background->setVisible(!isMetro);
    if (m_clock)         m_clock->setVisible(!isMetro);
    if (m_userAvatarBar) m_userAvatarBar->setVisible(!isMetro);
    if (m_battery)       m_battery->setVisible(!isMetro);
    if (m_leftSidebar)   m_leftSidebar->setVisible(!isMetro);
    if (m_rightSidebar)  m_rightSidebar->setVisible(!isMetro);
    if (m_pageIndicator) m_pageIndicator->setVisible(m_appLayoutMode != AppLayoutMode::Xmb && m_appLayoutMode != AppLayoutMode::List && m_appLayoutMode != AppLayoutMode::Cards && !isMetro);
    const bool hidePill = (m_openFolderId == 0) && (m_appLayoutMode == AppLayoutMode::Xmb || m_appLayoutMode == AppLayoutMode::List || m_appLayoutMode == AppLayoutMode::Cards || isMetro);
    if (m_titlePill && hidePill) m_titlePill->setVisible(false);
    if (m_mediaCenterButton) m_mediaCenterButton->setMetroStyle(isMetro);
    if (m_browserButton) m_browserButton->setMetroStyle(isMetro);
    applyMetroPowerButton(isMetro);

    if (rebuildRoot) {
        std::uint64_t focused = 0;
        if (auto* current = m_grid->focusManager().current();
            current && current->tag() == "glossy_icon")
            focused = static_cast<GlossyIcon*>(current)->titleId();
        const bool editing = m_editMode;
        if (editing)
            detachEditSourceIcon();
        applyDisplayModel(buildRootFolderModel(), focused, false);
        if (editing)
            reattachEditSourceIcon();
    }
    configureDynamicLineNavigation();

    m_audio.playSfx(Sfx::ThemeToggle);

    auto& i18n = nxui::I18n::instance();
    const std::string announcement =
        (m_appLayoutMode == AppLayoutMode::DynamicLine)
            ? i18n.tr("accessibility.layout.dynamic_line", "Dynamic line mode")
        : (m_appLayoutMode == AppLayoutMode::Flow)
            ? i18n.tr("accessibility.layout.flow", "Flow mode")
        : (m_appLayoutMode == AppLayoutMode::Shelf)
            ? i18n.tr("accessibility.layout.shelf", "Shelf mode")
        : (m_appLayoutMode == AppLayoutMode::Deck)
            ? i18n.tr("accessibility.layout.deck", "Deck mode")
        : (m_appLayoutMode == AppLayoutMode::Cover)
            ? i18n.tr("accessibility.layout.cover", "Cover mode")
        : (m_appLayoutMode == AppLayoutMode::Xmb)
            ? i18n.tr("accessibility.layout.xmb", "XMB mode")
        : (m_appLayoutMode == AppLayoutMode::List)
            ? i18n.tr("accessibility.layout.list", "List mode")
        : (m_appLayoutMode == AppLayoutMode::Metro)
            ? i18n.tr("accessibility.layout.metro", "Metro live tiles mode")
        : (m_appLayoutMode == AppLayoutMode::Cards)
            ? i18n.tr("accessibility.layout.cards", "Cards mode")
            : i18n.tr("accessibility.layout.grid", "Grid mode");
    m_accessibility.announce(announcement, true, true);

    syncPageIndicator();
    updateCursor();
}

void WiiUMenuApp::openCapturedFolder() {
    const auto* folder = m_folderStore.find(m_requestedFolderId);
    if (!folder) return;
    m_openFolderId = m_requestedFolderId;
    m_requestedFolderId = 0;
    m_folderCaptureReady = false;
    const bool refocus = (m_folderOpenFocusTitleId != 0);
    // The backdrop and the title's visibility follow the zoom now (PoloNX
    // #106: FolderBackdrop::show and syncFolderHeader below). What stays here
    // is the fork's: the name is a control while the folder is open, the
    // obvious thing to press to rename it -- reachable with UP from the top
    // row, and tappable.
    if (m_folderHeader) {
        m_folderHeader->setFocusable(true);
        m_folderHeader->clearActions();
        m_folderHeader->addAction(static_cast<std::uint64_t>(nxui::Button::A),
                                  [this]() { renameFolder(m_openFolderId); });
        auto onDownFromHeader = [this]() -> bool {
            if (!m_grid) return false;
            // Land on the first focusable icon in the current page
            const int perPage = std::max(1, m_grid->iconsPerPage());
            const int start = m_grid->currentPage() * perPage;
            const int end = std::min(start + perPage, static_cast<int>(m_grid->allIcons().size()));
            for (int i = start; i < end; ++i) {
                const auto& icon = m_grid->allIcons()[static_cast<std::size_t>(i)];
                if (icon && icon->isFocusable() && icon->isVisible()) {
                    if (m_grid->focusGlobalIndex(i)) {
                        if (auto* cur = m_grid->focusManager().current())
                            focusManager().setFocus(cur);
                        m_audio.playSfx(Sfx::Navigate);
                        return true;
                    }
                }
            }
            return false;
        };
        m_folderHeader->addAction(static_cast<std::uint64_t>(nxui::Button::DDown), onDownFromHeader);
        m_folderHeader->addAction(static_cast<std::uint64_t>(nxui::Button::LStickD), onDownFromHeader);
        if (m_grid) m_grid->setGridUpTarget(m_folderHeader.get());
        // setGridUpTarget only covers the paged grid. The line keeps its own
        // UP target, and it has to be pointed at the name too.
        configureDynamicLineNavigation();
        // The profile strip is hidden behind the folder but its buttons stayed
        // focusable, and UP out of the row landed on an avatar instead of the
        // folder name. A control nobody can see is not a place focus may go.
        for (const auto& avatar : m_userAvatarButtons)
            if (avatar) avatar->setFocusable(false);
    }
    if (m_topHud) m_topHud->setVisible(false);
    if (m_leftSidebar) m_leftSidebar->setVisible(false);
    if (m_rightSidebar) m_rightSidebar->setVisible(false);
    if (m_pageIndicator)
        m_pageIndicator->setActiveColor(switchu::folders::colorForIndex(folder->colorIndex));
    if (m_folderHeaderLabel) {
        m_folderHeaderLabel->setText(folder->name);
        m_folderHeaderLabel->setTextColor(m_theme.textPrimary);
    }
    m_grid->setRect(kFolderGridRect);
    // Don't inherit the root page number into the folder grid.
    m_grid->setPage(0);
    if (m_titlePill) m_titlePill->setTargetY(620.f, true);
    // FocusManager::setGrid preserves the previous row/col, so opening a folder
    // without an explicit title would land on whatever cell matched the folder
    // tile's home placement. Default to the first title (PoloNX #133).
    std::uint64_t openFocus = m_folderOpenFocusTitleId;
    if (openFocus == 0) {
        for (std::uint64_t titleId : folder->titleIds) {
            if (titleId != 0) {
                openFocus = titleId;
                break;
            }
        }
    }
    const bool zoom = !refocus && m_folderZoom && m_folderZoomOriginRect.width > 0.f;
    // A folder opened mid-move may reflow the root grid underneath it, so the
    // tile it grew from is no longer a safe target to fly back into.
    m_folderOriginStale = m_editMode;
    if (m_folderBackdrop)
        m_folderBackdrop->show(refocus, m_folderZoomOriginRect, FolderZoom::kOpenDur);
    IconAppearOptions appear;
    if (zoom) {
        appear.baseDelay = kFolderZoomCascadeDelay;
        appear.stagger   = kFolderZoomCascadeStagger;
        appear.fromTile  = true;
        appear.origin    = m_folderZoomOriginRect;
    }
    applyDisplayModel(buildOpenFolderModel(m_openFolderId), openFocus,
                      zoom, appear);
    m_folderOpenFocusTitleId = 0;
    // The panel is sized from the laid-out folder grid, so place it afterwards.
    if (m_folderZoom) {
        const nxui::Color tint = switchu::folders::colorForIndex(folder->colorIndex);
        if (zoom) {
            m_folderZoom->open(m_folderZoomOriginRect, folderPanelRect(), tint,
                               [this]() { snapCursorToFocus(); });
            if (m_cursor) m_cursor->setVisible(false);
        } else
            m_folderZoom->showStatic(folderPanelRect(), tint);
    }
    // The title lands just after the panel has reached its top edge.
    placeFolderHeader(folderPanelRect());
    if (zoom) {
        m_folderHeaderAnim.setImmediate(0.f);
        m_folderHeaderAnim.set(1.f, 0.30f, nxui::Easing::outCubic, 0.16f);
    } else {
        m_folderHeaderAnim.setImmediate(1.f);
    }
    syncFolderHeader();
    syncPageIndicator();
    if (m_editMode) {
        // Always re-anchor: the previous target was a root-grid index.
        syncEditPlacementAfterModelChange(true);
        reattachEditSourceIcon();
    }
    if (!refocus)
        m_audio.playSfx(Sfx::ModalShow);
}

nxui::Rect WiiUMenuApp::folderPanelRect() const {
    if (!m_grid)
        return kFolderGridRect;
    const nxui::Rect content = m_grid->contentRect();
    // Tighten the vertical margin (evenly) when the tallest folder grid would
    // push the panel into the title pill.
    const float padY = std::clamp(kFolderPanelMaxBottom - content.bottom(),
                                  4.f, kFolderPanelPadY);
    return {content.x - kFolderPanelPadX, content.y - padY,
            content.width + kFolderPanelPadX * 2.f, content.height + padY * 2.f};
}

void WiiUMenuApp::placeFolderHeader(const nxui::Rect& panel) {
    // Anchored to the panel rather than the screen, so the largest folder
    // grid pushes the title up instead of sliding the panel under it.
    m_folderHeaderRest.y = std::max(kFolderHeaderMinY,
        panel.y - kFolderHeaderGap - m_folderHeaderRest.height);
    syncFolderHeader();
}

void WiiUMenuApp::syncFolderHeader() {
    if (!m_folderHeader || !m_folderHeaderLabel)
        return;
    const float t = std::clamp(m_folderHeaderAnim.value(), 0.f, 1.f);
    const bool shown = t > 0.005f || m_folderHeaderAnim.target() > 0.f;
    m_folderHeader->setVisible(shown);
    if (!shown)
        return;

    // Rises out of the panel's top edge while fading and growing in.
    const nxui::Rect& rest = m_folderHeaderRest;
    const float s = 0.92f + 0.08f * t;
    const float w = rest.width * s, h = rest.height * s;
    const nxui::Rect r{rest.x + (rest.width - w) * 0.5f,
                       rest.y + (rest.height - h) * 0.5f + (1.f - t) * kFolderHeaderSlide,
                       w, h};
    m_folderHeader->setRect(r);
    m_folderHeader->setOpacity(t);
    m_folderHeaderLabel->setRect({r.x + 18.f * s, r.y + 6.f * s,
                                  r.width - 36.f * s, r.height - 12.f * s});
    m_folderHeaderLabel->setOpacity(t);
}

void WiiUMenuApp::closeFolder(bool preserveEditMode, bool animated) {
    if (m_openFolderId == 0) return;
    const std::uint32_t oldId = m_openFolderId;
    const auto* old = m_folderStore.find(oldId);
    const nxui::Color tint = switchu::folders::colorForIndex(old ? old->colorIndex : 0);

    if (m_folderClosing) {
        // A second B/tap waits for the running close; anything else needs the
        // root grid back right now.
        if (animated) return;
        m_folderClosing = false;
        if (m_folderZoom) m_folderZoom->hide();
        m_folderHeaderAnim.setImmediate(0.f);
        finishCloseFolder(oldId, false);
        snapCursorToFocus();
        return;
    }

    if (m_folderBackdrop) m_folderBackdrop->hide(FolderZoom::kCloseDur);

    // Mirror of the open: the folder's icons fly back into its tile while the
    // panel shrinks into it, and only then is the root grid rebuilt.
    if (animated && !preserveEditMode && !m_folderOriginStale && m_grid &&
        m_folderZoom && m_folderZoomOriginRect.width > 0.f) {
        m_folderClosing = true;
        m_folderHeaderAnim.set(0.f, 0.16f, nxui::Easing::inCubic);
        if (m_cursor) m_cursor->setVisible(false);
        IconAppearOptions back;
        back.stagger = kFolderCloseStagger;
        back.origin  = m_folderZoomOriginRect;
        m_grid->startDisappearAnimation(back, FolderZoom::kCloseDur - kFolderCloseStagger);
        m_folderZoom->close(m_folderZoomOriginRect, tint, [this, oldId]() {
            m_folderClosing = false;
            finishCloseFolder(oldId, false);
            snapCursorToFocus();
        });
        m_audio.playSfx(Sfx::ModalHide);
        return;
    }

    finishCloseFolder(oldId, preserveEditMode);
    if (m_folderZoom) {
        const nxui::Rect tile = folderTileRect(oldId);
        if (tile.width > 0.f) {
            m_folderZoomOriginRect = tile;
            if (m_cursor) m_cursor->setVisible(false);
            m_folderZoom->close(tile, tint, [this]() { snapCursorToFocus(); });
        } else {
            m_folderZoom->hide();
        }
    }
    m_audio.playSfx(Sfx::ModalHide);
}

void WiiUMenuApp::finishCloseFolder(std::uint32_t oldId, bool preserveEditMode) {
    if (preserveEditMode) {
        detachEditSourceIcon();
        unbindEditActions();
    }
    m_openFolderId = 0;
    // Sink back into the panel as it shrinks away (PoloNX #106). closeFolder()
    // already started the backdrop's fade.
    if (m_folderHeaderAnim.target() > 0.f)
        m_folderHeaderAnim.set(0.f, 0.16f, nxui::Easing::inCubic);
    if (m_folderHeader) {
        m_folderHeader->setFocusable(false);
        m_folderHeader->clearActions();
    }
    if (m_grid) m_grid->setGridUpTarget(nullptr);
    for (const auto& avatar : m_userAvatarButtons)
        if (avatar) avatar->setFocusable(true);
    // The line's UP target differs inside a folder, so it has to be recomputed
    // on the way out as well as on the way in.
    configureDynamicLineNavigation();
    if (m_topHud) m_topHud->setVisible(true);
    if (m_leftSidebar) m_leftSidebar->setVisible(true);
    if (m_rightSidebar) m_rightSidebar->setVisible(true);
    if (m_pageIndicator)
        m_pageIndicator->clearActiveColor();
    m_grid->setRect({kGridRectX, kGridRectY, kGridRectW, kGridRectH});
    if (m_titlePill) {
        const float targetPillY = (m_appLayoutMode == AppLayoutMode::Deck) ? 275.f
                                : (m_appLayoutMode == AppLayoutMode::Cover) ? 545.f
                                : 630.f;
        m_titlePill->setTargetY(targetPillY, false);
    }
    applyDisplayModel(buildRootFolderModel(), folderTitleId(oldId), false);
    syncPageIndicator();
    if (preserveEditMode) {
        // Focus is on the folder we just left; use that as the root placement target.
        m_editTargetIndex = findTitleIndex(folderTitleId(oldId));
        syncEditPlacementAfterModelChange(false);
        reattachEditSourceIcon();
        if (m_editSourceIndex >= 0 && m_grid) {
            m_editTargetIndex = m_editSourceIndex;
            if (m_editSourceIndex < static_cast<int>(m_grid->allIcons().size())) {
                auto* targetIcon = m_grid->allIcons()[static_cast<std::size_t>(m_editSourceIndex)].get();
                if (targetIcon) {
                    focusManager().setFocus(targetIcon);
                    bindEditActions(targetIcon);
                }
            }
            if (m_editGhostIcon) {
                m_editGhostTargetRect = m_grid->gridSpanRect(
                    m_editSourceIndex, m_editGhostIcon->gridSpanColumns(), m_editGhostIcon->gridSpanRows());
                m_editGhostIcon->setRect(m_editGhostTargetRect);
                m_editGhostIcon->forceVisible();
            }
        }
        m_titlePill->setText(nxui::I18n::instance().tr("game.move_prefix", "Move: ") + m_editHeldTitle);
        m_titlePill->setVisible(true);
    }
}

#ifdef SWITCHU_MENU
// The recently-played and playtime tiles read m_widgetStore, and only
// activateApplication() ever wrote it. The handler installed by makeIcon() is
// the path A on a game icon actually takes, and it wrote m_config alone, so the
// store stayed empty however many games were played: after a launch logged at
// [2026-08-31 16:52:45.4] the card still held recentActivity.titleId = 0 with no
// "[widgets] saved" line behind it. Every launch path goes through here now.
void WiiUMenuApp::commitLaunchRecency(std::uint64_t titleId, const std::string& title) {
    if (titleId == 0)
        return;
    if (!isNativeApplicationId(titleId) && !m_config.isGamePort(titleId)) {
        if (m_widgetStore.recentActivity().titleId == titleId) {
            m_widgetStore.clearRecentActivity();
            m_widgetStore.save();
        }
        return;
    }
    m_widgetStore.recordLaunch(titleId, title,
                               static_cast<std::int64_t>(std::time(nullptr)));
    // WidgetStore::save() commits the SD card itself, which matters because the
    // menu process is destroyed moments later for the title handoff.
    if (!m_widgetStore.save())
        DebugLog::log("[widgets] recent activity could not be saved tid=%016lX",
                      static_cast<unsigned long>(titleId));
}

#ifdef SWITCHU_MENU
void WiiUMenuApp::resumeSuspendedApplication(std::uint64_t titleId,
                                             const std::string& launchTitle) {
    if (titleId == 0 || !m_launchAnim)
        return;
    GlossyIcon* source = nullptr;
    if (m_grid) {
        for (auto& icon : m_grid->allIcons()) {
            if (icon && icon->titleId() == titleId) {
                source = icon.get();
                break;
            }
        }
    }
    const nxui::Rect frame = source ? source->focusRect() : nxui::Rect{640.0f - 64.0f, 360.0f - 64.0f, 128.0f, 128.0f};
    const nxui::Texture* texture = source ? source->texture() : nullptr;
    const float radius = source ? source->cornerRadius() : 18.0f;
    const nxui::Color base = m_theme.panelBase;
    const nxui::Color border = m_theme.panelBorder;

    scheduleLeaveCapture([this, frame, texture, radius, base, border, titleId, launchTitle]() {
        switchu::smi::LaunchTransitionTrace transitionTrace{};
        transitionTrace.activation_tick = armGetSystemTick();
        transitionTrace.user_selected_tick = transitionTrace.activation_tick;
        commitLaunchRecency(titleId, launchTitle);
        m_audio.playSfx(Sfx::LaunchGame);
        m_launchAnim->start(frame, texture, radius, base, border, 0, {}, nullptr,
            [this, transitionTrace]() mutable {
                transitionTrace.animation_complete_tick = armGetSystemTick();
                transitionTrace.recency_commit_complete_tick =
                    transitionTrace.animation_complete_tick;
                m_launcher.resumeApplication(transitionTrace);
            });
    }, titleId);
}
#endif

void WiiUMenuApp::activateApplication(GlossyIcon* source, AppEntry* entry,
                                      std::uint64_t titleId,
                                      const std::string& launchTitle) {
    if (titleId == 0) return;
    if (!source && m_grid) {
        for (auto& icon : m_grid->allIcons()) {
            if (icon && icon->titleId() == titleId) {
                source = icon.get();
                break;
            }
        }
    }
    if (gridTitleSuspended(titleId)) {
        resumeSuspendedApplication(titleId, launchTitle);
        return;
    }
    if (entry && !entry->isLaunchable()) {
        m_audio.playSfx(Sfx::ModalShow);
        m_dialogReturnFocus = source;
        std::string reason;
        auto& i18n = nxui::I18n::instance();
        if (entry->isGameCardNotInserted())
            reason = i18n.tr("error.gamecard_not_inserted", "Game card is not inserted.");
        else if (entry->needsVerify())
            reason = i18n.tr("error.needs_verify", "Game data needs verification.");
        else if (entry->needsUpdate())
            reason = i18n.tr("error.needs_update", "A required update is available.");
        else if (!entry->hasContents())
            reason = i18n.tr("error.no_contents", "Game data is missing.");
        else
            reason = i18n.tr("error.cannot_launch", "This game cannot be launched.");
        m_dialog->show(i18n.tr("error.title", "Cannot Launch"), reason,
                       {{i18n.tr("button.ok", "OK"), [this]() {}, true}}, 0, {});
        focusManager().setFocus(m_dialog.get());
        return;
    }
    if (m_launcher.suspendedTitleId() != 0) {
        showSuspendedCloseDialog();
        return;
    }

    const nxui::Rect frame = source ? source->focusRect() : nxui::Rect{640.0f - 64.0f, 360.0f - 64.0f, 128.0f, 128.0f};
    const nxui::Texture* texture = source ? source->texture() : nullptr;
    const float radius = source ? source->cornerRadius() : 18.0f;
    const nxui::Color base = m_theme.panelBase;
    const nxui::Color border = m_theme.panelBorder;
    auto startLaunch = [this, frame, texture, radius, base, border,
                        titleId, launchTitle](AccountUid uid) {
        switchu::smi::LaunchTransitionTrace transitionTrace{};
        transitionTrace.activation_tick = armGetSystemTick();
        transitionTrace.user_selected_tick = transitionTrace.activation_tick;
        m_launcher.prepareApplication(titleId, uid, transitionTrace);
        themeshop::http::cancelPendingRequests();
        if (m_configSaveFuture.valid())
            m_configSaveFuture.get();
        const std::uint64_t openedAt = m_config.nextLastOpenedAt();
        m_config.noteOpened(titleId, openedAt);
        m_configSaveFuture = m_threadPool.submit(
            [cfg = m_config, titleId, openedAt]() {
                if (!cfg.save())
                    DebugLog::log("[menu] could not save last-opened title=%016lX", titleId);
                switchu::commitSdCard("last opened");
            });
        transitionTrace.recency_submit_tick = armGetSystemTick();
        // Same reason as the resume path above: commit the recency before the
        // animation rather than from its completion callback.
        commitLaunchRecency(titleId, launchTitle);
        // PoloNX #104: the frame on screen is saved first, so the menu can show
        // it the moment HOME brings it back, before it has rebuilt itself.
        scheduleLeaveCapture([this, frame, texture, radius, base, border, titleId, uid,
                              transitionTrace]() mutable {
            m_audio.playSfx(Sfx::LaunchGame);
            m_launchAnim->start(frame, texture, radius, base, border, titleId, uid,
                [this, transitionTrace](std::uint64_t id,
                                        AccountUid selectedUid) mutable {
                    transitionTrace.animation_complete_tick = armGetSystemTick();
                    if (m_configSaveFuture.valid())
                        m_configSaveFuture.get();
                    transitionTrace.recency_commit_complete_tick = armGetSystemTick();
                    m_launcher.launchApplication(id, selectedUid, transitionTrace);
                });
        }, titleId);
    };

    if (entry) {
        if (!entry->startupUserKnown) {
            entry->startupUserAccount = 1;
            entry->startupUserAccountOption = 0;
            entry->userRequired = true;
        }
        DebugLog::log("[launcher] user decision tid=%016lX startup_user=%u option=%u interactive_user=%d",
                      titleId, (unsigned)entry->startupUserAccount,
                      (unsigned)entry->startupUserAccountOption,
                      entry->userRequired ? 1 : 0);

        if (entry->startupUserAccount == 0) {
            AccountUid emptyUid{};
            startLaunch(emptyUid);
            return;
        }
        if (m_config.defaultProfileEnabled) {
            AccountUid defaultUid{};
            if (hexToAccountUid(m_config.defaultProfileUid, defaultUid)) {
                startLaunch(defaultUid);
                return;
            }
        }

        AccountUid silentUid{};
        const bool networkRequired = entry->startupUserAccount == 2;
        const Result silentResult = accountTrySelectUserWithoutInteraction(
            &silentUid, networkRequired);
        if (R_SUCCEEDED(silentResult) && accountUidIsValid(&silentUid)) {
            startLaunch(silentUid);
            return;
        }
        if (!entry->userRequired) {
            AccountUid emptyUid{};
            startLaunch(emptyUid);
            return;
        }
    }

    if (m_userSelect) {
        const bool usersLoaded = m_userSelect->loadUsers(app().gpu(), app().renderer());
        if (usersLoaded) m_audio.playSfx(Sfx::ModalShow);
        m_userSelect->showUserSelect(
            [startLaunch](AccountUid uid) { startLaunch(uid); });
        focusManager().setFocus(m_userSelect.get());
    }
}
#endif

nxui::Texture* WiiUMenuApp::folderCoverTexture(std::uint64_t titleId) {
    if (titleId == 0)
        return nullptr;
    auto it = m_folderCoverCache.find(titleId);
    if (it != m_folderCoverCache.end())
        return it->second.get();

    auto tex = std::make_unique<nxui::Texture>();
    const auto data = AppListLoader::loadIconData(titleId);
    if (data.empty() ||
        !tex->loadFromMemory(app().gpu(), app().renderer(), data.data(), data.size(), 192) ||
        !tex->valid()) {
        // Icon data can be temporarily unavailable during an application-list
        // refresh. Do not negative-cache the failure or this folder would keep
        // its placeholder until the menu is restarted.
        return nullptr;
    }
    nxui::Texture* raw = tex.get();
    m_folderCoverCache.emplace(titleId, std::move(tex));
    return raw;
}

void WiiUMenuApp::applyFolderCoversToIcons() {
    if (!m_grid)
        return;
    const bool wantCover = switchu::folders::folderShouldShowCover(
        m_config.folderStyle, m_config.folderShowCover);
    const auto& icons = m_grid->allIcons();
    for (int i = 0; i < m_model.count() && i < static_cast<int>(icons.size()); ++i) {
        if (!m_model.at(i).isFolder() || !icons[static_cast<std::size_t>(i)])
            continue;
        icons[static_cast<std::size_t>(i)]->setFolderShowCover(m_config.folderShowCover);
        icons[static_cast<std::size_t>(i)]->setFolderCoverTexture(
            wantCover ? folderCoverTexture(m_model.at(i).folderCoverTitleId) : nullptr);
    }
}

std::shared_ptr<GlossyIcon> WiiUMenuApp::makeIcon(const AppEntry& entry) {
    auto icon = std::make_shared<GlossyIcon>();
    icon->setEntryKind(entry.kind);
    icon->setFolderPreviewCount(entry.folderPreviewCount);
    icon->setFolderVisualSeed(entry.folderId);
    icon->setFolderColorIndex(entry.folderColorIndex);
    icon->setFolderStyleIndex(m_config.folderStyle);
    icon->setThemeMode(m_theme.mode);

    // The second cell of a 2x1 tile. It carries no title id, so it used to fall
    // into the empty-slot branch below, which leaves m_entryKind at its default
    // and keeps the icon focusable and visible. GlossyIcon::onRender draws the
    // drop shadow and the glass panel before it looks at the kind, so that cell
    // painted a one-cell panel over the right half of every 2x1 widget: the
    // "1x1 icon cutting it in half". The move ghost renders through a different
    // path, which is why the tile looked correct only while being moved. The
    // instrumentation showed the span was never lost -- the model reported
    // span=2x1 and layoutPage assigned rect 320x150 against a 150x150 cell.
    // bindGridNavigation already skips icons that are not focusable or not
    // visible, and it is span-aware, so hiding this one keeps navigation intact.
    if (entry.kind == GridEntryKind::WidgetContinuation) {
        icon->setTag("glossy_icon");
        icon->setEntryKind(GridEntryKind::WidgetContinuation);
        icon->setTitleId(0);
        icon->setFocusable(false);
        icon->setVisible(false);
        return icon;
    }

    if (entry.titleId == 0) {
        icon->setTag("glossy_icon");
        icon->setEntryKind(GridEntryKind::Empty);
        icon->setTitle("");
        icon->setTitleId(0);
        // The dynamic line compacts real entries to the front and pads the rest
        // with empty slots. Leaving those focusable gave the carousel a run of
        // blank cells past the last game, which is the "last icon" the cycle kept
        // stopping on. Inside an open folder, however, presentation is always Grid,
        // so empty slots must always remain visible and focusable.
        const bool lineMode = isCarouselLayout() && (m_openFolderId == 0);
        icon->setFocusable(!lineMode);
        icon->setVisible(!lineMode);
        auto& i18n = nxui::I18n::instance();
        icon->setAccessibilityLabel(i18n.tr("accessibility.grid.empty_slot", "Empty slot"));
        icon->setAccessibilityRole(i18n.tr("accessibility.roles.slot", "slot"));
        icon->setAccessibilityHint(i18n.tr("accessibility.hints.grid_empty", "Use the directional pad to move to another slot."));
        icon->setNotLaunchable(false);
        icon->setCornerRadius(m_theme.iconCornerRadius);
        return icon;
    }

    // Folders and widgets are not applications, and nothing in the tree called
    // setEntryKind, setWidgetData, setFolderPreviewCount or
    // setBatteryIconTextures: the 1.2 presentation layer was merged in but this
    // factory was left as the fork wrote it. Every folder and widget therefore
    // took the application path below, which gave them no texture -- so the
    // loading spinner span forever -- and an activation that asked the launcher
    // to start a title id that is not a title. That is the user picker followed
    // by the whole menu being recreated on page one.
    if (entry.isFolder()) {
        auto& folderI18n = nxui::I18n::instance();
        icon->setTag("glossy_icon");
        icon->setEntryKind(GridEntryKind::Folder);
        icon->setFont(&m_fontNormal);
        icon->setTitle(entry.title);
        icon->setTitleId(entry.titleId);
        icon->setFolderPreviewCount(entry.folderPreviewCount);
        icon->setFolderColorIndex(entry.folderColorIndex);
        icon->setFolderVisualSeed(entry.folderId);
        icon->setGridSpan(entry.widgetColumns, entry.widgetRows);
        icon->setCornerRadius(m_theme.iconCornerRadius);
        icon->setLoadingColor(m_theme.cursorNormal);
        icon->setNotLaunchable(false);
        icon->setFocusable(true);
        icon->setAccessibilityLabel(entry.title);
        icon->setAccessibilityRole(folderI18n.tr("folder.default_name", "Folder"));
        icon->setAccessibilityHint(folderI18n.tr(
            "folder.open_hint", "A to open. Plus for folder options. Y to move."));
        const std::uint32_t folderId = entry.folderId;
        icon->setOnActivate([this, folderId]() {
            m_audio.playSfx(Sfx::Activate);
            requestOpenFolder(folderId);
        });
        // PoloNX #100: folder style and the first game as cover.
        icon->setFolderStyleIndex(m_config.folderStyle);
        icon->setThemeMode(m_theme.mode);
        icon->setFolderCoverTitleId(entry.folderCoverTitleId);
        icon->setFolderShowCover(m_config.folderShowCover);
        if (switchu::folders::folderShouldShowCover(m_config.folderStyle,
                                                    m_config.folderShowCover))
            icon->setFolderCoverTexture(folderCoverTexture(entry.folderCoverTitleId));
        return icon;
    }

    if (entry.isWidget()) {
        auto& widgetI18n = nxui::I18n::instance();
        icon->setTag("glossy_icon");
        icon->setEntryKind(GridEntryKind::Widget);
        icon->setFont(&m_fontNormal);
        icon->setTitle(entry.title);
        icon->setTitleId(entry.titleId);
        icon->setGridSpan(entry.widgetColumns, entry.widgetRows);
        icon->setCornerRadius(m_theme.iconCornerRadius);
        icon->setLoadingColor(m_theme.cursorNormal);
        icon->setNotLaunchable(true);
        icon->setFocusable(true);
        icon->setBatteryIconTextures(&m_batteryConsoleTex,
                                      &m_batteryJoyconLeftTex,
                                      &m_batteryJoyconRightTex,
                                      &m_batteryControllerTex);
        icon->setConsoleBattery(m_consoleBatteryPercent, m_consoleBatteryCharging);
        icon->setWidgetHeader(widgetTypeLabel(entry.widgetType));
        if (switchu::widgets::isLauncherWidget(entry.widgetType)) {
            // F4: the Cards Homebrew page and Nintendo tiles as Classic tiles.
            ensureXmbTextures();
            const bool hb = entry.widgetType == switchu::widgets::WidgetType::HomebrewApps;
            nxui::Texture* picture = hb ? &m_xmbHomebrewTex : &m_xmbSettingsTex;
            icon->setWidgetData(entry.widgetType, entry.widgetColumns, entry.widgetRows,
                                std::string(), std::string(), std::string(), nullptr, nullptr, true);
            icon->setWidgetGameTextures(0, nullptr, nullptr, picture->valid() ? picture : nullptr);
            icon->setNotLaunchable(false);
            icon->setAccessibilityLabel(widgetTypeLabel(entry.widgetType));
            icon->setAccessibilityRole(widgetI18n.tr("widget.title", "Widget"));
            icon->setAccessibilityHint(widgetI18n.tr("widget.launcher_hint",
                                                     "A to open. Plus for options. Y to move."));
            icon->setOnActivate([this, hb]() {
                m_audio.playSfx(Sfx::Activate);
                if (hb)
                    openHomebrewLauncher();
                else
                    openSystemLauncher();
            });
            return icon;
        }

        std::string primary;
        std::string secondary;
        if (entry.widgetType == switchu::widgets::WidgetType::RecentlyPlayed) {
            const auto& recent = m_widgetStore.recentActivity();
            primary = recent.titleId != 0
                ? recent.title
                : widgetI18n.tr("widget.no_recent_game", "No recent game");
            secondary = recent.titleId != 0
                ? widgetI18n.tr("widget.last_played", "Last played") : std::string();
        } else if (entry.widgetType == switchu::widgets::WidgetType::RecentPlaytime) {
            primary = widgetDurationLabel(m_widgetStore.recentActivity().recentSeconds);
            secondary = widgetI18n.tr("widget.played_recently", "Played recently");
        }

        const std::string assetPath =
            entry.widgetType == switchu::widgets::WidgetType::RandomScreenshot
                ? randomScreenshotPath(entry.widgetId)
                : resolveWidgetAssetRef(entry.widgetAssetRef);
        icon->setWidgetData(entry.widgetType, entry.widgetColumns, entry.widgetRows,
                            std::move(primary), std::move(secondary), assetPath,
                            &app().gpu(), &app().renderer(), true);
        icon->setAccessibilityLabel(widgetTypeLabel(entry.widgetType));
        icon->setAccessibilityRole(widgetI18n.tr("widget.title", "Widget"));
        icon->setAccessibilityHint(widgetI18n.tr(
            "accessibility.hints.widget",
            "Plus for widget options. Y to move. Minus to change view."));
#ifdef SWITCHU_MENU
        // A on the recently-played tile starts that game, which is what the tile
        // is for. It resolves the real application first: the launcher must never
        // be handed the synthetic widget id, which is what recreated the menu.
        // Every other widget stays inert; their actions live on Plus.
        if (entry.widgetType == switchu::widgets::WidgetType::RecentlyPlayed) {
            GlossyIcon* rawWidget = icon.get();
            icon->setOnActivate([this, rawWidget]() {
                const auto& activity = m_widgetStore.recentActivity();
                if (activity.titleId == 0)
                    return;
                const auto found = std::find_if(
                    m_allApps.begin(), m_allApps.end(),
                    [&activity](const AppEntry& app) {
                        return app.titleId == activity.titleId;
                    });
                if (found == m_allApps.end())
                    return;
                activateApplication(rawWidget, &(*found), found->titleId,
                                    found->title);
            });
        }
#endif
        DebugLog::log("[widget-tile] id=%u type=%d span=%dx%d",
                      entry.widgetId, static_cast<int>(entry.widgetType),
                      entry.widgetColumns, entry.widgetRows);
        return icon;
    }

    icon->setTag("glossy_icon");
    icon->setFont(&m_fontNormal);
    icon->setTitle(entry.title);
    icon->setTitleId(entry.titleId);
    icon->setAccessibilityLabel(entry.title);
    auto& i18n = nxui::I18n::instance();
    icon->setAccessibilityRole(entry.isGameCard()
        ? i18n.tr("accessibility.roles.game_card", "game card")
        : i18n.tr("accessibility.roles.game", "game"));
    icon->setAccessibilityHint(entry.isLaunchable()
        ? i18n.tr("accessibility.hints.game_launchable", "A to launch. X for options. Y to move. ZL or ZR to change page.")
        : i18n.tr("accessibility.hints.game_blocked", "A to show why this item is blocked."));
    // Texture is set by IconStreamer::onPageChanged() -- not here.
    icon->setCornerRadius(m_theme.iconCornerRadius);
    icon->setLoadingColor(m_theme.cursorNormal);
    icon->setIsGameCard(entry.isGameCard());
    icon->setGameCardTexture(&m_gameCardTex);
    icon->setIsUsb(entry.isUsb);
    icon->setUsbTexture(&m_usbBadgeTex);
    icon->setNotLaunchable(!entry.isLaunchable());
    icon->setFavorite(entry.isFavorite);
    icon->setPlaytimeBadge(playtimeBadgeFor(entry));
    icon->setGridSpan(entry.widgetColumns, entry.widgetRows);
    bool isExpanded = false;
    if (m_appLayoutMode == AppLayoutMode::Grid && (entry.widgetColumns > 1 || entry.widgetRows > 1)) {
        isExpanded = true;
    } else if (m_appLayoutMode == AppLayoutMode::Metro) {
        auto it = m_config.metroTileSpans.find(entry.titleId);
        if (it != m_config.metroTileSpans.end()) {
            isExpanded = (it->second.first > 1 || it->second.second > 1);
        }
    }
    if (isExpanded) {
        const auto artwork = m_gameArtwork.find(entry.titleId);
        if (artwork != m_gameArtwork.end())
            icon->setWideGameTextures(artwork->second.hero.get(),
                                      artwork->second.logo.get(),
                                      artwork->second.icon.get());
    }

#ifdef SWITCHU_MENU
    if (suspendedGridId() != 0 && entry.titleId == suspendedGridId())
        icon->setSuspended(true);

    GlossyIcon* raw = icon.get();
    icon->setOnActivate([this, raw]() {
        switchu::smi::LaunchTransitionTrace transitionTrace{};
        transitionTrace.activation_tick = armGetSystemTick();
        uint64_t tid = raw->titleId();
        if (gridTitleSuspended(tid)) {
            transitionTrace.user_selected_tick = transitionTrace.activation_tick;
            const std::string resumeTitle = raw->title();
            auto continueResume = [this, tid, resumeTitle]() {
                resumeSuspendedApplication(tid, resumeTitle);
            };
#ifdef SWITCHU_RESUME_FAILURE_TEST
            m_audio.playSfx(Sfx::ModalShow);
            m_dialogReturnFocus = raw;
            DebugLog::log("[diagnostic-resume] dialog armed tid=%016lX", tid);
            m_dialog->show(
                "Resume recovery test",
                "DIAGNOSTIC BUILD. Failure recovery keeps the suspended title "
                "alive. After OmniLaunch returns, select it again and choose Resume selected.",
                {
                    {"Resume selected", [continueResume]() mutable {
                        continueResume();
                    }, true},
                    {"Failure recovery", [this, tid, transitionTrace]() mutable {
                        auto failureTrace = transitionTrace;
                        const uint64_t now = armGetSystemTick();
                        failureTrace.animation_complete_tick = now;
                        failureTrace.recency_commit_complete_tick = now;
                        DebugLog::log(
                            "[diagnostic-resume] requesting synthetic foreground failure tid=%016lX",
                            tid);
                        m_launcher.resumeApplicationFailureDiagnostic(failureTrace);
                    }, true},
                    {"Cancel", []() {}, true},
                },
                0,
                {});
            focusManager().setFocus(m_dialog.get());
#else
            continueResume();
#endif
        } else {
            AppEntry* entry = nullptr;
            int entryIndex = findTitleIndex(tid);
            if (entryIndex >= 0)
                entry = &m_model.at(entryIndex);
            if (entry && !entry->isLaunchable()) {
                m_audio.playSfx(Sfx::ModalShow);
                m_dialogReturnFocus = raw;
                std::string reason;
                auto& i18n = nxui::I18n::instance();
                if (entry->isGameCardNotInserted())
                    reason = i18n.tr("error.gamecard_not_inserted", "Game card is not inserted.");
                else if (entry->needsVerify())
                    reason = i18n.tr("error.needs_verify", "Game data needs verification.");
                else if (entry->needsUpdate())
                    reason = i18n.tr("error.needs_update", "A required update is available.");
                else if (!entry->hasContents())
                    reason = i18n.tr("error.no_contents", "Game data is missing.");
                else
                    reason = i18n.tr("error.cannot_launch", "This game cannot be launched.");
                m_dialog->show(
                    i18n.tr("error.title", "Cannot Launch"),
                    reason,
                    {{i18n.tr("button.ok", "OK"), [this]() {}, true}},
                    0, {}
                );
                focusManager().setFocus(m_dialog.get());
                return;
            }
            if (m_launcher.suspendedTitleId() != 0) {
                showSuspendedCloseDialog();
                return;
            }

            nxui::Rect   fr   = raw->focusRect();
            const nxui::Texture* tex = raw->texture();
            float  cr   = raw->cornerRadius();
            nxui::Color  base = m_theme.panelBase;
            nxui::Color  bord = m_theme.panelBorder;
            const std::string launchTitle = raw->title();
            auto startLaunch = [this, raw, fr, tex, cr, base, bord, tid,
                                 launchTitle, transitionTrace](AccountUid uid) mutable {
                transitionTrace.user_selected_tick = armGetSystemTick();
                // Ask the persistent daemon to touch NS and ensure title save
                // data while this process renders the acknowledgement. The
                // final launch command remains authoritative and repeats this
                // work if the bounded preflight cannot be reused safely.
                m_launcher.prepareApplication(tid, uid, transitionTrace);
                auto continueLaunch = [this, fr, tex, cr, base, bord, tid, uid,
                                       launchTitle, transitionTrace]() mutable {
                    themeshop::http::cancelPendingRequests();
                    // Persist recency while the visual acknowledgement runs.
                    // The handoff still waits for this write and SD commit,
                    // preserving the existing durability guarantee without
                    // putting all of their latency after the animation.
                    if (m_configSaveFuture.valid())
                        m_configSaveFuture.get();
                    const std::uint64_t openedAt = m_config.nextLastOpenedAt();
                    m_config.noteOpened(tid, openedAt);
                    m_configSaveFuture = m_threadPool.submit(
                        [cfg = m_config, tid, openedAt]() {
                            if (!cfg.save())
                                DebugLog::log("[menu] could not save last-opened title=%016lX", tid);
                            switchu::commitSdCard("last opened");
                            DebugLog::log("[menu] last-opened title=%016lX at=%llu", tid,
                                         (unsigned long long)openedAt);
                        });
                    commitLaunchRecency(tid, launchTitle);
                    transitionTrace.recency_submit_tick = armGetSystemTick();

                    // PoloNX #104: the frame on screen is saved first, so the menu can show
                    // it the moment HOME brings it back, before it has rebuilt itself.
                    scheduleLeaveCapture([this, fr, tex, cr, base, bord, tid, uid,
                                          transitionTrace]() mutable {
                        m_audio.playSfx(Sfx::LaunchGame);
                        m_launchAnim->start(fr, tex, cr, base, bord, tid, uid,
                            [this, transitionTrace](uint64_t id, AccountUid u) mutable {
                                transitionTrace.animation_complete_tick = armGetSystemTick();
                                if (m_configSaveFuture.valid())
                                    m_configSaveFuture.get();
                                transitionTrace.recency_commit_complete_tick = armGetSystemTick();
                                m_launcher.launchApplication(id, u, transitionTrace);
                            });
                    }, tid);
                };

#ifdef SWITCHU_PREFLIGHT_EDGE_TEST
                m_audio.playSfx(Sfx::ModalShow);
                m_dialogReturnFocus = raw;
                m_preflightEdgePending = true;
                m_preflightEdgeLockObserved = false;
                DebugLog::log(
                    "[diagnostic-preflight-edge] dialog armed tid=%016lX",
                    tid);
                m_dialog->show(
                    "Preflight edge test",
                    "DIAGNOSTIC BUILD. Sleep test: leave this open, press POWER, "
                    "wake and unlock, then choose Launch selected. Failure test: "
                    "choose Failure recovery and wait for the menu to return.",
                    {
                        {"Launch selected", [this, continueLaunch]() mutable {
                            DebugLog::log(
                                "[diagnostic-preflight-edge] launch after wake observed=%d",
                                m_preflightEdgeLockObserved ? 1 : 0);
                            m_preflightEdgePending = false;
                            m_preflightEdgeLockObserved = false;
                            continueLaunch();
                        }, true},
                        {"Failure recovery", [this, tid, uid, transitionTrace]() mutable {
                            auto failureTrace = transitionTrace;
                            const uint64_t now = armGetSystemTick();
                            failureTrace.animation_complete_tick = now;
                            failureTrace.recency_commit_complete_tick = now;
                            m_preflightEdgePending = false;
                            m_preflightEdgeLockObserved = false;
                            DebugLog::log(
                                "[diagnostic-preflight-edge] requesting synthetic failure tid=%016lX",
                                tid);
                            m_launcher.launchApplicationFailureDiagnostic(
                                tid, uid, failureTrace);
                        }, true},
                        {"Cancel", [this]() {
                            m_preflightEdgePending = false;
                            m_preflightEdgeLockObserved = false;
                        }, true},
                    },
                    0,
                    [this]() {
                        m_preflightEdgePending = false;
                        m_preflightEdgeLockObserved = false;
                    });
                focusManager().setFocus(m_dialog.get());
#else
                continueLaunch();
#endif
            };
            if (entry) {
                if (!entry->startupUserKnown) {
                    entry->startupUserAccount = 1;
                    entry->startupUserAccountOption = 0;
                    entry->userRequired = true;
                }
                DebugLog::log("[launcher] user decision tid=%016lX startup_user=%u option=%u interactive_user=%d",
                              tid,
                              (unsigned)entry->startupUserAccount,
                              (unsigned)entry->startupUserAccountOption,
                              entry->userRequired ? 1 : 0);

                if (entry->startupUserAccount == 0) {
                    AccountUid emptyUid = {};
                    DebugLog::log("[launcher] skipping user select: NACP StartupUserAccount=None");
                    startLaunch(emptyUid);
                    return;
                }

                // "Ask who's playing" (shared with Cards): with more than one
                // user, go straight to the picker, as Cards does.
                bool askUser = false;
                if (m_config.cardsAskUser && m_userSelect) {
                    s32 userCount = 0;
                    AccountUid uids[8] = {};
                    askUser = R_SUCCEEDED(accountListAllUsers(uids, 8, &userCount)) && userCount > 1;
                    DebugLog::log("[launcher] ask user enabled users=%d", static_cast<int>(userCount));
                }

                if (!askUser && m_config.defaultProfileEnabled) {
                    AccountUid defaultUid = {};
                    if (hexToAccountUid(m_config.defaultProfileUid, defaultUid)) {
                        DebugLog::log("[launcher] skipping user select: default profile configured uid[0]=0x%016lX uid[1]=0x%016lX",
                                      defaultUid.uid[0], defaultUid.uid[1]);
                        startLaunch(defaultUid);
                        return;
                    }
                    DebugLog::log("[launcher] default profile enabled but uid is invalid");
                }

                // Ask who's playing is off: start as the HOME user (last opened
                // account, else the first one) instead of falling back to the picker.
                if (!m_config.cardsAskUser) {
                    AccountUid homeUid = {};
                    if (R_FAILED(accountGetLastOpenedUser(&homeUid)) || !accountUidIsValid(&homeUid)) {
                        AccountUid uids[8] = {};
                        s32 count = 0;
                        if (R_SUCCEEDED(accountListAllUsers(uids, 8, &count)) && count > 0)
                            homeUid = uids[0];
                    }
                    if (accountUidIsValid(&homeUid)) {
                        DebugLog::log("[launcher] skipping user select: ask user off, HOME user uid[0]=0x%016lX",
                                      homeUid.uid[0]);
                        startLaunch(homeUid);
                        return;
                    }
                }

                AccountUid silentUid = {};
                const bool networkRequired = entry->startupUserAccount == 2;
                Result silentRc = askUser ? MAKERESULT(Module_Libnx, LibnxError_NotFound)
                                          : accountTrySelectUserWithoutInteraction(&silentUid, networkRequired);
                DebugLog::log("[launcher] TrySelectUserWithoutInteraction network_required=%d rc=0x%X uid_valid=%d uid[0]=0x%016lX uid[1]=0x%016lX",
                              networkRequired ? 1 : 0,
                              silentRc,
                              accountUidIsValid(&silentUid) ? 1 : 0,
                              silentUid.uid[0],
                              silentUid.uid[1]);
                if (R_SUCCEEDED(silentRc) && accountUidIsValid(&silentUid)) {
                    DebugLog::log("[launcher] skipping user select: silent account selection succeeded");
                    startLaunch(silentUid);
                    return;
                }

                if (!askUser && !entry->userRequired) {
                    AccountUid emptyUid = {};
                    DebugLog::log("[launcher] skipping user select fallback: startup_user=%u option=%u did not require interactive picker",
                                  (unsigned)entry->startupUserAccount,
                                  (unsigned)entry->startupUserAccountOption);
                    startLaunch(emptyUid);
                    return;
                }
            }
            if (m_userSelect) {
                bool usersLoaded = m_userSelect->loadUsers(app().gpu(), app().renderer());
                DebugLog::log("[UserSelect] lazy load result=%d", usersLoaded ? 1 : 0);
                if (usersLoaded)
                    m_audio.playSfx(Sfx::ModalShow);
            }
            // The picker joins the overlay tree at startup, while the dossier,
            // gallery and mods screens are created on demand and land after it.
            // Once any of those exists it covers the picker, which then takes
            // focus without ever being drawn: the grid appears frozen under a
            // menu nobody can see. Move it back to the end before showing.
            raiseOverlay(m_userSelect);
            m_userSelect->showUserSelect([startLaunch](AccountUid uid) mutable { startLaunch(uid); });
            focusManager().setFocus(m_userSelect.get());
        }
    });
#else
    icon->setOnActivate([this]() {
        m_audio.playSfx(Sfx::Activate);
    });
#endif
    return icon;
}

void WiiUMenuApp::buildGrid() {
    reloadThemePresets();
    applyAutoThemeConfig();

    m_activePresetName = m_config.themePreset;

    // If automatic day/night switching is enabled, let it pick the startup
    // preset before any widget is built, so the correct theme is applied in one
    // pass instead of rebuilding after the fact. evaluate() consumes the current
    // phase, so onUpdate won't re-trigger until the phase actually changes.
    {
        const auto snapshot = m_clockService.refresh();
        if (auto desired = m_autoTheme.evaluate(snapshot)) {
            if (findPresetPtr(*desired)) {
                m_activePresetName = *desired;
                m_config.themePreset = *desired;
            }
        }
    }

    ThemePreset* preset = findPresetPtr(m_activePresetName);
    if (!preset) {
        m_activePresetName = "builtin:Default Dark";
        preset = findPresetPtr(m_activePresetName);
    }
    if (!preset) {
        m_activePresetName = "Default Dark";
        preset = findPresetPtr(m_activePresetName);
    }

    if (preset)
        m_activePresetName = preset->id.empty() ? preset->name : preset->id;

    m_activeColors = preset->colors;
    m_activeMode = preset->mode;

    m_effectivePreset = buildEffectiveThemePreset();
    m_theme = m_effectivePreset.toTheme();
    overrideThemeText();

    m_background = std::make_shared<WaraWaraBackground>();
    m_background->setRect({0, 0, 1280, 720});
    m_gameArtworkBackdrop = std::make_shared<GameArtworkBackdrop>();
    m_gameArtworkBackdrop->setRect({0, 0, 1280, 720});
    m_gameArtworkBackdrop->setArtworkOpacityScale(m_config.steamGridDbOpacity);
    applyThemeResources(m_effectivePreset);
    // A start-up still prefetch the theme did not ask for is not kept.
    WaraWaraBackground::dropPrefetchedStill();

    // Compose the model the same way every later rebuild does. buildGrid() used
    // m_model straight from the loader, which is the raw slot arrangement: real
    // entries wherever the saved layout puts them and empty slots in between.
    // The grid view hides that, but the dynamic line renders slot order, so a
    // restart into the line put the focused title next to empty slots and drew
    // nothing on either side of it, with no folders or widgets. buildRootFolderModel()
    // merges folders and widgets and compacts the result for the line.
    m_model = buildRootFolderModel();
    // AppListLoader::finalize() seeded the streamer from the loader's model, so
    // replacing that model above leaves the streamer's title table indexed
    // against the old arrangement. It then looked up the wrong entry for every
    // icon: the log showed only native titles 0..6 ever scheduled and no
    // homebrew at all, because the compacted line puts them at indices the old
    // table holds zeros for. applyDisplayModel() reconciles for exactly this
    // reason on every later rebuild; boot has to do it too.
    {
        std::vector<std::uint64_t> titleIds;
        titleIds.reserve(static_cast<std::size_t>(std::max(0, m_model.count())));
        for (int i = 0; i < m_model.count(); ++i) {
            const auto& entry = m_model.at(i);
            titleIds.push_back(entry.isApplication() ? entry.titleId : 0);
        }
        m_iconStreamer.reconcileTitleIds(titleIds);
    }

    std::vector<std::shared_ptr<GlossyIcon>> icons;
    icons.reserve(static_cast<size_t>(m_model.count()));
    for (int i = 0; i < m_model.count(); ++i)
        icons.push_back(makeIcon(m_model.at(i)));

    GridLayoutMetrics gridMetrics = computeGridLayoutMetrics();

    m_grid = std::make_shared<IconGrid>();
    m_grid->setItemScale(static_cast<float>(std::clamp(m_config.iconScalePercent, 80, 130)) / 100.f);
    m_grid->setRect({kGridRectX, kGridRectY, kGridRectW, kGridRectH});
    m_grid->setThreadPool(&m_threadPool);
    // buildGrid() creates the grid and calls setup() directly, without going
    // through applyDisplayModel(), which is the only other place that sets this.
    // The grid therefore stayed in its default page mode after a restart while
    // m_appLayoutMode said dynamic line, and setup() laid the icons out as pages
    // and bound page navigation for a view the rest of the menu treated as a
    // line. That is the restart with no working selection: the two disagreed
    // from the first frame, which is exactly the mismatch setAppLayoutMode()
    // guards against when it compares m_grid->layoutMode() with its argument.
    m_grid->setLayoutMode(m_appLayoutMode);
    // The line is a ring, so the streamer's window has to wrap with it.
    m_iconStreamer.setRingMode(isCarouselLayout());
    if (m_appLayoutMode == AppLayoutMode::Xmb) {
        updateGridXmbContext();
    } else if (m_appLayoutMode == AppLayoutMode::List) {
        updateGridListContext();
    } else if (m_appLayoutMode == AppLayoutMode::Metro) {
        updateGridMetroContext();
    } else if (m_appLayoutMode == AppLayoutMode::Cards) {
        updateGridCardsContext();
    }
    m_grid->setup(std::move(icons),
                  std::clamp(m_config.gridColumns, 3, 8),
                  std::clamp(m_config.gridRows, 2, 5),
                  gridMetrics.cellW, gridMetrics.cellH,
                  gridMetrics.padX, gridMetrics.padY);

    m_cursor = std::make_shared<SelectionCursor>();
    m_pointerCursor = std::make_shared<SelectionCursor>();
    m_pointerCursor->setVisible(false);

    m_clock = std::make_shared<DateTimeWidget>();
    m_clock->setSize(150, 62);
    m_clock->setMarginTop(14.f);
    m_clock->setMarginLeft(24.f);
    m_clock->setFont(&m_fontNormal);
    m_clock->setSmallFont(&m_fontSmall);
    m_clock->setClockService(&m_clockService);
    m_clock->setUse12HourClock(m_config.clockUse12Hour);
    m_clock->setCornerRadius(m_theme.cellCornerRadius);
    m_clock->setForceLiquidGlass(true);
    m_clock->setBlurEnabled(false);

    m_battery = std::make_shared<BatteryWidget>();
    m_battery->setMarginTop(14.f);
    m_battery->setMarginRight(24.f);
    m_battery->setSize(150, 62);
    m_battery->setFont(&m_fontSmall);
    m_battery->setCornerRadius(m_theme.cellCornerRadius);
    m_battery->setForceLiquidGlass(true);
    m_battery->setBlurEnabled(false);

    buildUserAvatarBar(!m_fastReturnRequested);

    m_titlePill = std::make_shared<TitlePillWidget>();
    const float initPillY = (m_appLayoutMode == AppLayoutMode::Deck) ? 275.f
                          : (m_appLayoutMode == AppLayoutMode::Cover) ? 545.f
                          : 630.f;
    m_titlePill->setPosition(0, initPillY);
    m_titlePill->setTargetY(initPillY, true);
    m_titlePill->setFont(&m_fontNormal);
    m_titlePill->setPadding(9.f, 22.f, 9.f, 22.f);
    m_titlePill->setForceLiquidGlass(true);
    m_titlePill->setBlurEnabled(false);

    m_pageIndicator = std::make_shared<PageIndicator>();
    m_pageIndicator->setRect({0, 685.f, 1280.f, 28.f});
    m_pageIndicator->setTheme(&m_theme);
    m_pageIndicator->setForceLiquidGlass(true);
    m_pageIndicator->setBlurEnabled(false);

    m_launchAnim = std::make_shared<LaunchAnimation>();

    m_folderZoom = std::make_shared<FolderZoom>();
    m_folderZoom->setRect({0, 0, 1280, 720});

    m_userSelect = std::make_shared<OverlayDialog>();
    m_userSelect->setFont(&m_fontNormal);
    m_userSelect->setSmallFont(&m_fontSmall);
    m_userSelect->setTheme(&m_theme);
    m_userSelect->setAccessibilitySpeechPreferences(m_config.accessibilitySpeakHints,
                                                    m_config.accessibilitySpeakPosition);
    m_userSelect->onNavigateSfx([this]() { m_audio.playSfx(Sfx::Navigate); });
    m_userSelect->onActivateSfx([this]() { m_audio.playSfx(Sfx::Activate); });
    m_userSelect->onCloseSfx([this]() { m_audio.playSfx(Sfx::ModalHide); });
    m_userSelect->onAccessibilityAnnouncement([this](const std::string& text) {
        m_accessibility.announce(text);
    });
    m_userSelect->onAccessibilityStructuredAnnouncement([this](const std::string& context,
                                                               const std::string& position,
                                                               const std::string& summary,
                                                               bool forceRepeat,
                                                               bool forceContext) {
        m_accessibility.announceStructuredFocus(context, position, summary, forceRepeat, forceContext);
    });

    m_dialog = std::make_shared<OverlayDialog>();
    m_dialog->setFont(&m_fontNormal);
    m_dialog->setSmallFont(&m_fontSmall);
    m_dialog->setTheme(&m_theme);
    m_dialog->setAccessibilitySpeechPreferences(m_config.accessibilitySpeakHints,
                                                m_config.accessibilitySpeakPosition);
    m_dialog->onNavigateSfx([this]() { m_audio.playSfx(Sfx::Navigate); });
    m_dialog->onActivateSfx([this]() { m_audio.playSfx(Sfx::Activate); });
    m_dialog->onCloseSfx([this]() { m_audio.playSfx(Sfx::ModalHide); });
    m_dialog->onAccessibilityAnnouncement([this](const std::string& text) {
        m_accessibility.announce(text);
    });
    m_dialog->onAccessibilityStructuredAnnouncement([this](const std::string& context,
                                                           const std::string& position,
                                                           const std::string& summary,
                                                           bool forceRepeat,
                                                           bool forceContext) {
        m_accessibility.announceStructuredFocus(context, position, summary, forceRepeat, forceContext);
    });

    m_progressDialog = std::make_shared<ProgressDialog>();
    m_progressDialog->setFont(&m_fontNormal);
    m_progressDialog->setSmallFont(&m_fontSmall);
    m_progressDialog->setTheme(&m_theme);

    app().renderer().setBoxWireframeEnabled(m_showWireframe);

    wireFocusCallback();
    m_grid->onFocusChanged([this](nxui::Widget* w) {
        if (w) focusManager().setFocus(w);
    });
    m_grid->onPageSwitched([this]() {
        if (m_editMode && m_editTargetIndex >= 0) {
            const int perPage = std::max(1, m_grid->iconsPerPage());
            const int local = m_editTargetIndex % perPage;
            m_editTargetIndex = m_grid->currentPage() * perPage + local;
            if (m_editTargetIndex >= m_model.count())
                m_editTargetIndex = std::max(0, m_model.count() - 1);
            if (m_editGhostIcon)
                m_editGhostTargetRect = m_grid->gridSpanRect(
                    m_editTargetIndex,
                    m_editGhostIcon->gridSpanColumns(),
                    m_editGhostIcon->gridSpanRows());
        }
        // Stream icon textures for the new page.
        pumpIconStreamer();
        auto* target = m_grid->focusManager().current();
        if (target)
            focusManager().setFocus(target);
        updateCursor();
    });

    // Prefer the leave-frame session from the last title launch/resume so the
    // live UI matches the splash. System applets do not rewrite that cache.
    bool restoredLeaveSession = false;
#ifdef SWITCHU_MENU
    if (m_leaveSession.valid) {
        restoreLeaveSession();
        restoredLeaveSession = true;
    } else {
        // A suspended game is the better anchor when there is one: it is where
        // the person actually was. The remembered page covers everything else --
        // a game closed rather than suspended, an applet, the menu restarting.
        std::uint64_t pageAnchor = suspendedGridId();
        if (pageAnchor == 0)
            pageAnchor = m_config.lastPageTitleId;

        int initialPage = 0;
        if (pageAnchor != 0) {
            int anchorIndex = findTitleIndex(pageAnchor);
            if (anchorIndex >= 0) {
                if (isCarouselLayout()) {
                    m_grid->focusGlobalIndex(anchorIndex);
                } else if (m_grid->iconsPerPage() > 0) {
                    initialPage = anchorIndex / m_grid->iconsPerPage();
                    if (initialPage > 0)
                        m_grid->setPage(initialPage);
                }
            }
        }
    }
#endif

    const bool returningFromSuspendedApp = m_launcher.suspendedTitleId() != 0;
    if (returningFromSuspendedApp) {
        m_deferredInitialAssetFrames = 3;
        DebugLog::log("[init] return path: deferring initial icon/sidebar uploads (3 frames)");
    } else {
        // Load textures for the initial visible page/row.
        pumpIconStreamer();
    }

    if (returningFromSuspendedApp) {
        for (auto& icon : m_grid->allIcons())
            icon->forceVisible();
        m_returnFadeTimer = 0.f;
    } else {
        m_grid->startAppearAnimation();
    }
    if (m_tutorialStartupFade) {
        m_tutorialStartupFadeTimer = kTutorialStartupFadeDur;
        const std::uint64_t frequency = armGetSystemTickFreq();
        m_tutorialStartupFadeDeadlineTick = armGetSystemTick() +
            static_cast<std::uint64_t>(
                kTutorialStartupFadeDur * static_cast<float>(frequency));
    } else {
        m_tutorialStartupFadeDeadlineTick = 0;
    }

    SidebarManager::Actions sidebarActions;
#ifdef SWITCHU_MENU
    // HomeNX Classic: the first sidebar button opens Sphaira (falls back to the
    // Album when no sphaira.nro is on the SD card).
    sidebarActions.onAlbum = [this]() {
        if (m_launcher.suspendedTitleId() != 0) {
            showSuspendedCloseDialog();
            return;
        }
        for (const char* path : {"sdmc:/switch/sphaira/sphaira.nro", "sdmc:/switch/sphaira.nro"}) {
            std::error_code ec;
            if (std::filesystem::exists(path, ec)) {
                launchHomebrewNro(path, "Sphaira");
                return;
            }
            if (ec) {
                showHomebrewLaunchFailed();
                return;
            }
        }
        m_launcher.launchAlbum();
    };
    sidebarActions.onMiiEditor   = [this]() { m_launcher.launchMiiEditor(); };
    sidebarActions.onControllers = [this]() { m_launcher.launchControllerPairing(); };
#else
    sidebarActions.onAlbum       = [this]() { m_audio.playSfx(Sfx::Activate); };
    sidebarActions.onMiiEditor   = [this]() { m_audio.playSfx(Sfx::Activate); };
    sidebarActions.onControllers = [this]() { m_audio.playSfx(Sfx::Activate); };
#endif
    sidebarActions.onDiscord     = [this]() { openDiscordPanel(); };
    sidebarActions.onNews        = [this]() { openNews(); };
    sidebarActions.onNextendo    = [this]() {
        std::string outMsg;
        const int res = m_homeCore.nextendo().openNextendoApp(m_homeCore, outMsg);
        auto& i18n = nxui::I18n::instance();
        if (res == 1 && m_progressDialog) {
            m_nextendoDownloadingActive = true;
            m_progressDialog->setTheme(&m_theme);
            raiseOverlay(m_progressDialog);
            m_progressDialog->show("Nextendo", i18n.tr("cards.nextendo_getting", "Baixando o app do Nextendo (Prelude)..."), 0.f);
            focusManager().setFocus(m_progressDialog.get());
        } else if (res < 0 && m_dialog) {
            m_audio.playSfx(Sfx::ModalShow);
            m_dialog->show("Nextendo", i18n.tr(("cards." + outMsg).c_str(), outMsg.c_str()),
                           {{i18n.tr("button.ok", "OK"), [] {}, true}}, 0, {});
            focusManager().setFocus(m_dialog.get());
        }
    };
    // The Cards HOME, same live switch the OmniLaunch menu offers.
    sidebarActions.onToggle      = [this]() { m_frontendSwitchQueued = true; };
    sidebarActions.onSocial      = [this]() { openFriends(); };
    sidebarActions.onSettings = [this]() {
        m_audio.playSfx(Sfx::ModalShow);
        createSettings();
        if (m_settings) {
            m_settingsReturnFocus = m_sidebar.settingsButton();
            m_navigator.navigate(switchu::navigation::Route::Settings);
            if (m_themeShop && m_themeShop->isActive())
                m_themeShop->hide();
            m_settings->show();
            focusManager().setFocus(m_settings.get());
        }
    };
    sidebarActions.onSleep = [this]() {
        if (!m_dialog) return;
        auto& i18n = nxui::I18n::instance();
        m_audio.playSfx(Sfx::ModalShow);
        m_dialogReturnFocus = focusManager().current();
        m_dialog->show(
            i18n.tr("power.title", "Power"),
            i18n.tr("power.choose_action", "Choose a power action."),
            {
                {i18n.tr("button.cancel", "Cancel"), [this]() {  }, true},
                {i18n.tr("power.sleep", "Sleep"), [this]() {
#ifdef SWITCHU_MENU
                    m_audio.playSfx(Sfx::ConfirmPositive);
                    m_homeCore.enterSleep();
#else
                    m_audio.playSfx(Sfx::ConfirmPositive);
                    app().requestExit();
#endif
                }, true},
                {i18n.tr("power.shutdown", "Shutdown"), [this]() {
#ifdef SWITCHU_MENU
                    m_audio.playSfx(Sfx::ConfirmPositive);
                    m_launcher.shutdown();
#else
                    m_audio.playSfx(Sfx::ConfirmPositive);
                    app().requestExit();
#endif
                }, true},
                {i18n.tr("power.reboot", "Reboot"), [this]() {
#ifdef SWITCHU_MENU
                    m_audio.playSfx(Sfx::ConfirmPositive);
                    m_launcher.reboot();
#else
                    m_audio.playSfx(Sfx::ConfirmPositive);
                    app().requestExit();
#endif
                }, true},
                {i18n.tr("power.hekate", "Reboot to Hekate"), [this]() {
#ifdef SWITCHU_MENU
                    std::string error;
                    if (hekate::prepareMenuReboot(error)) {
                        m_audio.playSfx(Sfx::ConfirmPositive);
                        m_launcher.reboot();
                    } else {
                        auto& t = nxui::I18n::instance();
                        m_audio.playSfx(Sfx::ModalShow);
                        m_dialog->show(
                            t.tr("power.hekate_failed_title", "Cannot restart to Hekate"),
                            error,
                            {{t.tr("button.ok", "OK"), []() {}, true}},
                            0,
                            {}
                        );
                        focusManager().setFocus(m_dialog.get());
                    }
#else
                    m_audio.playSfx(Sfx::ConfirmPositive);
                    app().requestExit();
#endif
                }, true}
            },
            0,
            {}
        );
        focusManager().setFocus(m_dialog.get());
    };
    m_showPowerDialog = sidebarActions.onSleep;
    sidebarActions.onMiiverse = [this]() {
        m_audio.playSfx(Sfx::ModalShow);
        m_fastReturnRequested = false;
        createThemeShop();
        if (!m_themeShop) return;
        m_themeShopReturnFocus = m_sidebar.themeShopButton();
        m_navigator.navigate(switchu::navigation::Route::ThemeShop);
        if (m_settings && m_settings->isActive())
            m_settings->hide();
        m_themeShop->beginStateRefreshBatch();
        publishUpdateState();
        refreshThemeShopState(false);
        m_themeShop->endStateRefreshBatch();
        // Capture only the first visible frames. The base overlay records the
        // backdrop, glass, content, and cursor command-build costs so the
        // remaining Theme Shop opening spike can be measured safely.
        m_themeShop->requestRenderDiagnostics(8);
        m_themeShop->setLayoutModeState(m_appLayoutMode);
        m_themeShop->show();
        focusManager().setFocus(m_themeShop.get());
    };

    m_sidebarActions = sidebarActions;
    m_sidebar.setColumnScale(static_cast<float>(std::clamp(m_config.sidebarScalePercent, 80, 130)) / 100.f);
    m_sidebar.setThreadPool(&m_threadPool);
    m_sidebar.build(app().gpu(), app().renderer(), SD_ASSETS, m_sidebarActions, m_config.sidebarOrder);
    if (!returningFromSuspendedApp) {
        m_sidebar.reloadAssets(app().gpu(), app().renderer(), SD_ASSETS,
                               resolveThemeAssetPath(m_effectivePreset, m_effectivePreset.icons.basePath));
    }

    // Prefetch activity log data in background so opening it is instantaneous.
    // On fast return, defer further so pdm queries do not contend with daemon catalog sync.
    // It starts from onUpdate once the visible icons are loaded (or after a
    // few seconds): its pdm queries share the two pool workers with the icon
    // decodes, and running first they held the grid on loading spinners.
    if (!m_fastReturnRequested) {
        m_activityPrefetchPending = true;
        m_activityPrefetchWait = 0.f;
    }

    wireGlobalActions();
    applyTheme();

    auto& root = rootBox();
    root.clearChildren();

    m_bgLayer = std::make_shared<nxui::Box>();
    m_bgLayer->setRect({0, 0, 1280, 720});
    m_bgLayer->setTag("bgLayer");
    m_bgLayer->setWireframeEnabled(false);
    m_bgLayer->addChild(m_background);
    m_bgLayer->addChild(m_gameArtworkBackdrop);

    m_contentLayer = std::make_shared<nxui::Box>();
    m_contentLayer->setRect({0, 0, 1280, 720});
    m_contentLayer->setTag("contentLayer");
    m_contentLayer->setWireframeEnabled(false);

    m_folderBackdrop = std::make_shared<FolderBackdrop>();
    m_folderBackdrop->setRect({0, 0, 1280, 720});
    m_folderBackdrop->setVisible(false);

    // Never constructed until now. The pointer was declared, added to the
    // content layer, and driven every frame by showFocusedSteamGridDbArtwork(),
    // which returns at its first line on a null pointer -- so showTitle() has
    // never run once and this widget has never drawn anything. It owns the
    // SteamGridDB hero, its gradient, and the logo above the row in the dynamic
    // line view, which is the logo reported as missing after the artwork was
    // confirmed downloaded. The wallpaper behind the grid comes from
    // GameArtworkBackdrop instead, which is why nothing looked obviously absent.
    m_steamGridDbBackdrop = std::make_shared<SteamGridDbBackdrop>(
        app().gpu(), app().renderer(), &m_threadPool);
    m_steamGridDbBackdrop->setRect({0, 0, 1280, 720});
    m_steamGridDbBackdrop->setLayoutMode(m_appLayoutMode);
    m_steamGridDbShownState = -1;
    m_steamGridDbBackdrop->setEnabled(steamGridDbArtworkAllowedHere());
    m_steamGridDbBackdrop->setArtworkOpacityScale(m_config.steamGridDbOpacity);

    m_folderHeader = std::make_shared<nxui::GlassPanel>();
    m_folderHeader->setRect({410.f, 78.f, 460.f, 58.f});
    m_folderHeader->setCornerRadius(22.f);
    m_folderHeader->setLiquidGlassEnabled(true);
    m_folderHeader->setForceLiquidGlass(true);
    m_folderHeader->setBlurEnabled(false);
    m_folderHeader->setVisible(false);
    m_folderHeaderLabel = std::make_shared<nxui::Label>("");
    // nxui child rectangles are screen-space; using {18, 6} placed this
    // label outside its bubble in the upper-left corner.
    m_folderHeaderLabel->setRect({428.f, 84.f, 424.f, 46.f});
    m_folderHeaderLabel->setFont(&m_fontNormal);
    m_folderHeaderLabel->setScale(0.66f);
    m_folderHeaderLabel->setMultiline(true);
    m_folderHeaderLabel->setLineSpacing(1.0f);
    m_folderHeaderLabel->setHAlign(nxui::Label::HAlign::Center);
    m_folderHeaderLabel->setVAlign(nxui::Label::VAlign::Center);
    m_folderHeader->addChild(m_folderHeaderLabel);

    m_topHud = std::make_shared<nxui::Box>(nxui::Axis::ROW);
    m_topHud->setRect({0, 0, 1280, 90});
    m_topHud->setTag("topHud");
    m_topHud->setWireframeEnabled(false);
    m_topHud->setJustifyContent(nxui::JustifyContent::SPACE_BETWEEN);
    m_topHud->setAlignItems(nxui::AlignItems::FLEX_START);
    m_topHud->addChild(m_clock);
    if (m_userAvatarBar)
        m_topHud->addChild(m_userAvatarBar);

    m_topCenterCluster = std::make_shared<nxui::Box>(nxui::Axis::ROW);
    m_topCenterCluster->setTag("topCenterCluster");
    m_topCenterCluster->setWireframeEnabled(false);
    m_topCenterCluster->setAlignItems(nxui::AlignItems::CENTER);
    m_topCenterCluster->setMarginTop(18.f);
    m_topCenterCluster->setShrink(0.f);
    m_topCenterCluster->setGap(12.f);
    m_topCenterCluster->setSize(120.f, 48.f); // media + browser

    m_mediaCenterButton = std::make_shared<widgets::MediaCenterButton>();
    m_mediaCenterButton->setSize(54.f, 48.f);
    m_mediaCenterButton->setMarginTop(0.f);
    m_mediaCenterButton->setShrink(0.f);
    m_mediaCenterButton->onActivate([this]() {
        m_audio.playSfx(Sfx::Activate);
        toggleMediaCenter();
    });
    m_topCenterCluster->addChild(m_mediaCenterButton);

    m_browserButton = std::make_shared<widgets::BrowserButton>();
    m_browserButton->setSize(54.f, 48.f);
    m_browserButton->setMarginTop(0.f);
    m_browserButton->setShrink(0.f);
    m_browserButton->setInstalled(!home::installedBrowserPath().empty());
    m_browserButton->onActivate([this]() {
        m_audio.playSfx(Sfx::Activate);
        openBrowser();
    });
    m_topCenterCluster->addChild(m_browserButton);

    m_powerButton = std::make_shared<widgets::PowerButton>();
    m_powerButton->setSize(54.f, 48.f);
    m_powerButton->setMarginTop(0.f);
    m_powerButton->setShrink(0.f);
    m_powerButton->setVisible(false); // Metro only; see applyMetroPowerButton().
    m_powerButton->onActivate([this]() {
        m_audio.playSfx(Sfx::Activate);
        if (m_showPowerDialog) m_showPowerDialog();
    });
    m_topCenterCluster->addChild(m_powerButton);

    m_topCenterCluster->layout();
    m_topHud->addChild(m_topCenterCluster);

    m_topHud->addChild(m_battery);
    layoutTopHud();

    m_leftSidebar = std::make_shared<nxui::Box>(nxui::Axis::COLUMN);
    m_leftSidebar->setTag("leftSidebar");
    m_leftSidebar->setWireframeEnabled(false);
    for (auto& btn : m_sidebar.leftButtons())
        m_leftSidebar->addChild(btn);

    m_rightSidebar = std::make_shared<nxui::Box>(nxui::Axis::COLUMN);
    m_rightSidebar->setTag("rightSidebar");
    m_rightSidebar->setWireframeEnabled(false);
    for (auto& btn : m_sidebar.rightButtons())
        m_rightSidebar->addChild(btn);

    m_contentLayer->addChild(m_folderBackdrop);
    // Keep live SteamGridDB artwork above the folder's frozen transition
    // snapshot, while still placing it behind every interactive HOME widget.
    m_contentLayer->addChild(m_steamGridDbBackdrop);
    m_contentLayer->addChild(m_folderZoom);
    m_contentLayer->addChild(m_grid);
    m_contentLayer->addChild(m_folderHeader);
    m_contentLayer->addChild(m_leftSidebar);
    m_contentLayer->addChild(m_rightSidebar);
    m_contentLayer->addChild(m_topHud);
    m_contentLayer->addChild(m_titlePill);
    m_contentLayer->addChild(m_pageIndicator);

    const bool isMetro = (m_appLayoutMode == AppLayoutMode::Metro);
    if (m_background)    m_background->setVisible(!isMetro);
    if (m_clock)         m_clock->setVisible(!isMetro);
    if (m_userAvatarBar) m_userAvatarBar->setVisible(!isMetro);
    if (m_battery)       m_battery->setVisible(!isMetro);
    if (m_leftSidebar)   m_leftSidebar->setVisible(!isMetro);
    if (m_rightSidebar)  m_rightSidebar->setVisible(!isMetro);
    if (m_pageIndicator) m_pageIndicator->setVisible(m_appLayoutMode != AppLayoutMode::Xmb && m_appLayoutMode != AppLayoutMode::List && m_appLayoutMode != AppLayoutMode::Cards && !isMetro);
    const bool hidePill = (m_openFolderId == 0) && (m_appLayoutMode == AppLayoutMode::Xmb || m_appLayoutMode == AppLayoutMode::List || m_appLayoutMode == AppLayoutMode::Cards || isMetro);
    if (m_titlePill && hidePill) m_titlePill->setVisible(false);
    if (m_mediaCenterButton) m_mediaCenterButton->setMetroStyle(isMetro);
    if (m_browserButton) m_browserButton->setMetroStyle(isMetro);
    applyMetroPowerButton(isMetro);

    m_overlayLayer = std::make_shared<nxui::Box>();
    m_overlayLayer->setRect({0, 0, 1280, 720});
    m_overlayLayer->setTag("overlayLayer");
    m_overlayLayer->setWireframeEnabled(false);
    m_overlayLayer->addChild(m_cursor);
    m_overlayLayer->addChild(m_userSelect);

    createGameOptions();
    m_steamGridDbPicker = std::make_shared<SteamGridDbPickerScreen>(
        app().gpu(), app().renderer(), m_threadPool);
    m_steamGridDbPicker->setFont(&m_fontNormal);
    m_steamGridDbPicker->setSmallFont(&m_fontSmall);
    m_steamGridDbPicker->setTheme(&m_theme);
    m_steamGridDbPicker->onClosed([this]() {
        if (m_imagePinTargetSlot >= 0 && !m_imagePinApplyPending) {
            const int targetSlot = m_imagePinTargetSlot;
            const auto anchor = m_imagePinAnchor;
            const auto size = m_imagePinSize;
            m_imagePinTargetSlot = -1;
            showWidgetAssetMenu(targetSlot, anchor,
                                switchu::widgets::WidgetType::ImagePin, size);
            return;
        }
        if (m_gameOptions && m_gameOptions->isActive())
            focusManager().setFocus(m_gameOptions.get());
    });
    m_steamGridDbPicker->onSearch([this]() { editSteamGridDbPickerQuery(); });
    m_steamGridDbPicker->onApply(
        [this](const SteamGridDbManager::BrowseResult& browse,
               const SteamGridDbManager::Candidate& candidate) {
            if (m_imagePinTargetSlot >= 0)
                applyImagePinSteamGridDbCandidate(browse, candidate);
            else
                applySteamGridDbCandidate(browse, candidate);
        });
    m_overlayLayer->addChild(m_steamGridDbPicker);

    // One music player for both frontends: the Cards music sheet, hosted here.
    m_mediaCenterScreen = std::make_shared<media::MusicPlayerOverlay>(
        app().gpu(), app().renderer(), m_homeCore.audioServices(), m_config, m_threadPool,
        std::string(SD_ASSETS));
    m_mediaCenterScreen->sheet().onDeleted([this]() {
        reloadMusicTracks();
    });
    m_mediaCenterScreen->sheet().onSfx([this](Sfx s) { m_audio.playSfx(s); });
    m_mediaCenterScreen->sheet().setClassicTheme(&m_theme);
    m_mediaCenterScreen->onClose([this]() {
        // Shuffle, repeat, volume and order change only the config in memory
        // while the player is open; write it once here, in submission order.
        if (m_configSaveFuture.valid())
            m_configSaveFuture.wait();
        m_configSaveFuture = m_threadPool.submit([cfg = m_config]() { cfg.save(); });
        if (m_mediaCenterReturnFocus) {
            focusManager().setFocus(m_mediaCenterReturnFocus);
            m_mediaCenterReturnFocus = nullptr;
        } else if (m_mediaCenterButton) {
            focusManager().setFocus(m_mediaCenterButton.get());
        }
    });
    m_overlayLayer->addChild(m_mediaCenterScreen);
    m_platformPicker = std::make_shared<PlatformPickerScreen>(
        app().gpu(), app().renderer(), m_threadPool);
    m_platformPicker->setFont(&m_fontNormal);
    m_platformPicker->setSmallFont(&m_fontSmall);
    m_platformPicker->setAssetBase(SD_ASSETS);
    m_platformPicker->setTheme(&m_theme);
    m_platformPicker->onClosed([this]() {
        DebugLog::log("[platformpicker] onClosed fired m_platformPickerTitleId=%016llX dialogActive=%d gameDetailsActive=%d",
                      (unsigned long long)m_platformPickerTitleId,
                      (m_dialog && m_dialog->isActive()) ? 1 : 0,
                      (m_gameDetails && m_gameDetails->isActive()) ? 1 : 0);
        // onSelected clears m_platformPickerTitleId before hide(), so a nonzero
        // id identifies only the cancel path. Restore the top active parent,
        // never rootBox: whole-screen focus leaves the d-pad with no actionable
        // selection until a touch event happens to repair it.
        if (m_platformPickerTitleId != 0) {
            nxui::Widget* target = nullptr;
            if (m_dialog && m_dialog->isActive())
                target = m_dialog.get();
            else if (m_gameDetails && m_gameDetails->isActive())
                target = m_gameDetails.get();
            if (target) {
                m_suppressNextNavigateSfx = true;
                focusManager().setFocus(target);
            }
            m_platformPickerTitleId = 0;
            m_platformPickerTitle.clear();
            m_platformPickerPendingSearchTitle.clear();
        }
    });
    m_platformPicker->onRejected([this]() {
        m_audio.playSfx(Sfx::ToggleOff);
    });
    m_platformPicker->onSelected([this](const std::string& slug) {
        const std::uint64_t titleId = m_platformPickerTitleId;
        const std::string title = m_platformPickerTitle;
        const std::string pendingSearch = m_platformPickerPendingSearchTitle;
        m_platformPickerTitleId = 0;
        m_platformPickerTitle.clear();
        m_platformPickerPendingSearchTitle.clear();
        if (m_dialog && m_dialog->isActive()) m_dialog->hide();
        // Marking or changing the platform is a scrape-input edit: the input
        // update and the generation bump run under the publication guard, the
        // earlier automatic attempt is forgotten, and the config is saved last.
        applyScrapeInputEdit(titleId, nullptr, [this, titleId, pendingSearch, title, slug]() {
            if (!pendingSearch.empty() && pendingSearch != title) {
                m_config.setGamePortSearchTitle(titleId, pendingSearch);
            }
            m_config.setGamePortPlatform(titleId, slug);
        });
        m_platformPicker->hide();
#ifdef SWITCHU_MENU
        promptSteamGridDbForGame(titleId, title);
#endif
    });
    m_overlayLayer->addChild(m_platformPicker);
    createFolderOptions();
    createControllerTest();
    createTextEntry();

    // ContextMenu was declared and added to the overlay layer by the 1.2 merge
    // but never constructed, so every "if (!m_contextMenu) return;" guard bailed
    // and Plus on an empty slot did nothing at all: folder and widget creation
    // were both unreachable because this pointer was null.
    m_contextMenu = std::make_shared<ContextMenu>();
    m_contextMenu->setFont(&m_fontNormal);
    m_contextMenu->setSmallFont(&m_fontSmall);
    m_contextMenu->setTheme(&m_theme);
    m_contextMenu->onNavigate([this]() { m_audio.playSfx(Sfx::Navigate); });
    m_contextMenu->onActivate([this]() { m_audio.playSfx(Sfx::Activate); });
    m_contextMenu->onClose([this]() {
        m_audio.playSfx(Sfx::ModalHide);
        if (isCurrentFocusableWidget(m_contextMenuReturnFocus)) {
            m_suppressNextNavigateSfx = true;
            focusManager().setFocus(m_contextMenuReturnFocus);
        }
        m_contextMenuReturnFocus = nullptr;
    });
    m_overlayLayer->addChild(m_contextMenu);
    m_overlayLayer->addChild(m_dialog);
    m_overlayLayer->addChild(m_progressDialog);
    m_overlayLayer->addChild(m_launchAnim);
    m_overlayLayer->addChild(m_pointerCursor);

    root.addChild(m_bgLayer);
    root.addChild(m_contentLayer);
    root.addChild(m_overlayLayer);

    // setAppLayoutMode() does this whenever Minus switches the view, and the boot
    // path did not: it only assigned m_appLayoutMode from the config and let
    // applyDisplayModel() set the grid's mode. Restarting while the dynamic line
    // was the saved view therefore came back with the sidebar still laid out for
    // the grid and none of the line's navigation targets bound, which read as a
    // menu with no working selection that only showed the title pill. Pressing
    // Minus twice fixed it because that path does run this.
    if (m_steamGridDbBackdrop)
        m_steamGridDbBackdrop->setLayoutMode(m_appLayoutMode);
    configureDynamicLineNavigation();

#ifdef SWITCHU_MENU
    // Leave-session restore (PoloNX #104) already placed page/folder/focus to
    // match the splash. Calling focusTitle(suspended) afterward would reopen a
    // folder under a mismatched root splash when returning from applets.
    if (!restoredLeaveSession) {
        if (!focusTitle(suspendedGridId())) {
            if (auto* firstIcon = m_grid->focusManager().current())
                focusManager().setFocus(firstIcon);
        }
    } else if (!focusManager().current()) {
        if (auto* firstIcon = m_grid->focusManager().current())
            focusManager().setFocus(firstIcon);
    }
#else
    if (!focusTitle(suspendedGridId())) {
        if (auto* firstIcon = m_grid->focusManager().current())
            focusManager().setFocus(firstIcon);
    }
#endif

    if (m_layoutDirty)
        saveMenuLayout();
}

void WiiUMenuApp::rebuildSidebar() {
    if (!m_leftSidebar || !m_rightSidebar) return;
    app().gpu().waitIdle();
    m_leftSidebar->clearChildren();
    m_rightSidebar->clearChildren();
    m_sidebar.setColumnScale(static_cast<float>(std::clamp(m_config.sidebarScalePercent, 80, 130)) / 100.f);
    m_sidebar.build(app().gpu(), app().renderer(), SD_ASSETS, m_sidebarActions, m_config.sidebarOrder);
    const bool dynamicLine = isCarouselLayout();
    m_sidebar.setDynamicLineLayout(dynamicLine);
    m_sidebar.reloadAssets(app().gpu(), app().renderer(), SD_ASSETS,
                           resolveThemeAssetPath(m_effectivePreset, m_effectivePreset.icons.basePath));
    for (auto& btn : m_sidebar.leftButtons()) m_leftSidebar->addChild(btn);
    for (auto& btn : m_sidebar.rightButtons()) m_rightSidebar->addChild(btn);
    if (m_grid) {
        std::vector<nxui::Widget*> leftTargets;
        std::vector<nxui::Widget*> rightTargets;
        leftTargets.reserve(m_sidebar.leftButtons().size());
        rightTargets.reserve(m_sidebar.rightButtons().size());
        for (const auto& button : m_sidebar.leftButtons())
            leftTargets.push_back(button.get());
        for (const auto& button : m_sidebar.rightButtons())
            rightTargets.push_back(button.get());
        m_grid->setGridSideTargets(std::move(leftTargets), std::move(rightTargets));
    }
    m_sidebar.applyTheme(m_theme);
    layoutTopHud();
}

std::string WiiUMenuApp::resolveSoundPresetId(const std::string& preset) const {
    return m_homeCore.audioServices().resolveSoundPresetId(preset, m_allPresets);
}

void WiiUMenuApp::finishAudioLoad(bool wait) {
    if (!m_audioFuture.valid()) return;
    if (!wait && m_audioFuture.wait_for(std::chrono::seconds(0)) != std::future_status::ready)
        return;
    m_homeCore.audioServices().waitForLoad();
    m_audio.setVolume(m_config.musicVolume);
    m_audio.setSfxVolume(m_config.sfxVolume);
    if ((!m_audioStarted || m_presetChangePending) && m_config.musicEnabled &&
        !m_lockScreen.isLocked() && !m_audio.isPaused())
        m_audio.play();
    m_audioStarted = true;
    m_presetChangePending = false;
    m_pendingSoundPreset.clear();
    DebugLog::log("[audio] Load complete: %s", m_loadedSoundPreset.c_str());
}

std::vector<TrackInfo> WiiUMenuApp::scanCustomBgmTracks() {
    finishAudioLoad(true);
    return m_homeCore.audioServices().scanCustomBgmTracks(m_config);
}

void WiiUMenuApp::reloadMusicTracks() {
    finishAudioLoad(true);
    m_homeCore.audioServices().reloadMusicTracks(m_config, m_allPresets);
    syncMediaCenterState();
}

void WiiUMenuApp::toggleMediaCenter() {
    finishAudioLoad(true);
    if (!m_mediaCenterScreen) return;
    if (m_mediaCenterScreen->isActive()) {
        m_mediaCenterScreen->hide();
    } else {
        m_mediaCenterReturnFocus = focusManager().current();
        // Songs downloaded or deleted since the list was built appear; the
        // playing song keeps playing.
        reloadMusicTracks();
        m_audio.playSfx(Sfx::ModalShow);
        m_mediaCenterScreen->show();
        focusManager().setFocus(m_mediaCenterScreen.get());
    }
}

void WiiUMenuApp::syncMediaCenterState() {
    if (m_audioFuture.valid()) return; // Worker owns list publication until completion.
    // The player reads the audio service itself every frame.
    const bool isPl = m_audio.isPlaying();
    const bool isPa = m_audio.isPaused();
    if (m_mediaCenterButton) {
        m_mediaCenterButton->setPlaying(isPl && !isPa);
    }
}

void WiiUMenuApp::changeSoundPreset(const std::string& preset) {
    finishAudioLoad(true);
    const std::string effectivePreset = resolveSoundPresetId(preset);
    if (m_presetChangePending && effectivePreset == m_pendingSoundPreset) {
        DebugLog::log("[audio] Preset change skipped; '%s' is already pending",
                      effectivePreset.c_str());
        return;
    }

    if (m_audioStarted && effectivePreset == m_loadedSoundPreset) {
        DebugLog::log("[audio] Preset change skipped; '%s' is already active",
                      effectivePreset.c_str());
        return;
    }

    m_audio.stopAll();
    m_audio.clearTracks();
    m_audio.clearSfx();

    m_presetChangePending = true;
    m_pendingSoundPreset = effectivePreset;
    m_homeCore.audioServices().queuePreset(m_threadPool, effectivePreset, m_config, m_allPresets);
}

#ifdef SWITCHU_MENU
void WiiUMenuApp::refreshAppList() {
    DebugLog::log("[refresh] starting async app list fetch");

    if (m_editMode)
        exitEditMode();

    if (m_asyncRefreshPending) {
        DebugLog::log("[refresh] already in progress, queueing another pass");
        m_refreshQueued = true;
        return;
    }

    if (m_launchAnim && m_launchAnim->isPlaying()) m_launchAnim->stop();
    if (m_userSelect && m_userSelect->isActive()) m_userSelect->hide();

    m_refreshPrevPage = m_grid ? m_grid->currentPage() : 0;
    m_asyncRefreshPending = true;
    m_refreshQueued = false;

    m_appLoader.startAsync(m_threadPool);
}

void WiiUMenuApp::finalizeRefresh() {
    DebugLog::log("[refresh] finalizing (GPU upload)");
    m_asyncRefreshPending = false;

    GridModel refreshedModel;
    IconStreamer refreshedStreamer;
    // This streamer is move-assigned over m_iconStreamer below, so it needs
    // the pool too or the assignment would drop it.
    refreshedStreamer.setThreadPool(&m_threadPool);
    m_appLoader.finalize(refreshedModel, refreshedStreamer);
    refreshedStreamer.setArtworkDataLoader(gallery::GameArtworkStore::loadCover);
    DebugLog::log("[refresh] found %d apps", refreshedModel.count());

    if (gridModelsRefreshEquivalent(m_model, refreshedModel)) {
        DebugLog::log("[refresh] unchanged, keeping existing grid");
        m_refreshCooldownFrames = 20;
        if (m_layoutDirty)
            saveMenuLayout();
        return;
    }

    app().gpu().waitIdle();

    // The icons about to be replaced are held as raw pointers by both focus
    // managers, and FocusManager::changeFocusTo calls onFocusLost() -- a virtual
    // -- on whatever it thinks is focused. Destroying them without saying so
    // leaves that call reading a freed vtable, which is what two crash reports
    // from a clean install show: a garbage pointer in x1, then
    // ldr x1,[x1,#40]; blr x1 inside changeFocusTo.
    //
    // invalidateWidget was written for this and had no callers.
    for (const auto& icon : m_grid->allIcons()) {
        focusManager().invalidateWidget(icon.get());
        m_grid->focusManager().invalidateWidget(icon.get());
    }

    // The focus managers were not the only ones holding these. Edit mode keeps
    // two raw icon pointers and dereferences both without checking -- cancelEdit
    // calls setOpacity on one and clearActions on the other -- so a refresh
    // arriving mid-drag leaves those calls reading a freed vtable, the same way
    // changeFocusTo did. m_dialogReturnFocus needs nothing: it is checked
    // against the live grid by isCurrentFocusableWidget before it is used.
    m_editBoundIcon = nullptr;
    m_editSourceIcon = nullptr;

    // An open dossier borrows its cover from one of these icons' streamed textures. This refresh
    // can finish while it is open, and it destroys the icons and the streamer pool, so drop the
    // borrow first; the dossier keeps drawing the cover bytes it was given.
    if (m_gameDetails)
        m_gameDetails->detachLiveCover();

    m_grid->clearChildren();
    m_model = std::move(refreshedModel);
    m_iconStreamer = std::move(refreshedStreamer);
    // The loader hands back the raw slot arrangement: real entries wherever the
    // saved layout puts them, empty slots in between, and no folders or widgets.
    // The grid view hides that, but the line renders slot order, so a refresh --
    // which every delete queues -- dropped the line back to a lone icon with
    // gaps on both sides. buildGrid() composes through here for the same reason.
    m_model = buildRootFolderModel();

    std::vector<std::shared_ptr<GlossyIcon>> icons;
    std::vector<std::uint64_t> titleIds;
    icons.reserve(m_model.count());
    titleIds.reserve(m_model.count());
    for (int i = 0; i < m_model.count(); ++i) {
        auto icon = makeIcon(m_model.at(i));
        icon->setBaseColor(m_theme.iconDefault);
        icons.push_back(std::move(icon));
        titleIds.push_back(m_model.at(i).isApplication() ? m_model.at(i).titleId : 0);
    }
    // Reconcile the streamer's internal mappings with the newly composed and
    // sorted display model. Without this, the streamer remains indexed by the
    // raw layout from the loader while the grid icons are arranged in
    // projected order (such as Most played), mapping textures to the wrong
    // cells, leaving titles spinning, and desyncing the selection pill.
    m_iconStreamer.reconcileTitleIds(titleIds);

    GridLayoutMetrics gridMetrics = computeGridLayoutMetrics();

    // setup() rebuilds the grid in its default layout. Without these the line
    // came back as a grid that still drew one row: nothing moved left or right,
    // and leaving the view with Minus and returning was the only way out.
    m_grid->setLayoutMode(m_appLayoutMode);
    m_iconStreamer.setRingMode(isCarouselLayout());
    m_grid->setup(std::move(icons),
                  std::clamp(m_config.gridColumns, 3, 8),
                  std::clamp(m_config.gridRows, 2, 5),
                  gridMetrics.cellW, gridMetrics.cellH,
                  gridMetrics.padX, gridMetrics.padY);
    if (m_refreshPrevPage > 0) m_grid->setPage(m_refreshPrevPage);
    wireFocusCallback();
    m_grid->onFocusChanged([this](nxui::Widget* w) {
        if (w) focusManager().setFocus(w);
    });
    m_grid->onPageSwitched([this]() {
        if (m_editMode && m_editTargetIndex >= 0) {
            const int perPage = std::max(1, m_grid->iconsPerPage());
            const int local = m_editTargetIndex % perPage;
            m_editTargetIndex = m_grid->currentPage() * perPage + local;
            if (m_editTargetIndex >= m_model.count())
                m_editTargetIndex = std::max(0, m_model.count() - 1);
            if (m_editGhostIcon)
                m_editGhostTargetRect = m_grid->gridSpanRect(
                    m_editTargetIndex,
                    m_editGhostIcon->gridSpanColumns(),
                    m_editGhostIcon->gridSpanRows());
        }
        pumpIconStreamer();
        auto* target = m_grid->focusManager().current();
        if (target) focusManager().setFocus(target);
        updateCursor();
    });

    // Load textures for the restored page. XMB, List, and Metro have no restored page --
    // their window follows the selection -- so they take the shared pump instead.
    if (m_appLayoutMode == AppLayoutMode::Xmb || m_appLayoutMode == AppLayoutMode::List || m_appLayoutMode == AppLayoutMode::Metro) {
        pumpIconStreamer();
    } else {
        int page = m_refreshPrevPage > 0 ? m_refreshPrevPage : 0;
        m_iconStreamer.onPageChanged(page, m_grid->iconsPerPage(),
                                     app().gpu(), app().renderer(),
                                     m_grid->allIcons());
    }

    // The ring's wrap-around navigation is wired per grid build, so it has to be
    // re-applied to the one just built.
    configureDynamicLineNavigation();

    m_grid->startAppearAnimation();
    // If the rebuilt grid has nothing focusable, the app focus manager must be
    // left holding nothing rather than whatever it held before.
    if (auto* currentIcon = m_grid->focusManager().current()) {
        focusManager().setFocus(currentIcon);
        if (currentIcon->tag() == "glossy_icon") {
            auto* icon = static_cast<GlossyIcon*>(currentIcon);
            const bool showTitle = (m_openFolderId != 0) || (m_appLayoutMode != AppLayoutMode::Xmb && m_appLayoutMode != AppLayoutMode::List && m_appLayoutMode != AppLayoutMode::Cards && m_appLayoutMode != AppLayoutMode::Metro);
            if (icon->titleId() != 0 && showTitle) {
                m_titlePill->setText(icon->title());
                m_titlePill->setVisible(true);
            } else {
                m_titlePill->hideAnimated();
            }
            refreshGameArtworkBackdrop(icon->titleId());
        }
    } else {
        focusManager().setFocus(nullptr);
        m_titlePill->hideAnimated();
    }
    updateCursor();

    // Keep a short cooldown to coalesce duplicate app-record notifications.
    m_refreshCooldownFrames = 20;
    applyTheme();
    if (m_layoutDirty)
        saveMenuLayout();
    DebugLog::log("[refresh] done, %d icons on page %d", m_model.count(), m_grid->currentPage());

    // If new applications appeared after boot (e.g. game card or fresh install), re-arm network check
    if (m_newGamePromptChecked && !m_allApps.empty()) {
        std::unordered_set<uint64_t> known(
            m_config.steamGridDbKnownTitles.begin(),
            m_config.steamGridDbKnownTitles.end());
        for (const auto& app : m_allApps) {
            if (app.titleId != 0 && (isNativeApplicationId(app.titleId) || m_config.isGamePort(app.titleId))) {
                if (known.find(app.titleId) == known.end()) {
                    m_newGamePromptChecked = false;
                    break;
                }
            }
        }
    }
}

void WiiUMenuApp::checkNewGameSteamGridDbPrompt() {
    // Only called by pollAutoNtpSync after its worker found the network
    // connected; asking nifm again here stalled the frame a second time.
    if (m_allApps.empty())
        return;

    std::vector<AppEntry> newGames;
    std::unordered_set<uint64_t> known(
        m_config.steamGridDbKnownTitles.begin(),
        m_config.steamGridDbKnownTitles.end());

    if (known.empty()) {
        for (const auto& app : m_allApps) {
            if (app.titleId != 0 && (isNativeApplicationId(app.titleId) || m_config.isGamePort(app.titleId))) {
                m_config.steamGridDbKnownTitles.push_back(app.titleId);
            }
        }
        saveConfigSync(nullptr);
        return;
    }

    for (const auto& app : m_allApps) {
        if (app.titleId == 0)
            continue;
        const bool isGameOrPort = isNativeApplicationId(app.titleId) || m_config.isGamePort(app.titleId);
        if (!isGameOrPort)
            continue;
        if (known.find(app.titleId) == known.end()) {
            newGames.push_back(app);
        }
    }

    if (newGames.empty())
        return;

    for (const auto& app : newGames) {
        m_config.steamGridDbKnownTitles.push_back(app.titleId);
    }
    saveConfigSync(nullptr);

    if (!m_dialog)
        return;

    auto& i18n = nxui::I18n::instance();
    std::string title = i18n.tr("steamgriddb.new_games_title", "SteamGridDB");
    std::string message;
    if (newGames.size() == 1) {
        std::string displayName = resolveAppTitle(newGames[0].titleId, newGames[0].title);
        newGames[0].title = displayName;
        for (auto& a : m_allApps) {
            if (a.titleId == newGames[0].titleId) {
                a.title = displayName;
                break;
            }
        }
        message = i18n.tr("steamgriddb.new_game_detected", "New game detected: ") +
                  displayName + "\n\n" +
                  i18n.tr("steamgriddb.new_game_ask", "Would you like to check and download covers and artwork from SteamGridDB?");
    } else {
        message = std::to_string(newGames.size()) + " " +
                  i18n.tr("steamgriddb.new_games_detected", "new games or shortcuts detected.\n\nWould you like to check and download covers and artwork from SteamGridDB?");
    }

    raiseOverlay(m_dialog);
    m_audio.playSfx(Sfx::ModalShow);
    m_dialogReturnFocus = focusManager().current();
    m_dialog->show(title, message, {
        {i18n.tr("button.download", "Download"), [this, newGames]() {
            if (m_dialog) m_dialog->hide();
            startSteamGridDbScrape(newGames, SteamGridDbManager::ScrapeScope::NewTitlesBatch);
        }, true},
        {i18n.tr("button.cancel", "Cancel"), [this]() {
            if (m_dialog) m_dialog->hide();
        }}
    });
    focusManager().setFocus(m_dialog.get());
    if (m_cursor) m_cursor->setVisible(false);
}

void WiiUMenuApp::promptSteamGridDbForGame(std::uint64_t titleId, const std::string& title) {
    if (titleId == 0 || !m_dialog) return;

    if (std::find(m_config.steamGridDbKnownTitles.begin(),
                  m_config.steamGridDbKnownTitles.end(),
                  titleId) == m_config.steamGridDbKnownTitles.end()) {
        m_config.steamGridDbKnownTitles.push_back(titleId);
        m_config.save();
    }

    auto& i18n = nxui::I18n::instance();
    std::string resolvedTitle = resolveAppTitle(titleId, title);
    std::string dlgTitle = i18n.tr("steamgriddb.new_games_title", "SteamGridDB");
    std::string message = i18n.tr("steamgriddb.new_game_detected", "New game detected: ") +
                          resolvedTitle + "\n\n" +
                          i18n.tr("steamgriddb.new_game_ask",
                                  "Would you like to check and download covers and artwork from SteamGridDB?");

    m_steamGridDbTargetTitleId = titleId;
    raiseOverlay(m_dialog);
    m_audio.playSfx(Sfx::ModalShow);
    nxui::Widget* curFoc = focusManager().current();
    m_dialogReturnFocus = (curFoc != m_platformPicker.get() && isCurrentFocusableWidget(curFoc)) ? curFoc : nullptr;
    auto onCancelPrompt = [this, titleId, resolvedTitle]() {
        if (m_dialog && m_dialog->isActive()) m_dialog->hide();
        m_steamGridDbTargetTitleId = 0;
        if (m_gameDetails && m_gameDetails->isActive()) {
            showGameDetails(titleId, resolvedTitle);
        } else {
            if (!focusTitle(titleId)) {
                focusGridSelection();
            }
        }
    };
    m_dialog->show(dlgTitle, message, {
        {i18n.tr("button.download", "Download"), [this, titleId, resolvedTitle]() {
            if (m_dialog) m_dialog->hide();
            AppEntry targetApp;
            targetApp.titleId = titleId;
            targetApp.title = resolvedTitle;
            targetApp.kind = GridEntryKind::Application;
            for (const auto& a : m_allApps) {
                if (a.titleId == titleId) {
                    targetApp = a;
                    targetApp.title = resolvedTitle;
                    break;
                }
            }
            startSteamGridDbScrape({targetApp}, SteamGridDbManager::ScrapeScope::SingleTitle);
        }, true},
        {i18n.tr("button.cancel", "Cancel"), onCancelPrompt}
    }, 0, onCancelPrompt);
    focusManager().setFocus(m_dialog.get());
    if (m_cursor) m_cursor->setVisible(false);
}

std::string WiiUMenuApp::resolveAppTitle(std::uint64_t titleId, const std::string& currentTitle) {
    if (titleId != 0 && m_config.hasCustomTitle(titleId)) {
        return m_config.customTitle(titleId, currentTitle);
    }
    if (titleId != 0 && m_config.isGamePort(titleId)) {
        const std::string searchTitle = m_config.gamePortSearchTitle(titleId, "");
        if (!searchTitle.empty())
            return searchTitle;
    }
    std::string title = currentTitle;
    char tidBuf[17]{};
    std::snprintf(tidBuf, sizeof(tidBuf), "%016llX", (unsigned long long)titleId);
    const bool isFallback = title.empty() || title == tidBuf;

    if (isFallback && titleId != 0) {
        const char* known = switchu::control_cache::getKnownTitleName(titleId);
        if (known) {
            return std::string(known);
        }
        // 1. Try reading metadata from control cache
        switchu::control_cache::Meta meta{};
        if (switchu::control_cache::readMeta(titleId, meta) && meta.name[0] != '\0') {
            title = meta.name;
        }
#ifdef __SWITCH__
        // 2. Try live query from Horizon OS
        if (title.empty() || title == tidBuf) {
            auto* controlData = new (std::nothrow) NsApplicationControlData();
            if (controlData) {
                size_t controlSize = 0;
                Result rc = nsGetApplicationControlData(NsApplicationControlSource_Storage,
                                                        titleId,
                                                        controlData,
                                                        sizeof(NsApplicationControlData),
                                                        &controlSize);
                if (R_SUCCEEDED(rc)) {
                    switchu::control_cache::Meta liveMeta{};
                    if (switchu::control_cache::fillMetaFromControlData(titleId, *controlData, liveMeta)) {
                        if (liveMeta.name[0] != '\0') {
                            title = liveMeta.name;
                        }
                    }
                }
                delete controlData;
            }
        }
#endif
    }
    return title.empty() ? std::string(tidBuf) : title;
}

void WiiUMenuApp::pollAutoNtpSync(float dt) {
#ifdef SWITCHU_MENU
    if (m_autoNtpSynced && m_newGamePromptChecked)
        return;

    // The nifm session open + status query costs 150-370 ms on the console
    // (2026-11-16 logs: input-screens stalls right before each NTP sync), so
    // it runs on a worker; the frame acts on the answer when it lands.
    if (m_ntpConnFuture.valid()) {
        if (m_ntpConnFuture.wait_for(std::chrono::seconds(0)) != std::future_status::ready)
            return;
        try { m_ntpConnFuture.get(); } catch (...) {}
    } else {
        m_ntpCheckTimer += dt;
        if (m_ntpCheckTimer < 3.0f)
            return;
        m_ntpCheckTimer = 0.f;
        if (!m_threadPool.acceptingTasks())
            return;
        // Its own balanced nifm session. This poll used to read the status with no
        // session of its own and worked only because the NTP client leaked an
        // initialised nifm for the rest of the process. NTP now goes through the
        // shared reference-counted runtime and no longer leaks, so a failed first
        // attempt (offline at boot) would otherwise stop every later retry.
        auto result = std::make_shared<std::atomic<bool>>(false);
        m_ntpConnResult = result;
        try {
            m_ntpConnFuture = m_threadPool.submit([result] {
                NifmInternetConnectionStatus nifmStatus = NifmInternetConnectionStatus_ConnectingUnknown1;
                bool ok = false;
                if (R_SUCCEEDED(nifmInitialize(NifmServiceType_User))) {
                    ok = R_SUCCEEDED(nifmGetInternetConnectionStatus(nullptr, nullptr, &nifmStatus)) &&
                         nifmStatus == NifmInternetConnectionStatus_Connected;
                    nifmExit();
                }
                result->store(ok, std::memory_order_release);
            });
        } catch (...) {}
        return;
    }
    const bool connected = m_ntpConnResult && m_ntpConnResult->load(std::memory_order_acquire);
    m_ntpConnResult.reset();
    if (connected) {
        if (!m_autoNtpSynced) {
            switchu::services::NtpClient::syncAsync([this](bool ok, uint64_t timestamp) {
                if (ok) {
                    m_autoNtpSynced = true;
                    DebugLog::log("[ntp] auto internet clock sync successful: timestamp=%llu",
                                  static_cast<unsigned long long>(timestamp));
                }
            });
        }
        const bool lockScreenUp = m_lockScreen.isLocked();
        const bool homeReady = m_navigator.route() == switchu::navigation::Route::Home &&
                               focusRoot() == &rootBox() &&
                               !m_editMode &&
                               !(m_dialog && m_dialog->isActive());
        if (!m_newGamePromptChecked && !lockScreenUp && !m_fastReturnRequested && !m_allApps.empty() && homeReady) {
            m_newGamePromptChecked = true;
            checkNewGameSteamGridDbPrompt();
        }
    }
#endif
}

#endif

bool WiiUMenuApp::inThemeShopForMemorySampling() const {
    return m_themeShop && m_themeShop->isActive();
}

void WiiUMenuApp::setupLockScreen() {
    auto& i18n = nxui::I18n::instance();

    m_lockScreen.setFonts(&m_fontClock, &m_fontSmall);
    m_lockScreen.setTheme(&m_theme);
    m_lockScreen.setUse12HourClock(m_config.clockUse12Hour);
    lockpw::attach(m_lockScreen); // password shared with Cards (E9)
    m_lockScreen.onSleepRequested([this]() {
        // The daemon owns the real sleep sequence. Asking for it here is what
        // makes the panel actually go dark: stopping our own presentation only
        // ends GPU work, and Horizon keeps the backlight on regardless.
#ifdef SWITCHU_PREFLIGHT_EDGE_TEST
        if (m_preflightEdgePending)
            DebugLog::log("[diagnostic-preflight-edge] preserving dialog for requested sleep");
        closeActiveOverlays(m_preflightEdgePending);
#else
        closeActiveOverlays();
#endif
        m_homeCore.enterSleep();
    });

    m_lockScreen.onLocked([this, &i18n]() {
        ensureClockFont();
        // Whatever was open goes with it. Coming back to a half-open menu the
        // owner cannot remember opening is worse than coming back to the grid.
#ifdef SWITCHU_PREFLIGHT_EDGE_TEST
        if (m_preflightEdgePending) {
            m_preflightEdgeLockObserved = true;
            DebugLog::log("[diagnostic-preflight-edge] preserving dialog across lock");
        }
        closeActiveOverlays(m_preflightEdgePending);
#else
        closeActiveOverlays();
#endif
        // Music on the lock screen (shared with Cards): keep HOME music playing.
        if (!m_config.cards.lockMusic)
            m_audio.suspendForLifecycle();
        m_accessibility.announce(i18n.tr("lock_screen.locked",
                                         "Screen locked. Press the same button three times to unlock."),
                                 true, true);
    });
    m_lockScreen.onProgress([]() {});
    m_lockScreen.onUnlocked([this, &i18n]() {
        // Covers the 0.26 s release fade plus a short window after it.
        m_unlockInputGuard = 0.75f;
        m_switchWaitRelease = true;
        // Resume unless it is still playing (lock music on), as Cards does; a
        // track that ended or audio stopped by sleep starts again.
        if (m_audioStarted)
            m_homeCore.audioServices().resumeAfterLock(m_config);
        m_audio.playSfx(Sfx::ModalHide);
        m_accessibility.announce(i18n.tr("lock_screen.unlocked", "Unlocked."), true, true);
    });
}

void WiiUMenuApp::onUpdate(float dt) {
    ++m_artworkFrame;
    switchu::menu::frame_probe::begin();
    m_homeCore.status().poll(m_threadPool, home::HomeStatus::Clock::now(), false, true);
    // HomeNX D2: the switch decision is taken at the end of this update
    // (updateFrontendSwitch), after daemon notifications and the lock screen.
    // Here only the wait-for-release and fade-in of an incoming switch run.
    if (m_unlockInputGuard > 0.f && !m_lockScreen.isLocked())
        m_unlockInputGuard = std::max(0.f, m_unlockInputGuard - dt);
    if (m_switchWaitRelease && !m_lockScreen.isLocked() && m_unlockInputGuard <= 0.f &&
        !home::anyInputHeld(app().input()))
        m_switchWaitRelease = false;
    if (m_switchFadeIn > 0.f)
        m_switchFadeIn = std::max(0.f, m_switchFadeIn - dt / 0.25f);
    if (m_appearanceRecolorPending) {
        // Requested by a Theme Shop > OmniLaunch row (see onAppearanceChange).
        m_appearanceRecolorPending = false;
        applyAppearanceOverrides(true);
    }
    syncSteamGridDbVisibility();
    updateSteamGridDbKeyPairing();
    logControllerState(dt);
    m_homeCore.discord().update(m_homeCore);
    switchu::menu::frame_probe::mark("discord");
    discord::Alert discordAlert;
    if (m_homeCore.discord().takeAlert(discordAlert)) {
        if (m_titlePill) {
            m_titlePill->setText(discordAlert.title + ": " + discordAlert.text);
            m_titlePill->setVisible(true);
        }
    }
    m_homeCore.audioServices().update(m_config, m_allPresets);
    switchu::menu::frame_probe::mark("audio");

    if (m_nextendoDownloadingActive) {
        auto& nextendo = m_homeCore.nextendo();
        if (nextendo.isDownloading()) {
            const float p = nextendo.downloadProgress();
            char pctBuf[32];
            std::snprintf(pctBuf, sizeof(pctBuf), " (%d%%)", static_cast<int>(p * 100.f));
            std::string msg = nxui::I18n::instance().tr("cards.nextendo_getting", "Baixando o app do Nextendo (Prelude)...") + pctBuf;
            if (m_progressDialog && m_progressDialog->isActive())
                m_progressDialog->updateState(msg, p);
        } else {
            m_nextendoDownloadingActive = false;
            if (m_progressDialog && m_progressDialog->isActive())
                m_progressDialog->hide();
            if (nextendo.downloadState() == 2) {
                std::string msg;
                nextendo.openNextendoApp(m_homeCore, msg);
            } else if (nextendo.downloadState() == -1 && m_dialog) {
                auto& i18n = nxui::I18n::instance();
                m_audio.playSfx(Sfx::ModalShow);
                m_dialog->show("Nextendo", i18n.tr("cards.nextendo_download_failed", "Falha ao baixar o app do Nextendo."),
                               {{i18n.tr("button.ok", "OK"), [] {}, true}}, 0, {});
                focusManager().setFocus(m_dialog.get());
            }
        }
    }

    const bool isAudioPlaying = m_audio.isPlaying() && !m_audio.isPaused();
    if (m_mediaCenterButton && m_mediaCenterButton->isPlaying() != isAudioPlaying) {
        m_mediaCenterButton->setPlaying(isAudioPlaying);
    }
    if (m_mediaCenterScreen && m_mediaCenterScreen->isActive()) {
        syncMediaCenterState();
    }

    updateLeaveSplashHandoff(dt);
    const float motionDt = m_leaveMotionFrozen ? 0.f : dt;

    // Widget-owned images are intentionally managed before recording the next
    // frame. This is the only safe point to retire Deko textures from pages
    // that have left the screen and to warm the next page.
    switchu::menu::frame_probe::mark("pre-assets");
    syncWidgetPageAssets();
    pollRecentWidgetAssets();
    syncWidgetIconContent();
    syncFolderPreviews();
    pollGameArtworkAssets();
    syncFolderHeader();
    syncNewsLoad();
    switchu::menu::frame_probe::mark("widget-assets");

    // Harvest deferred account enumeration from fast return
    if (m_deferredProfileListFuture.valid() &&
        m_deferredProfileListFuture.wait_for(std::chrono::seconds(0)) == std::future_status::ready) {
        try {
            m_deferredProfileListFuture.get();
        } catch (...) {}
        if (m_deferredProfileList && R_SUCCEEDED(m_deferredProfileList->result)) {
            m_pendingProfileUids = std::move(m_deferredProfileList->uids);
            m_pendingProfileIndex = 0;
            m_deferredProfileFrames = 1;
        }
        m_deferredProfileList.reset();
    }

    // Load one deferred user avatar per frame to avoid frame drop
    if (m_deferredProfileFrames > 0) {
        --m_deferredProfileFrames;
    } else if (m_pendingProfileIndex < m_pendingProfileUids.size()) {
        loadNextUserAvatar();
        if (m_pendingProfileIndex >= m_pendingProfileUids.size()) {
            appendAddUserButton();
        }
    }

    // Handle deferred video wallpaper playback on fast return
    if (m_deferredVideoWallpaperFrames > 0) {
        --m_deferredVideoWallpaperFrames;
        if (m_deferredVideoWallpaperFrames == 0 && !m_deferredVideoWallpaperPath.empty()) {
            if (!app().isRunning()) {
                m_deferredVideoWallpaperPath.clear();
                DebugLog::log("[video] deferred video wallpaper skipped on requested exit");
            } else {
                bool loaded = false;
                if (m_background) {
                    loaded = m_background->loadVideo(m_deferredVideoWallpaperPath, true);
                    // Deferred replacement retires frames left from the previous
                    // theme; re-arm the current theme's sequence fallback from
                    // the post-replacement widget state.
                    if (!m_themeSequenceFallbackPaths.empty())
                        m_themeSequenceFallbackPending =
                            switchu::startup::armThemeSequenceFallback(
                                m_themeVideoExpected, true, false, false,
                                m_background->hasFrameSequenceLoaded());
                    DebugLog::log("[video] deferred video wallpaper loaded: %d", loaded ? 1 : 0);
                }
                // Failure reaches the app only through the widget's terminal
                // failure notification after recovery attempts exhaust.
                m_deferredVideoWallpaperPath.clear();
            }
        }
    }
    switchu::menu::frame_probe::mark("video-deferred");

    // Update metadata failed cooldown timers
    {
        std::lock_guard<std::mutex> lock(m_summaryMutex);
        for (auto it = m_summaryFailedCooldown.begin(); it != m_summaryFailedCooldown.end(); ) {
            it->second -= dt;
            if (it->second <= 0.f) {
                it = m_summaryFailedCooldown.erase(it);
            } else {
                ++it;
            }
        }
    }

    // Debounce metadata fetch for settled game in List mode
    if (isListLayout() && !m_lockScreen.isLocked() && m_navigator.route() == switchu::navigation::Route::Home) {
        auto* cur = focusManager().current();
        if (cur && cur->tag() == "glossy_icon") {
            auto* icon = static_cast<GlossyIcon*>(cur);
            const std::uint64_t tid = icon->titleId();
            if (tid != 0 && icon->entryKind() != GridEntryKind::Folder) {
                const bool isGameOrPort = isNativeApplicationId(tid) || m_config.isGamePort(tid);
                if (isGameOrPort) {
                    if (tid != m_settledTitleId) {
                        m_settledTitleId = tid;
                        m_settleTimer = 0.f;
                    } else {
                        m_settleTimer += dt;
                        if (m_settleTimer >= kMetadataSettleDelay) {
                            triggerSummaryFetchIfNeeded(tid);
                        }
                    }
                } else {
                    m_settledTitleId = 0;
                    m_settleTimer = 0.f;
                }
            } else {
                m_settledTitleId = 0;
                m_settleTimer = 0.f;
            }
        } else {
            m_settledTitleId = 0;
            m_settleTimer = 0.f;
        }
    }

#ifdef NXUI_BACKEND_DEKO3D
    // Keep a reserve for labels that only appear after opening an overlay.
    // Texture retirement is safe here, before the next command buffer records.
    {
        auto& gpu = app().gpu();
        constexpr std::uint64_t kTextImageReserve = 4u * 1024u * 1024u;
        constexpr std::size_t kPressureEntriesPerFont = 32;
        constexpr std::size_t kPressureBytesPerFont = 1u * 1024u * 1024u;
        const std::size_t textBytesBefore =
            m_fontNormal.cacheBytes() + m_fontSmall.cacheBytes();
        const bool requested = m_fontNormal.maintenanceRequested() ||
                               m_fontSmall.maintenanceRequested();
        const bool memoryPressure = gpu.imageMemoryAvailable() < kTextImageReserve;
        const bool usefulPressureTrim = memoryPressure &&
            (m_fontNormal.cacheEntryCount() > kPressureEntriesPerFont ||
             m_fontSmall.cacheEntryCount() > kPressureEntriesPerFont ||
             m_fontNormal.cacheBytes() > kPressureBytesPerFont ||
             m_fontSmall.cacheBytes() > kPressureBytesPerFont);
        if (requested || usefulPressureTrim) {
            DebugLog::log(
                "[text-cache] maintenance requested=%d pressure=%d gpu=%llu/%llu text=%zu entries=%zu",
                requested ? 1 : 0, memoryPressure ? 1 : 0,
                static_cast<unsigned long long>(gpu.imageMemoryUsed()),
                static_cast<unsigned long long>(gpu.imageMemoryBudget()),
                textBytesBefore,
                m_fontNormal.cacheEntryCount() + m_fontSmall.cacheEntryCount());
            if (textBytesBefore > 0)
                gpu.waitIdle();
            if (memoryPressure) {
                const std::size_t normalEntries = requested
                    ? m_fontNormal.cacheEntryCount() / 2 : kPressureEntriesPerFont;
                const std::size_t smallEntries = requested
                    ? m_fontSmall.cacheEntryCount() / 2 : kPressureEntriesPerFont;
                const std::size_t normalBytes = requested
                    ? m_fontNormal.cacheBytes() / 2 : kPressureBytesPerFont;
                const std::size_t smallBytes = requested
                    ? m_fontSmall.cacheBytes() / 2 : kPressureBytesPerFont;
                m_fontNormal.trimCache(std::min(normalEntries, kPressureEntriesPerFont),
                                       std::min(normalBytes, kPressureBytesPerFont));
                m_fontSmall.trimCache(std::min(smallEntries, kPressureEntriesPerFont),
                                      std::min(smallBytes, kPressureBytesPerFont));
            } else {
                m_fontNormal.trimCache();
                m_fontSmall.trimCache();
            }
            if (textBytesBefore > 0)
                app().renderer().reclaimReleasedTextureSlotsAfterIdle();
        }
    }
#endif

    // The 1.2 streamer decodes off the UI thread and uploads at most one
    // texture per onPageChanged() call, so the single call made while the grid
    // is built leaves every icon after the first four blank. Nothing else calls
    // it until an unrelated event happens to, which on hardware showed as icons
    // that never appeared until the settings overlay was opened and closed.
    // needsVisibleLoads() was added for exactly this pump and had no caller.
    //
    // Held off during the deferred first-asset frame so the intentional startup
    // deferral below still owns the first upload, and during the launch
    // animation so no new decode or GPU upload is started while the menu is
    // already draining its asynchronous work for title handoff.
    //
    // The window has to be asked for in the terms of the view on screen. The
    // dynamic line has no pages: wireFocusCallback() loads around the focused
    // icon with a page size of one, and this pump kept asking for page 0 of a
    // full grid page. It therefore only ever scheduled the first fifteen icons,
    // and everything past them -- the homebrew at the end of the line -- stayed on
    // its loading spinner until the focus callback happened to reach it.
    switchu::menu::frame_probe::mark("fonts-list");
    if (m_grid && m_deferredInitialAssetFrames == 0
        && !(m_launchAnim && m_launchAnim->isPlaying())) {
        // Per-frame top-up. This is the path that repairs the icons after a
        // return from a launched title, so it has to ask for the same window
        // the current view actually shows.
        const StreamPump pump = gridStreamPump();
        const bool iconsPending = m_iconStreamer.needsVisibleLoads(pump.page, pump.perPage);
        if (iconsPending)
            pumpIconStreamer();
        if (m_activityPrefetchPending) {
            m_activityPrefetchWait += dt;
            if (!iconsPending || m_activityPrefetchWait > 6.f)
                startActivityPrefetch();
        }
    }

    // updateCursor() returns early whenever the route is not Home, and returns
    // without moving or hiding the ring -- so a route left behind by an overlay
    // freezes the selection outline wherever it last was while focus carries on
    // moving underneath it. That is the ring stuck on the SwitchU icon after
    // opening the theme shop, and why a suspend and resume cleared it: the menu
    // is rebuilt from scratch. focusRoot() is the authority on what owns input,
    // and when it says the root box does, Home is what the route is.
    if (focusRoot() == &rootBox()
        && m_navigator.route() != switchu::navigation::Route::Home) {
        DebugLog::log("[nav] route left at %d with nothing open; resetting to Home",
                      static_cast<int>(m_navigator.route()));
        m_navigator.resetToHome();
    }

    switchu::menu::frame_probe::mark("icon-streamer");
    syncSteamGridDb();
    switchu::menu::frame_probe::mark("steamgriddb-sync");
    if (m_navigator.route() == switchu::navigation::Route::Home
        && !(m_dialog && m_dialog->isActive())
        && !(m_settings && m_settings->isActive())
        && !(m_themeShop && m_themeShop->isActive())
        && !(m_gameOptions && m_gameOptions->isActive())
        && !(m_folderOptions && m_folderOptions->isActive())
        && !(m_userSelect && m_userSelect->isActive())) {
        showFocusedSteamGridDbArtwork();
    }

    switchu::menu::frame_probe::mark("backdrop-focus");
    if (m_folderCaptureReady)
        openCapturedFolder();
    switchu::menu::frame_probe::mark("folder-open");

    if (m_titlePill) {
        if (m_appLayoutMode == AppLayoutMode::Cards && m_openFolderId == 0) {
            m_titlePill->setVisible(false);
        } else {
            const float targetPillY = (m_openFolderId != 0) ? 620.f
                                    : (m_appLayoutMode == AppLayoutMode::Deck) ? 275.f
                                    : (m_appLayoutMode == AppLayoutMode::Cover) ? 545.f
                                    : 630.f;
            m_titlePill->setTargetY(targetPillY);
        }
    }

    // Periodically re-check whether the automatic day/night theme should switch.
    // Cheap: ClockService::refresh() is cached and shared with the clock widget.
    if (m_autoTheme.mode() != switchu::services::AutoThemeMode::Off) {
        pollGeoLocationFetch();
        maybeFetchGeoLocation();
        m_autoThemeCheckTimer += dt;
        if (m_autoThemeCheckTimer >= 30.f) {
            m_autoThemeCheckTimer = 0.f;
            evaluateAutoTheme(false);
        }
    }

    if (m_config.actionHintStyle != "panel")
        syncHintCapsules(dt);

    if (m_grid) {
        const nxui::Rect gr = m_grid->rect();
        float target = gr.y + gr.height * 0.5f;
        if (m_appLayoutMode == AppLayoutMode::Cover)
            target = 300.f;
        if (!m_arrowCenterInit) {
            m_arrowCenterInit = true;
            m_arrowCenterY.setImmediate(target);
        } else if (std::abs(m_arrowCenterY.target() - target) > 0.5f) {
            m_arrowCenterY.set(target, 0.28f, nxui::Easing::outCubic);
        }
    }

    {
        const bool paging = pagingAvailable();
        const int page = m_grid ? m_grid->currentPage() : 0;
        const int total = m_grid ? m_grid->totalPages() : 1;
        auto step = [dt](PageArrowAnim& a, bool visible) {
            const float d = dt / kPageArrowFade;
            a.show = std::clamp(a.show + (visible ? d : -d), 0.f, 1.f);
            a.press = std::max(0.f, a.press - dt / kPageArrowKick);
        };
        m_addPageMode = addPageAvailable();
        m_deletePageMode = deletePageAvailable();
        const bool line = isCarouselLayout();
        const bool hasLeft = line ? dynamicLineNeighbour(-1) >= 0 : page > 0;
        const bool hasRight = line ? dynamicLineNeighbour(+1) >= 0 : page < total - 1;
        step(m_arrowAnimLeft, (paging && hasLeft) || m_deletePageMode);
        step(m_arrowAnimRight, (paging && hasRight) || m_addPageMode);

        if (m_deletePageMode) {
            const bool holding = m_deletePageTouchHold ||
                                 app().input().isHeld(nxui::Button::ZL);
            if (holding) {
                if (!m_deletePageTriggered) {
                    m_deletePageHold = std::min(1.f, m_deletePageHold + dt / kAddPageHoldDur);
                    if (m_deletePageHold >= 1.f) {
                        m_deletePageHold = 0.f;
                        m_deletePageTouchHold = false;
                        m_deletePageTriggered = true;
                        m_zlQuickFlipArmed = false;
                        m_zlQuickFlipHeld = 0.f;
                        if (m_openFolderId != 0)
                            deleteFolderPage();
                        else
                            deleteHomePage();
                    }
                }
            } else {
                m_deletePageTriggered = false;
                m_deletePageHold = std::max(0.f,
                    m_deletePageHold - dt / (kAddPageHoldDur * 0.4f));
            }
        } else {
            m_deletePageHold = 0.f;
            m_deletePageTouchHold = false;
            m_deletePageTriggered = false;
        }

        if (m_addPageMode) {
            const bool holding = m_addPageTouchHold ||
                                 app().input().isHeld(nxui::Button::ZR);
            if (holding) {
                if (!m_addPageTriggered) {
                    m_addPageHold = std::min(1.f, m_addPageHold + dt / kAddPageHoldDur);
                    if (m_addPageHold >= 1.f) {
                        m_addPageHold = 0.f;
                        m_addPageTouchHold = false;
                        m_addPageTriggered = true;
                        if (m_openFolderId != 0)
                            createFolderPage();
                        else
                            createHomePage();
                    }
                }
            } else {
                m_addPageTriggered = false;
                m_addPageHold = std::max(0.f,
                    m_addPageHold - dt / (kAddPageHoldDur * 0.4f));
            }
        } else {
            m_addPageHold = 0.f;
            m_addPageTouchHold = false;
            m_addPageTriggered = false;
        }
    }

    const bool sliding = m_grid && m_grid->isTransitioning();
    if (sliding != m_gridSliding) {
        m_gridSliding = sliding;
        if (sliding) {
            if (m_cursor) m_cursor->setVisible(false);
        } else {
            snapCursorToFocus();
        }
    }

    // The selection ring used to be placed only from onFocusChanged, so any
    // focus change that landed while the grid was mid-transition -- which is
    // what moving quickly between the top row and the grid produces -- left the
    // ring hidden or parked on the previous widget while the hint bar already
    // described the new one. SelectionCursor::moveTo ignores a target it is
    // already animating towards, so repairing it every frame costs nothing and
    // the carousel needs the per-frame placement anyway.
    updateCursor();

    switchu::menu::frame_probe::mark("pill-theme-cursor");
    syncSoftwareDeletion();

    // O restante da sequencia de fundo entra por aqui, alguns quadros por vez.
    // Ler os 71 MB onde o tema e aplicado custava 3.4 dos 4.1 segundos de
    // retorno de um jogo; agora o menu abre no primeiro quadro e o resto chega
    // enquanto ele ja esta na mao de quem usa.
    if (m_background) {
        // Exit can be requested on this tick while a decoded poster is ready.
        // Discard it before the pump so it cannot publish during shutdown.
        const bool exitRequested =
            switchu::startup::discardPendingStillBeforePump(app().isRunning());
        if (exitRequested) {
            if (!m_deferredStillRequestedPath.empty() || m_themeStartupGate.pending())
                DebugLog::log("[theme-apply] pending background still cancelled on requested exit");
            m_background->cancelPendingStill();
            m_background->cancelVideoRecovery();
            m_deferredStillRequestedPath.clear();
            m_themeStartupGate.cancel();
        }
        if (!exitRequested) {
        m_background->pumpImageSequence(app().gpu(), app().renderer());
        // Update loaded-state only from the completion of the still requested
        // after confirmation, and only if that path is still the current
        // request; a failed decode/upload leaves reload possible.
        std::string completedStillPath;
        bool completedStillPublished = false;
        if (m_background->takeStillCompletion(completedStillPath, completedStillPublished)) {
            if (!m_deferredStillRequestedPath.empty() &&
                completedStillPath == m_deferredStillRequestedPath) {
                if (completedStillPublished) {
                    m_backgroundImageLoaded = true;
                    m_loadedBackgroundImagePath = completedStillPath;
                    m_themeVideoPosterOutcomeFailed = false;
                    DebugLog::log("[theme-apply] async poster/still background published: %s",
                                  completedStillPath.c_str());
                } else {
                    m_themeVideoPosterOutcomeFailed = true;
                    if (m_loadedBackgroundImagePath == completedStillPath) {
                        m_backgroundImageLoaded = false;
                        m_loadedBackgroundImagePath.clear();
                    }
                    DebugLog::log("[theme-apply] async poster/still background failed: %s",
                                  completedStillPath.c_str());
                }
                m_deferredStillRequestedPath.clear();
                if (!completedStillPublished)
                    maybeTryThemeSequenceFallback();
            }
        }
        // The video worker reports an invalid/abandoned file only after the
        // asynchronous open attempt. Forward that terminal failure to the
        // current theme's fallback state, correlated to its requested path.
        // Consume only the one-shot notification; the rejected-clip record
        // stays so re-applying the same theme does not reopen a known-bad clip.
        const std::string failedVideo = m_background->takeFailedVideoNotification();
        if (!failedVideo.empty()) {
            if (switchu::startup::videoFailureMatchesTheme(
                    m_themeVideoExpected, failedVideo, m_themeVideoExpectedPath)) {
                m_themeVideoOutcomeFailed = true;
                maybeTryThemeSequenceFallback();
            }
        }
        }
    }
    switchu::menu::frame_probe::mark("bg-image-seq");

    // A capa personalizada do jogo em foco chega por aqui. O trabalho caro --
    // ler do cartao e decodificar -- ja aconteceu numa thread de trabalho;
    // sobra a subida para a GPU, que e barata o bastante para o quadro.
    if (m_gameArtworkBackdrop) {
        if (m_gameArtworkBackdrop->pollPendingArtwork(app().gpu(), app().renderer()))
            DebugLog::log("[gallery] background applied: %s",
                          m_gameArtworkBackdrop->artworkPath().c_str());
    }

    // Amostrado enquanto a loja de temas esta aberta, que e onde o menu morreu
    // duas vezes sem deixar rastro. O daemon registrou "menu exited (reason=0)"
    // -- saida limpa, nao queda -- e uma saida limpa pedida pelo sistema tem
    // cara de pressao de memoria. Sem medir durante, isso fica em suposicao.
    if (inThemeShopForMemorySampling()) {
        m_memSampleTimer += dt;
        if (m_memSampleTimer >= 2.f) {
            m_memSampleTimer = 0.f;
            u64 total = 0, used = 0;
            if (R_SUCCEEDED(svcGetInfo(&total, InfoType_TotalMemorySize, CUR_PROCESS_HANDLE, 0))
             && R_SUCCEEDED(svcGetInfo(&used,  InfoType_UsedMemorySize,  CUR_PROCESS_HANDLE, 0))) {
                DebugLog::log("[mem] processo %.1f de %.1f MB  imagem %.1f de %.1f MB",
                              used / 1048576.0, total / 1048576.0,
                              app().gpu().imageMemoryUsed() / 1048576.0,
                              nxui::GpuDevice::imageBudget() / 1048576.0);
            }
        }
    } else {
        m_memSampleTimer = 0.f;
    }

#ifdef SWITCHU_MENU
    // Stay unbuffered for the first frames of the run loop, not just up to
    // the first frame. The deferred icon and sidebar uploads run on frame one,
    // and a menu that hangs there would otherwise leave no trace: the previous
    // attempt switched to buffered before writing its own marker, so the marker
    // went into the buffer and died with the process, proving nothing.
    if (m_logImmediateFrames > 0) {
        // Numbering the first frames pins down whether the loop ran at all and
        // how far it got, which "app.run..." as a last line could not say.
        if (m_logImmediateFrames > kLogImmediateFrames - 4)
            DebugLog::log("[menu] frame %d", kLogImmediateFrames + 1 - m_logImmediateFrames);
        if (--m_logImmediateFrames == 0) {
            DebugLog::log("[menu] run loop healthy, log buffering enabled");
            switchu::FileLog::setImmediate(false);
            switchu::FileLog::startBackgroundFlush();
        }
    }
    // A hard power-off still loses whatever came after the last flush, so
    // drain on a timer as the daemon does.
    //
    // One second while the theme screen is open, two otherwise. Every crash
    // reported so far happened in there -- applying a theme, or seconds after a
    // catalogue loaded -- and every one of them arrived with the last lines
    // still in RAM. Three investigations ran on logs that stopped before the
    // interesting part; the difference in cost is one flush a second.
    // With the background flusher running, the card writes happen on its
    // thread (at most a second late); before it starts, drain here.
    if (!switchu::FileLog::backgroundFlushActive()) {
        const bool inThemeScreen = m_themeShop && m_themeShop->isActive();
        switchu::FileLog::flushIfStale(inThemeScreen ? 1 : 2);
    }
    switchu::menu::frame_probe::mark("log-flush");


    // Skip rendering the home scene while the settings overlay is settled.
    // The A/B probe measured it: with the occluded scene rendered the frame
    // costs ~31ms of GPU; with it hidden, ~14-15ms -- inside the 16.7ms
    // budget. The scene under the panel was ~16ms a frame spent on pixels
    // the panel covers. The glass widgets sample the held offscreen capture,
    // not the live framebuffer, so their appearance does not change, and the
    // overlay draws the frozen blurred backdrop as its base so the margin
    // around the panel still shows the scene.
    //
    // Gated on the renderer actually holding the capture, which the overlay
    // only sets while open, not animating, not scrolling and with no
    // dropdown up; any interaction releases it and the scene renders again
    // the next frame.
    //
    // The theme screen covers the scene exactly as completely and was left out
    // of this, so it kept paying the ~16ms the settings overlay stopped paying:
    // 31.7ms of GPU against 8.5ms on the home grid, locked to 30fps with vsync
    // never waited on. Reported as the theme options lagging while settings did
    // not, which is precisely the shape of one screen having this and the other
    // not. It holds the capture already -- that lives in the shared base class
    // -- so only the question asked here had to widen.
    {
        const bool settingsUp = m_settings && m_settings->isFullyVisible();
        const bool themeShopUp = m_themeShop && m_themeShop->isFullyVisible();
        const bool galleryUp = m_gameGallery && m_gameGallery->isFullyVisible();
        const bool modsUp = m_gameMods && m_gameMods->isFullyVisible();
        const bool artworkUp = m_artworkScreen && m_artworkScreen->isFullyVisible();
        const bool cheatsUp = m_gameCheats && m_gameCheats->isFullyVisible();
        const bool detailsUp = m_gameDetails && m_gameDetails->isFullyVisible();
        const bool hideScene = (settingsUp || themeShopUp || galleryUp || modsUp || artworkUp || cheatsUp || detailsUp) &&
                               app().renderer().holdOffscreenCapture();
        m_probeSceneHidden = hideScene;
        // Each overlay is told only about itself: the one that is not up must
        // not start drawing the frozen backdrop as its base.
        if (m_settings)
            m_settings->setSceneHidden(hideScene && settingsUp);
        if (m_themeShop)
            m_themeShop->setSceneHidden(hideScene && themeShopUp);
        if (m_gameGallery)
            m_gameGallery->setSceneHidden(hideScene && galleryUp);
        if (m_gameMods)
            m_gameMods->setSceneHidden(hideScene && modsUp);
        if (m_artworkScreen)
            m_artworkScreen->setSceneHidden(hideScene && artworkUp);
        if (m_gameCheats)
            m_gameCheats->setSceneHidden(hideScene && cheatsUp);
        if (m_gameDetails)
            m_gameDetails->setSceneHidden(hideScene && detailsUp);
        if (m_bgLayer) m_bgLayer->setVisible(!hideScene);
        if (m_contentLayer) m_contentLayer->setVisible(!hideScene);
    }

    // Frame cost sampled once a second, tagged with whether an overlay is up.
    // Comparing the home grid against the settings overlay says whether its
    // 10-15 fps comes from submission count or from fragment shading, which
    // reading the render path did not settle.
    //
    // Sampled from the real frame time, not from dt. The activity delta is
    // clamped to 0.1 s before it gets here, so every frame slower than that was
    // counted as 16 ms: the Theme Shop opening frame measured 287.790 ms by its
    // own trace and was reported on this line as worst=84.8ms in the same
    // second. Animation still uses dt; only the measurement changed.
    const float frameSeconds = app().lastFrameSeconds();
    m_perfAccumDt += frameSeconds;
    ++m_perfFrames;
    m_perfWorstDt = std::max(m_perfWorstDt, frameSeconds);
    if (m_perfAccumDt >= 1.0f) {
        const auto& ren = app().renderer();
        // fps alone cannot show the margin: vsync pins anything between 16.7ms
        // and 33ms to exactly 30fps, which is what the settings overlay
        // measured. Milliseconds say how far over budget a frame actually is,
        // and therefore how much has to be saved to get back to 60.
        const float avgMs = (m_perfAccumDt / m_perfFrames) * 1000.f;
        const auto& gpu = app().gpu();
        // Operation and performance mode. After exiting DBI the menu renders
        // an unchanged workload -- same 90 draws, same 17448 vertices -- at
        // gpu=65ms instead of the usual 0-15ms, which is the GPU running at a
        // fraction of its clock. Nothing in this project manages the
        // performance configuration; the real qlaunch does, and this daemon
        // stands in for it. Log the modes so a repro says which state the
        // console was left in rather than leaving it to inference.
        const unsigned opMode = (unsigned)appletGetOperationMode();
        const unsigned perfMode = (unsigned)appletGetPerformanceMode();
        const auto& status = m_homeCore.status().latest();
        const uint32_t gpuClockMhz = status.gpuMhz;
        DebugLog::log("[perf] %.1f fps  avg=%.1fms worst=%.1fms  vsync=%.1fms gpu=%.1fms cpu=%.1fms presInt=%.1fms  opmode=%u perf=%u gpuMhz=%u soc=%.1fC  draws=%u binds=%u verts=%u blur=%u caps=%u uploads=%u batches=%u uploadwait=%.3fms  settings=%d(1=fullScene,2=sceneHidden) themeshop=%d",
                      m_perfFrames / m_perfAccumDt,
                      avgMs,
                      m_perfWorstDt * 1000.f,
                      gpu.lastAcquireNs() / 1000000.0,
                      gpu.lastFenceWaitNs() / 1000000.0,
                      gpu.lastFrameCpuNs() / 1000000.0,
                      gpu.lastPresentIntervalNs() / 1000000.0,
                      opMode,
                      perfMode,
                      gpuClockMhz,
                      status.soc,
                      ren.lastFrameDrawCalls(),
                      ren.lastFramePipelineBinds(),
                      ren.lastFrameVertices(),
                      ren.lastFrameBlurPasses(),
                      ren.lastFrameCaptures(),
                      gpu.lastFrameUploads(),
                      gpu.lastFrameUploadBatches(),
                      gpu.lastFrameUploadWaitNs() / 1000000.0,
                      (m_settings && m_settings->isActive())
                          ? (m_probeSceneHidden ? 2 : 1) : 0,
                      (m_themeShop && m_themeShop->isActive()) ? 1 : 0);
        m_perfAccumDt = 0.f;
        m_perfFrames = 0;
        m_perfWorstDt = 0.f;
    }
#endif

#ifdef SWITCHU_DEBUG_UI
    if (m_debugOverlay) {
        m_debugOverlay->setDeltaTime(dt);
    }
#endif

    if (m_returnFadeTimer > 0.f)
        m_returnFadeTimer = std::max(0.f, m_returnFadeTimer - dt);
    if (m_tutorialStartupFadeTimer > 0.f)
        m_tutorialStartupFadeTimer = std::max(0.f, m_tutorialStartupFadeTimer - dt);
    if (m_tutorialStartupFadeDeadlineTick != 0 &&
        armGetSystemTick() >= m_tutorialStartupFadeDeadlineTick) {
        m_tutorialStartupFadeTimer = 0.f;
        m_tutorialStartupFadeDeadlineTick = 0;
    }

    if (m_launchAnim && m_launchAnim->isPlaying()) {
        const float progress = m_launchAnim->musicFadeProgress();
        m_audio.setMusicFade(1.f - nxui::Easing::outQuad(progress));
    } else {
        m_audio.setMusicFade(1.f);
    }

    switchu::menu::frame_probe::mark("bg-log-perf");
    syncThemePackageTransfer();
    syncGameArtworkSave();
    switchu::menu::frame_probe::mark("theme-artwork-save");

#ifdef SWITCHU_MENU
    // Safe mode explains itself once per boot, after the first frames so it
    // never competes with start-up. The player can stay, or leave: leaving
    // restarts into a normal start with their saved theme.
    if (m_safeModeNotice && m_dialog && !m_dialog->isActive() && !m_lockScreen.isLocked()) {
        if (++m_safeModeNoticeFrames >= 90) {
            m_safeModeNotice = false;
            auto& i18n = nxui::I18n::instance();
            m_dialogReturnFocus = focusManager().current();
            m_dialog->show(
                i18n.tr("safemode.title", "Safe mode"),
                i18n.tr("safemode.body",
                        "The menu stopped unexpectedly several times while starting, so it is running "
                        "with the built-in theme, no video wallpaper and no music. Your theme and settings "
                        "were not changed. Remove or replace the theme that caused this, then leave safe mode."),
                {
                    {i18n.tr("safemode.stay", "Stay in safe mode"), {}, true},
                    {i18n.tr("safemode.leave", "Leave safe mode (restart)"), [this]() {
                        const Result rc = m_launcher.leaveSafeMode();
                        DebugLog::log("[safe-mode] leave request rc=0x%X", rc);
                    }, true},
                });
            focusManager().setFocus(m_dialog.get());
        }
    }
#endif
    if (m_deferredInitialAssetFrames > 0) {
        --m_deferredInitialAssetFrames;
        if (m_deferredInitialAssetFrames == 0) {
            // Icons this frame, the sidebar the next one: together they held
            // the frame right after the first one for 145-205 ms.
            DebugLog::log("[init] deferred initial icon uploads start");
            pumpIconStreamer();
            switchu::menu::frame_probe::mark("deferred-icons");
            m_deferredSidebarAssets = true;
        }
    } else if (m_deferredSidebarAssets) {
        m_deferredSidebarAssets = false;
        m_sidebar.reloadAssets(app().gpu(), app().renderer(), SD_ASSETS,
                               resolveThemeAssetPath(m_effectivePreset,
                                                     m_effectivePreset.icons.basePath));
        switchu::menu::frame_probe::mark("deferred-sidebar");
        if (m_appLayoutMode == AppLayoutMode::Xmb) {
            updateGridXmbContext();
        } else if (m_appLayoutMode == AppLayoutMode::List) {
            updateGridListContext();
        } else if (m_appLayoutMode == AppLayoutMode::Metro) {
            updateGridMetroContext();
        }
        DebugLog::log("[init] deferred initial sidebar uploads done");
    }

    if (m_deferredBluetoothInitFrames > 0) {
        --m_deferredBluetoothInitFrames;
        if (m_deferredBluetoothInitFrames == 0) {
            DebugLog::log("[init] Bluetooth manager start (deferred)");
            m_homeCore.startBluetoothAsync();
            // Deferred with the rest of the network-dependent startup so the
            // grid is already on screen before anything reaches for the wire.
            publishUpdateState();   // bundled notes, before any network call
            startUpdateCheck(false);
        }
    }

    switchu::menu::frame_probe::mark("deferred-assets-bt");
    finishAudioLoad(false);
    switchu::menu::frame_probe::mark("audio-finish");

    if (m_settingsNeedRefresh && m_settings) {
        m_settingsNeedRefresh = false;
        m_settings->refreshTranslations();
    }
    switchu::menu::frame_probe::mark("settings-refresh");

    if (m_pendingNetConnect) {
        m_pendingNetConnect = false;
        // Metadata and gallery calls run on the worker pool. Do not make the
        // system Network settings wait for one of their HTTP timeouts while
        // this applet is closing.
        DebugLog::log("[launcher] cancelling HTTP for NetConnect handoff");
        themeshop::http::cancelPendingRequests();
        m_launcher.launchNetConnect();
        return;
    }

#ifdef SWITCHU_MENU
    // Asking AM for the queue every frame is an IPC that, right after a
    // frontend switch, took 240-830 ms with nothing queued. The event says
    // whether anything is there; without it, fall back to asking.
    if (!m_notifyEventOk || R_SUCCEEDED(eventWait(&m_notifyEvent, 0))) {
        AppletStorage notifySt;
        while (R_SUCCEEDED(appletPopInteractiveInData(&notifySt))) {
            switchu::smi::DaemonNotification notif{};
            s64 sz = 0;
            appletStorageGetSize(&notifySt, &sz);
            if (sz >= (s64)sizeof(notif))
                appletStorageRead(&notifySt, 0, &notif, sizeof(notif));
            appletStorageClose(&notifySt);

            if (notif.magic != switchu::smi::kNotifyMagic) continue;
            DebugLog::log("[notify] msg=%u", (unsigned)notif.msg);

            switch (notif.msg) {
            case switchu::smi::MenuMessage::HomeRequest:
                m_sysMsg.pushAction(SysAction::HomeDismiss);
                break;
            case switchu::smi::MenuMessage::ApplicationExited:
                m_launcher.setAppRunning(false);
                m_launcher.setAppHasForeground(false);
                m_launcher.setSuspendedTitleId(0);
                m_sysMsg.pushAction(SysAction::HomeButton);
                // Closed from the menu: its final play time is in pdm now.
                if (m_config.sortMode == 4)
                    requestPlaytimeRefresh("application exited");
                break;
            case switchu::smi::MenuMessage::ApplicationSuspended:
                m_launcher.setAppRunning(true);
                m_launcher.setAppHasForeground(false);
                m_launcher.setSuspendedTitleId(notif.app_id);
                m_sysMsg.pushAction(SysAction::HomeButton);
                break;
            case switchu::smi::MenuMessage::AppRecordsChanged:
            case switchu::smi::MenuMessage::GameCardMountFailure:
                m_refreshQueued = true;
                m_deferredRefreshFrames = std::max(m_deferredRefreshFrames, 3);
                break;
            case switchu::smi::MenuMessage::SleepSequence:
                m_homeCore.discord().sleep();
                // Lock on the way under, so the console is already in the state
                // the owner will come back to. Best effort: Horizon may suspend
                // the applet before this runs, which is why WakeUp locks too.
                // ThemeShop > OmniLaunch > Lock screen (shared with Cards) can
                // turn this off; a password always locks.
                if (m_config.cards.lockScreen || m_lockScreen.passwordActive()) {
                    ensureClockFont();
                    m_lockScreen.lockNow();
                }
                break;
            case switchu::smi::MenuMessage::WakeUp:
                m_homeCore.discord().wake();
                // Waking raises the lock screen unless the owner turned it off
                // (shared setting, as in Cards); a password always locks.
                if (m_config.cards.lockScreen || m_lockScreen.passwordActive()) {
                    ensureClockFont();
                    m_lockScreen.lockNow();
                }
                // A lock taken by hand still shows itself on wake.
                if (m_lockScreen.isLocked())
                    m_lockScreen.showAfterSystemWake();
                // Rendering is restored either way: the black frame belongs to
                // the lock screen, but a stopped presentation loop would strand
                // any menu, locked or not.
                // A console that just slept on its own is not still idle.
                m_lockScreen.resetSleepCountdown();
                m_lockScreenLowPowerPrimed = false;
                app().setRenderEnabled(true);
                // Time may have jumped across the day/night boundary while
                // asleep (PoloNX #106 automatic theme): re-evaluate now.
                m_clockService.invalidate();
                m_autoThemeCheckTimer = 30.f;
                evaluateAutoTheme(true);
                break;
            case switchu::smi::MenuMessage::AppViewFlagsUpdate: {
                uint64_t tid = notif.app_id;
                uint32_t flags = notif.payload;
                m_model.updateViewFlags(tid, flags);
                for (auto& icon : m_grid->allIcons()) {
                    if (icon->titleId() == tid) {
                        bool launchable = (flags == 0) ||
                            (flags & switchu::ns::AppViewFlag_CanLaunch) ||
                            icon->isUsb();
                        icon->setNotLaunchable(!launchable);
                        icon->setIsGameCard(
                            flags & switchu::ns::AppViewFlag_IsGameCard);
                        break;
                    }
                }
                break;
            }
            case switchu::smi::MenuMessage::BatteryStatusChanged: {
                const uint32_t percent = switchu::smi::batteryPayloadPercentage(notif.payload);
                const bool charging = switchu::smi::batteryPayloadCharging(notif.payload);
                // The battery widget reads these two members and nothing ever
                // wrote them, so its console ring sat at 0% while the HUD above
                // it showed the real charge from the same notification.
                m_consoleBatteryPercent = static_cast<int>(percent);
                m_consoleBatteryCharging = charging;
                if (m_battery) {
                    m_battery->setBatteryStatus(percent, charging);
                    DebugLog::log("[battery] daemon status percent=%u charging=%d",
                                  (unsigned)percent,
                                  charging ? 1 : 0);
                }
                if (m_quickSettings) {
                    m_quickSettings->setBatteryStatus(static_cast<int>(percent), charging);
                }
                break;
            }
            default:
                break;
            }
        }
    }
    switchu::menu::frame_probe::mark("deferred-init-daemon-msgs");
    m_sysMsg.pump();
    if (m_refreshCooldownFrames > 0)
        --m_refreshCooldownFrames;
    if (m_deferredRefreshFrames > 0)
        --m_deferredRefreshFrames;
    if (m_refreshQueued && m_deferredRefreshFrames == 0 &&
        !m_asyncRefreshPending && m_refreshCooldownFrames == 0) {
        DebugLog::log("[update] deferred refresh triggered, starting refreshAppList");
        refreshAppList();
    }
    if (m_asyncRefreshPending && m_appLoader.isReady()) {
        finalizeRefresh();
    }
    pollPlaytimeRefresh();
    switchu::menu::frame_probe::mark("refresh-playtime");
#endif

    bool debugTouchBlocked = false;
#ifdef SWITCHU_DEBUG_UI
    debugTouchBlocked = m_showDebugOverlay;
#endif

    // Shortcuts that read the pad straight rather than going through focus
    // dispatch, so blocking focusRoot() is not enough to stop them: the lock
    // screen has to be asked about here too. A frontend switch (HomeNX D2)
    // blocks the same raw paths during its fade and until the confirming
    // press is released.
    const bool lockScreenUp = m_lockScreen.isLocked() || transitionInputBlocked();

    if (!lockScreenUp && handleAccessibilityToggleCombo()) {
        m_plusExitPending = false;
        m_plusExitPendingTimer = 0.f;
    }

    if (!lockScreenUp)
        handleFrameDumpShortcut();
    syncFrameDumpCapture();

    if (!lockScreenUp) {
        handleSortShortcutRelease(dt);
        handleZlShortcutRelease(dt);
    }
    syncUpdateCheck();
    syncUpdateDownload();
    syncBrowserFetch();
    syncLauncherWork();
    switchu::menu::frame_probe::mark("update-browser-launcher");
    if (!lockScreenUp)
        handleFrontendSwitchHold(dt);
#ifdef SWITCHU_MENU
    pollAutoNtpSync(dt);
    switchu::menu::frame_probe::mark("ntp-poll");
#endif

    if (!app().input().isHeld(nxui::Button::Plus) || !app().input().isHeld(nxui::Button::Minus))
        m_accessibilityToggleComboHeld = false;

#ifdef SWITCHU_MENU
    // Route Plus from frame input so transient grid rebuilds cannot lose the
    // focused icon's action binding.
    if (!lockScreenUp &&
        app().input().isDown(nxui::Button::Plus) &&
        // Held, not just pressed this frame: Minus then Plus is the accessibility
        // combo, which must not also open the options.
        !app().input().isHeld(nxui::Button::Minus) &&
        m_navigator.route() == switchu::navigation::Route::Home &&
        // Any overlay that owns input (Discord, notifications, profiles, Social,
        // News, Activity Log, Quick Settings...) keeps Plus to itself.
        focusRoot() == &rootBox() &&
        !m_editMode &&
        !(m_contextMenu && m_contextMenu->isActive()) &&
        !(m_dialog && m_dialog->isActive()) &&
        !(m_settings && m_settings->isActive()) &&
        !(m_themeShop && m_themeShop->isActive()) &&
        !(m_gameGallery && m_gameGallery->isActive()) &&
        !(m_gameMods && m_gameMods->isActive()) &&
        !(m_artworkScreen && m_artworkScreen->isActive()) &&
        !(m_gameCheats && m_gameCheats->isActive()) &&
        !(m_gameDetails && m_gameDetails->isActive()) &&
        !(m_gameOptions && m_gameOptions->isActive()) &&
        !(m_folderOptions && m_folderOptions->isActive()) &&
        !(m_controllerTest && m_controllerTest->isActive()) &&
        !(m_textEntry && m_textEntry->isActive()) &&
        !(m_userSelect && m_userSelect->isActive())) {
        auto* current = focusManager().current();
        if (current && current->tag() == "glossy_icon" && m_grid) {
            auto* icon = static_cast<GlossyIcon*>(current);
            const auto& icons = m_grid->allIcons();
            const auto found = std::find_if(
                icons.begin(), icons.end(),
                [icon](const auto& candidate) { return candidate.get() == icon; });
            const int index = found == icons.end()
                ? -1 : static_cast<int>(std::distance(icons.begin(), found));
            if (index >= 0 && index < m_model.count()) {
                const AppEntry& entry = m_model.at(index);
                if (entry.titleId == 0 || entry.kind == GridEntryKind::Empty) {
                    if (m_openFolderId == 0)
                        showAddContextMenu(index, icon->focusRect());
                } else if (entry.isFolder()) {
                    showFolderContextMenu(entry.folderId);
                } else if (entry.isWidget()) {
                    showWidgetOptionsMenu(entry.widgetId, index, icon->focusRect());
                } else if (entry.isApplication()) {
                    // Applications keep this fork's dossier. The 1.2 tabbed
                    // game screen replaced it during the merge and lost the
                    // cover, installed version, mod summary and play time the
                    // dossier shows. Folders, widgets and empty slots keep
                    // their 1.2 menus, which have no fork equivalent.
                    showIconOptions();
                }
            }
        }
    }
#endif

    const bool viewOnMinus = (m_config.viewSwitchButton == "Minus" || m_config.viewSwitchButton == "-");
    const auto viewBtn = viewOnMinus ? nxui::Button::Minus : nxui::Button::R;

    // Minus is shared with the frontend switch (hold): on Minus the layout
    // cycle fires on the release of a short press instead of on the press.
    const bool viewPressed = viewOnMinus
        ? (app().input().isUp(nxui::Button::Minus) && m_minusArmed && !m_minusFired &&
           m_minusHeld < kFrontendHoldSeconds)
        : app().input().isDown(viewBtn);
    if (!lockScreenUp &&
        viewPressed &&
        !app().input().isHeld(nxui::Button::Plus) && // Plus+Minus is the accessibility combo
        m_navigator.route() == switchu::navigation::Route::Home &&
        focusRoot() == &rootBox() && // no view switch under an open overlay
        !m_editMode &&
        m_openFolderId == 0 &&
        !(m_quickSettings && m_quickSettings->isActive()) &&
        !(m_contextMenu && m_contextMenu->isActive()) &&
        !(m_dialog && m_dialog->isActive()) &&
        !(m_progressDialog && m_progressDialog->isActive()) &&
        !(m_settings && m_settings->isActive()) &&
        !(m_themeShop && m_themeShop->isActive()) &&
        !(m_gameGallery && m_gameGallery->isActive()) &&
        !(m_gameMods && m_gameMods->isActive()) &&
        !(m_artworkScreen && m_artworkScreen->isActive()) &&
        !(m_gameCheats && m_gameCheats->isActive()) &&
        !(m_gameDetails && m_gameDetails->isActive()) &&
        !(m_gameOptions && m_gameOptions->isActive()) &&
        !(m_folderOptions && m_folderOptions->isActive()) &&
        !(m_controllerTest && m_controllerTest->isActive()) &&
        !(m_textEntry && m_textEntry->isActive()) &&
        !(m_mediaCenterScreen && m_mediaCenterScreen->isActive()) &&
        !(m_userSelect && m_userSelect->isActive())) {
        toggleAppLayoutMode();
    }

    if (!lockScreenUp && m_mediaCenterScreen && m_mediaCenterScreen->isActive()) {
        m_mediaCenterScreen->handleInput(app().input(), dt);
    }

#ifdef SWITCHU_MENU
    // ZL and ZR are plain actions, so they fired once per press while the d-pad
    // already repeated through Application's navigation hold. Holding either one
    // now keeps the carousel moving, after a pause long enough that a deliberate
    // single press is still a single step, and quickening once it is clearly
    // being held. The d-pad is deliberately left to the engine's own repeat so a
    // held direction cannot be stepped twice.
    if (isCarouselLayout() && !lockScreenUp && !m_editMode
        && m_navigator.route() == switchu::navigation::Route::Home
        && focusRoot() == &rootBox()) {
        const bool holdLeft = app().input().isHeld(nxui::Button::ZL);
        const bool holdRight = app().input().isHeld(nxui::Button::ZR);
        const int holdDir = (holdRight && !holdLeft) ? 1 : ((holdLeft && !holdRight) ? -1 : 0);
        if (holdDir == 0 || holdDir != m_lineRepeatDir) {
            m_lineRepeatDir = holdDir;
            m_lineRepeatTimer = kLineRepeatDelay;
        } else {
            m_lineRepeatTimer -= dt;
            if (m_lineRepeatTimer <= 0.f) {
                m_lineRepeatTimer = kLineRepeatInterval;
                stepDynamicLine(holdDir);
            }
        }
    } else {
        m_lineRepeatDir = 0;
        m_lineRepeatTimer = kLineRepeatDelay;
    }

    if (isListLayout() && !lockScreenUp && !m_editMode
        && m_navigator.route() == switchu::navigation::Route::Home
        && focusRoot() == &rootBox()) {
        const bool holdUp = app().input().isHeld(nxui::Button::ZL);
        const bool holdDown = app().input().isHeld(nxui::Button::ZR);
        const int holdDir = (holdDown && !holdUp) ? 1 : ((holdUp && !holdDown) ? -1 : 0);
        if (holdDir == 0 || holdDir != m_listRepeatDir) {
            m_listRepeatDir = holdDir;
            m_listRepeatTimer = kLineRepeatDelay;
        } else {
            m_listRepeatTimer -= dt;
            if (m_listRepeatTimer <= 0.f) {
                m_listRepeatTimer = kLineRepeatInterval;
                stepList(holdDir);
            }
        }
    } else {
        m_listRepeatDir = 0;
        m_listRepeatTimer = kLineRepeatDelay;
    }
#endif

    if (m_plusExitPending) {
        m_plusExitPendingTimer -= dt;
        if (m_plusExitPendingTimer <= 0.f) {
            m_plusExitPending = false;
            m_plusExitPendingTimer = 0.f;
#ifdef SWITCHU_HOMEBREW
            m_audio.playSfx(Sfx::ModalHide);
            app().requestExit();
#endif
        }
    }

    if (!debugTouchBlocked
        && !lockScreenUp
        && !m_launchAnim->isPlaying()
        && !m_folderClosing
        && !(m_contextMenu && m_contextMenu->isActive())
        && !(m_dialog && m_dialog->isActive())
        && !(m_themeShop && m_themeShop->isActive())
        && !(m_gameGallery && m_gameGallery->isActive())
        && !(m_gameMods && m_gameMods->isActive())
        && !(m_artworkScreen && m_artworkScreen->isActive())
        && !(m_gameCheats && m_gameCheats->isActive())
        && !(m_gameDetails && m_gameDetails->isActive())
        && !(m_settings && m_settings->isActive())
        && !(m_gameOptions && m_gameOptions->isActive())
        && !(m_folderOptions && m_folderOptions->isActive())
        && !(m_controllerTest && m_controllerTest->isActive())
        && !(m_textEntry && m_textEntry->isActive())
        && !(m_userSelect && m_userSelect->isActive())
        && !(m_quickSettings && m_quickSettings->isActive())
        // The music player covers the HOME grid: a held touch on it must not
        // start an icon drag (or tap a shortcut) on the page underneath.
        && !(m_mediaCenterScreen && m_mediaCenterScreen->isActive()))
    {
        handleTouch();
    }

    bool dialogActiveNow = (m_dialog && m_dialog->isActive());
    const bool platformPickerActive = m_platformPicker && m_platformPicker->isActive();
    const bool textEntryActive = (m_textEntry && m_textEntry->isActive());
    const bool progressDialogActive = (m_progressDialog && m_progressDialog->isActive());

    if (m_gameDetails && m_gameDetails->isActive() && (debugTouchBlocked || textEntryActive || progressDialogActive))
        m_gameDetails->cancelTouchGesture();

    if (textEntryActive && debugTouchBlocked)
        m_textEntry->cancelTouchGesture();
    if (!debugTouchBlocked && textEntryActive) {
        m_textEntry->handleTouch(app().input());
    } else if (!debugTouchBlocked && !progressDialogActive) {
        if (!lockScreenUp && dialogActiveNow && !platformPickerActive)
            m_dialog->handleTouch(app().input());

        if (!lockScreenUp && !dialogActiveNow && m_themeShop && m_themeShop->isActive())
            m_themeShop->handleTouch(app().input());

        // L e R viram a p--gina do cat--logo de temas. Roteado daqui porque -- onde a
        // entrada est--: a loja -- um widget e n--o alcan--a o Input por conta pr--pria.
        if (!lockScreenUp && m_themeShop && m_themeShop->isActive()
            && !dialogActiveNow) {
            const int delta = app().input().isDown(nxui::Button::L) ? -1
                            : app().input().isDown(nxui::Button::R) ? 1 : 0;
            if (delta != 0 && m_themeShop->stepCataloguePage(delta))
                m_audio.playSfx(Sfx::Navigate);
        }

        if (!lockScreenUp && !dialogActiveNow && m_gameGallery && m_gameGallery->isActive())
            m_gameGallery->handleTouch(app().input());

        if (!lockScreenUp && !dialogActiveNow && m_gameMods && m_gameMods->isActive())
            m_gameMods->handleTouch(app().input());

        if (!lockScreenUp && !dialogActiveNow && m_artworkScreen && m_artworkScreen->isActive()
            && !(m_gameGallery && m_gameGallery->isActive()))
            m_artworkScreen->handleTouch(app().input());

        if (!lockScreenUp && !dialogActiveNow && m_gameCheats && m_gameCheats->isActive())
            m_gameCheats->handleTouch(app().input());

        if (m_gameDetails && m_gameDetails->isActive()) {
            if (!lockScreenUp && !dialogActiveNow && !(m_gameMods && m_gameMods->isActive())
                && !(m_artworkScreen && m_artworkScreen->isActive())
                && !(m_gameCheats && m_gameCheats->isActive()) && !(m_gameGallery && m_gameGallery->isActive()))
                m_gameDetails->handleTouch(app().input());
            else
                m_gameDetails->cancelTouchGesture();
        }

        // The settings overlay stays active behind the controller test so it can be
        // returned to, but it must not keep taking touches while the test owns the
        // screen: the test routes raw touch input and the panel underneath is not
        // reachable.
        if (!lockScreenUp && !dialogActiveNow && m_settings && m_settings->isActive()
            && !(m_controllerTest && m_controllerTest->isActive()))
            m_settings->handleTouch(app().input());

        if (m_gameOptions && m_gameOptions->isActive()
            && !(m_steamGridDbPicker && m_steamGridDbPicker->isActive())
            && !(m_platformPicker && m_platformPicker->isActive()))
            m_gameOptions->handleTouch(app().input());

        if (m_steamGridDbPicker && m_steamGridDbPicker->isActive())
            m_steamGridDbPicker->handleTouch(app().input());

        if (!lockScreenUp && m_platformPicker && m_platformPicker->isActive())
            m_platformPicker->handleTouch(app().input());

        if (m_folderOptions && m_folderOptions->isActive())
            m_folderOptions->handleTouch(app().input());

        if (m_controllerTest && m_controllerTest->isActive())
            m_controllerTest->handleTouch(app().input());

        // The context menu owns folder and widget creation and is the topmost thing
        // on screen while it is up, so it takes touch before anything under it.
        if (!lockScreenUp && m_contextMenu && m_contextMenu->isActive())
            m_contextMenu->handleTouch(app().input());

        if (!lockScreenUp && m_openFolderId != 0 && m_folderHeader
            && m_folderHeader->isVisible() && app().input().touchDown()
            && !dialogActiveNow
            && !(m_contextMenu && m_contextMenu->isActive())
            && !(m_folderOptions && m_folderOptions->isActive())
            && m_folderHeader->rect().contains(app().input().touchX(),
                                               app().input().touchY())) {
            renameFolder(m_openFolderId);
        }

        if (!lockScreenUp && m_userSelect && m_userSelect->isActive())
            m_userSelect->handleTouch(app().input());

        if (!lockScreenUp && m_quickSettings && m_quickSettings->isActive())
            m_quickSettings->handleTouch(app().input());

        if (!lockScreenUp && m_mediaCenterButton)
            m_mediaCenterButton->handleTouch(app().input());

        if (!lockScreenUp && m_mediaCenterScreen && m_mediaCenterScreen->isActive())
            m_mediaCenterScreen->handleTouch(app().input());

    }

    if (m_dialogWasActive && !dialogActiveNow) {
        if (isCurrentFocusableWidget(m_dialogReturnFocus)) {
            m_suppressNextNavigateSfx = true;
            focusManager().setFocus(m_dialogReturnFocus);
        } else if (focusRoot() == &rootBox()) {
            focusGridSelection();
        }
        m_dialogReturnFocus = nullptr;
    }
    m_dialogWasActive = dialogActiveNow;

    if (!debugTouchBlocked && !lockScreenUp && m_userSelect && m_userSelect->isActive())
        m_userSelect->handleTouch(app().input());

    if (!debugTouchBlocked && !lockScreenUp && m_quickSettings && m_quickSettings->isActive())
        m_quickSettings->handleTouch(app().input());

    if (!debugTouchBlocked && !lockScreenUp && m_mediaCenterButton)
        m_mediaCenterButton->handleTouch(app().input());

    // Only while HOME's own screen has input: a tap under an overlay or the
    // download dialog must not reach the button behind it.
    if (!debugTouchBlocked && !lockScreenUp && !dialogActiveNow && m_browserButton &&
        m_navigator.route() == switchu::navigation::Route::Home && focusRoot() == &rootBox() &&
        !(m_launchAnim && m_launchAnim->isPlaying()))
        m_browserButton->handleTouch(app().input());

    if (!debugTouchBlocked && !lockScreenUp && !dialogActiveNow &&
        m_navigator.route() == switchu::navigation::Route::Home &&
        m_powerButton && m_powerButton->isVisible())
        m_powerButton->handleTouch(app().input());

    if (!debugTouchBlocked && !lockScreenUp && m_mediaCenterScreen && m_mediaCenterScreen->isActive())
        m_mediaCenterScreen->handleTouch(app().input());

    if (!(m_userSelect && m_userSelect->isActive())
        && !(m_dialog && m_dialog->isActive())
        && !(m_quickSettings && m_quickSettings->isActive())
        && !m_launchAnim->isPlaying())
    {
        auto* cur = focusManager().current();
        if (!cur || !cur->isFocusable() || cur == m_quickSettings.get()) {
            if (m_themeShop && m_themeShop->isActive()) {
                focusManager().setFocus(m_themeShop.get());
            } else if (m_gameGallery && m_gameGallery->isActive()) {
                focusManager().setFocus(m_gameGallery.get());
            } else if (m_gameMods && m_gameMods->isActive()) {
                focusManager().setFocus(m_gameMods.get());
            } else if (m_artworkScreen && m_artworkScreen->isActive()) {
                focusManager().setFocus(m_artworkScreen.get());
            } else if (m_gameCheats && m_gameCheats->isActive()) {
                focusManager().setFocus(m_gameCheats.get());
            } else if (m_gameDetails && m_gameDetails->isActive()) {
                focusManager().setFocus(m_gameDetails.get());
            } else if (m_settings && m_settings->isActive()) {
                focusManager().setFocus(m_settings.get());
            } else {
                auto* target = m_grid->focusManager().current();
                if (target)
                    focusManager().setFocus(target);
            }
        }
    }

    switchu::menu::frame_probe::mark("input-screens");
    m_sidebar.pumpAssets(app().gpu(), app().renderer());
    pumpIconPackApply();
    m_sidebar.update(dt, focusManager().current());

    if (m_pointerCursor) {
        bool showPointer = app().input().virtualPointerEnabled();
        m_pointerCursor->setVisible(showPointer);
        if (showPointer) {
            constexpr float kPointerSize = 30.f;
            float half = kPointerSize * 0.5f;
            nxui::Rect pointerRect {
                app().input().virtualPointerX() - half,
                app().input().virtualPointerY() - half,
                kPointerSize,
                kPointerSize,
            };
            m_pointerCursor->setOpacity(app().input().isTouching() ? 1.f : 0.92f);
            m_pointerCursor->moveTo(pointerRect, half, 0.06f);
        }
    }

    nxui::AnimationManager::instance().update(motionDt);
    switchu::menu::frame_probe::mark("sidebar-pointer-anim");

    // In dynamic-line mode, and while a layout morph is in flight, the focused
    // widget itself is moving. Sample its interpolated display rectangle every
    // frame so the focus ring remains attached to the app throughout.
    if (m_grid && (m_grid->isDynamicLine() || m_grid->isLayoutMorphing())) {
        auto* focused = focusManager().current();
        if (focused && focused->tag() == "glossy_icon")
            updateCursor();
    }

    // Sample the cursor after animation update to avoid one-frame lag.
    updateEditGhost(dt);

    if (m_editMode && m_editGhostIcon)
        m_editGhostIcon->update(dt);

    // Last, with this frame's state settled. The suspend countdown is held off
    // while a game is starting, while a title is running, and while a progress
    // dialog is up: none of those are somebody walking away. It deliberately
    // ignores the menu's own black low-power frame, which also turns rendering
    // off, because that state is the console sitting idle, which is precisely
    // when it should be heading for sleep.
    const bool sleepSuppressed =
        (m_launchAnim && m_launchAnim->isPlaying()) ||
        (m_progressDialog && m_progressDialog->isActive()) ||
        m_launcher.isAppRunning() ||
        (!app().renderEnabled() && !m_lockScreenLowPowerPrimed);

    m_sleepPlanTimer += dt;
    if (m_sleepPlanTimer >= kSleepPlanPollSeconds) {
        m_sleepPlanTimer = 0.f;
        const auto& plan = m_homeCore.status().latest();
        if (plan.sleepValid) {
            const bool docked = appletGetOperationMode() != AppletOperationMode_Handheld;
            m_lockScreen.setSleepDelaySeconds(
                sleepPlanSeconds(docked, docked ? plan.consoleSleep
                                                : plan.handheldSleep));
        }
    }

    m_lockScreen.update(dt, app().input(), sleepSuppressed);
    switchu::menu::frame_probe::mark("edit-lock");

    if (!m_lockScreen.hidesScene()) {
        // Any unlock starts rendering on this same loop iteration, so the
        // black low-power frame fades back into the normal menu immediately.
        m_lockScreenLowPowerPrimed = false;
        if (!app().renderEnabled()) {
            DebugLog::log("[lock] low power: presentation resumed");
            app().setRenderEnabled(true);
        }
    } else if (!m_lockScreenLowPowerPrimed) {
        // Leave rendering on for one frame: LockScreen::render() replaces the
        // menu with black, after which the static framebuffer can be kept.
        m_lockScreenLowPowerPrimed = true;
    } else {
        if (app().renderEnabled())
            DebugLog::log("[lock] low power: presentation stopped");
        app().setRenderEnabled(false);
        // Application::run() yields for 100 ms while presentation is disabled.
        // Do not add a second sleep here: the old 250 ms wait compounded with
        // that yield, reduced locked input polling to about 3 Hz, and dropped
        // short unlock presses after wake or undock.
    }

    updateFrontendSwitch(dt);
    switchu::menu::frame_probe::mark("tail");
}

bool WiiUMenuApp::frontendSwitchBlocked() const {
    return (m_launchAnim && m_launchAnim->isPlaying()) || m_lockScreen.isLocked() ||
           m_leaveCapturePending || m_leaveSplashPhase != LeaveSplashPhase::None ||
           !app().isRunning();
}

void WiiUMenuApp::updateFrontendSwitch(float dt) {
    // HomeNX D2. Runs last in onUpdate, so a HOME, sleep or launch handled
    // this frame vetoes the switch before it is requested.
    if (m_frontendSwitchQueued && !(m_settings && m_settings->isActive())) {
        m_frontendSwitchQueued = false;
        if (!frontendSwitchBlocked() && m_frontendSwitchFade < 0.f)
            m_frontendSwitchFade = 0.f;
        else
            DebugLog::log("[home] switch to cards refused (busy)");
    }
    if (m_frontendSwitchFade < 0.f)
        return;
    if (frontendSwitchBlocked()) {
        m_frontendSwitchFade = -1.f;
        DebugLog::log("[home] switch to cards cancelled");
        return;
    }
    m_frontendSwitchFade += dt;
    if (m_frontendSwitchFade < 0.18f)
        return;
    m_frontendSwitchFade = -1.f;
    // A config snapshot queued by closing Settings must land before the switch
    // saves the new style, or it would write Classic back over it.
    if (m_configSaveFuture.valid())
        m_configSaveFuture.wait();
    if (!home::switchFrontend(app(), m_homeCore, home::HomeStyle::Cards))
        DebugLog::log("[home] switch to cards not started");
}

// Hold Minus switches to Cards, as it switches back from Cards: one gesture for
// both frontends, whatever button the layout cycle uses. A short press keeps
// its old meaning (sort, or the layout cycle when that is on Minus).
void WiiUMenuApp::handleFrontendSwitchHold(float dt) {
    auto& input = app().input();
    if (input.isDown(nxui::Button::Minus)) {
        m_minusArmed = !input.isHeld(nxui::Button::Plus);
        m_minusFired = false;
        m_minusHeld = 0.f;
        return;
    }
    if (!input.isHeld(nxui::Button::Minus)) {
        if (input.isUp(nxui::Button::Minus))
            return; // release frame: the tap readers above saw the state
        m_minusArmed = false;
        m_minusFired = false;
        m_minusHeld = 0.f;
        return;
    }
    if (!m_minusArmed || m_minusFired)
        return;
    if (input.isHeld(nxui::Button::Plus)) {
        m_minusArmed = false; // Plus+Minus is the accessibility combo
        return;
    }
    m_minusHeld += dt;
    if (m_minusHeld < kFrontendHoldSeconds)
        return;
    m_minusFired = true;
    if (m_navigator.route() != switchu::navigation::Route::Home || focusRoot() != &rootBox() || m_editMode ||
        m_openFolderId != 0 || (m_progressDialog && m_progressDialog->isActive()))
        return;
    m_audio.playSfx(Sfx::Activate);
    m_frontendSwitchQueued = true;
}

void WiiUMenuApp::openBrowser() {
#ifdef SWITCHU_MENU
    auto& i18n = nxui::I18n::instance();
    const std::string path = home::installedBrowserPath();
    if (!path.empty()) {
        if (m_browserButton)
            m_browserButton->setInstalled(true);
        const std::string running = m_launcher.runningHomebrew();
        if (m_launcher.suspendedTitleId() != 0 &&
            (running == home::kBrowserNro || running == home::kLegacyBrowserNro)) {
            // BrowseNX is the suspended software: go back to it.
            resumeSuspendedApplication(m_launcher.suspendedTitleId(), "BrowseNX");
            return;
        }
        if (m_launcher.suspendedTitleId() != 0) {
            showSuspendedCloseDialog();
            return;
        }
        DebugLog::log("[home] browser -> %s", path.c_str());
        if (!m_launcher.launchNro(path, 0, {}, true))
            showHomebrewLaunchFailed();
        return;
    }
    if (m_browserFetch.running())
        return;
    if (!m_homeCore.net().online()) {
        m_audio.playSfx(Sfx::ModalShow);
        if (m_dialog) {
            m_dialogReturnFocus = focusManager().current();
            m_dialog->show(i18n.tr("cards.tile_browser", "Browser"),
                           i18n.tr("cards.browser_offline", "Connect to the internet to get BrowseNX."),
                           {{i18n.tr("button.ok", "OK"), []() {}, true}});
            focusManager().setFocus(m_dialog.get());
        }
        return;
    }
    if (!m_progressDialog || m_progressDialog->isActive())
        return;
    if (!m_browserFetch.start(m_homeCore.net(), m_threadPool, home::kBrowserUrl, home::kBrowserNro, "BrowseNX"))
        return;
    m_browserOpenWhenReady = true;
    m_progressDialog->setTheme(&m_theme);
    raiseOverlay(m_progressDialog);
    std::string title = i18n.tr("cards.fetch_title", "Getting {app}");
    if (const auto at = title.find("{app}"); at != std::string::npos)
        title.replace(at, 5, "BrowseNX");
    m_progressDialog->show(title, i18n.tr("cards.fetch_connecting", "Connecting to GitHub..."), -1.f);
    m_progressDialog->setCancelAction(i18n.tr("button.cancel", "Cancel"), [this]() {
        m_browserFetch.cancel();
        if (m_progressDialog)
            m_progressDialog->markCancelling(nxui::I18n::instance().tr("cards.fetch_cancelling", "Cancelling..."));
    });
    m_dialogReturnFocus = focusManager().current();
    focusManager().setFocus(m_progressDialog.get());
#endif
}

void WiiUMenuApp::syncBrowserFetch() {
    auto& i18n = nxui::I18n::instance();
    const auto state = m_browserFetch.poll();
    if (state == home::AppFetch::Idle)
        return;
    if (state == home::AppFetch::Running) {
        if (m_progressDialog && m_progressDialog->isActive() && !m_progressDialog->cancelRequested()) {
            std::string message;
            if (m_browserFetch.installing()) {
                message = i18n.tr("cards.fetch_installing", "Installing...");
            } else if (m_browserFetch.received() > 0) {
                char size[48];
                const double mb = static_cast<double>(m_browserFetch.received()) / (1024.0 * 1024.0);
                if (m_browserFetch.total() > 0)
                    std::snprintf(size, sizeof(size), " %.1f / %.1f MB", mb,
                                  static_cast<double>(m_browserFetch.total()) / (1024.0 * 1024.0));
                else
                    std::snprintf(size, sizeof(size), " %.1f MB", mb);
                message = i18n.tr("cards.fetch_downloading", "Downloading...") + size;
            } else {
                message = i18n.tr("cards.fetch_connecting", "Connecting to GitHub...");
            }
            m_progressDialog->updateState(message, m_browserFetch.progress());
        }
        return;
    }
    if (m_progressDialog && m_progressDialog->isActive())
        m_progressDialog->hide();
    if (isCurrentFocusableWidget(m_dialogReturnFocus))
        focusManager().setFocus(m_dialogReturnFocus);
    m_dialogReturnFocus = nullptr;
    const bool openNow = m_browserOpenWhenReady;
    m_browserOpenWhenReady = false;
    if (state == home::AppFetch::Done) {
        if (m_browserButton)
            m_browserButton->setInstalled(true);
        // Opened straight away unless something else took the screen.
        if (openNow && m_navigator.route() == switchu::navigation::Route::Home && focusRoot() == &rootBox() &&
            !m_lockScreen.isLocked())
            openBrowser();
        return;
    }
    if (state == home::AppFetch::Failed && m_dialog) {
        m_audio.playSfx(Sfx::ModalShow);
        m_dialogReturnFocus = focusManager().current();
        m_dialog->show(i18n.tr("cards.tile_browser", "Browser"),
                       i18n.tr("cards.browser_failed", "BrowseNX didn't download. Check the internet connection."),
                       {{i18n.tr("button.ok", "OK"), []() {}, true}});
        focusManager().setFocus(m_dialog.get());
    }
}

std::vector<WiiUMenuApp::ActionHint> WiiUMenuApp::buildActionHints() {
    std::vector<ActionHint> hints;
    auto& i18n = nxui::I18n::instance();
    auto add = [&](const std::string& icon, const std::string& label) {
        if (!icon.empty() && !label.empty())
            hints.push_back({icon, label});
    };
    auto hasIcon = [&](const std::string& icon) {
        return std::any_of(hints.begin(), hints.end(),
                           [&](const ActionHint& h) { return h.icon == icon; });
    };
    auto addVoiceControls = [&]() {
        if (!m_config.accessibilityEnabled)
            return;
        add(buttonGlyph(nxui::Button::L), i18n.tr("hint.repeat", "Repeat"));
        add(buttonGlyph(nxui::Button::Plus) + buttonGlyph(nxui::Button::Minus),
            i18n.tr("hint.voice", "Voice"));
    };

    if (m_launchAnim && m_launchAnim->isPlaying())
        return hints;

    if (m_quickSettings && m_quickSettings->isActive()) {
        add(dpadGlyph(), i18n.tr("hint.navigate", "Navigate"));
        add(buttonGlyph(nxui::Button::A), i18n.tr("hint.select", "Select"));
        add(buttonGlyph(nxui::Button::B), i18n.tr("hint.close", "Close"));
        return hints;
    }

    if (m_contextMenu && m_contextMenu->isActive()) {
        add(dpadGlyph(), i18n.tr("hint.navigate", "Navigate"));
        add(buttonGlyph(nxui::Button::A), i18n.tr("hint.select", "Select"));
        add(buttonGlyph(nxui::Button::B), i18n.tr("hint.back", "Back"));
        return hints;
    }

    if (m_dialog && m_dialog->isActive()) {
        add(buttonGlyph(nxui::Button::A), i18n.tr("hint.confirm", "Confirm"));
        add(buttonGlyph(nxui::Button::B), i18n.tr("hint.back", "Back"));
        addVoiceControls();
        return hints;
    }

    if (m_userSelect && m_userSelect->isActive()) {
        add(dpadGlyph(), i18n.tr("hint.navigate", "Navigate"));
        add(buttonGlyph(nxui::Button::A), i18n.tr("hint.select", "Select"));
        add(buttonGlyph(nxui::Button::B), i18n.tr("hint.back", "Back"));
        addVoiceControls();
        return hints;
    }

    if (m_mediaCenterScreen && m_mediaCenterScreen->isActive()) {
        add(dpadGlyph(), i18n.tr("hint.navigate", "Navigate"));
        add(buttonGlyph(nxui::Button::A), i18n.tr("hint.select", "Select"));
        add(buttonGlyph(nxui::Button::L) + buttonGlyph(nxui::Button::R),
            i18n.tr("media.hint_lists", "Playlist / Themes"));
        add(buttonGlyph(nxui::Button::B), i18n.tr("hint.back", "Back"));
        addVoiceControls();
        return hints;
    }

    if (m_steamGridDbPicker && m_steamGridDbPicker->isActive()) {
        add(dpadGlyph(), i18n.tr("hint.navigate", "Navigate"));
        add(buttonGlyph(nxui::Button::A), i18n.tr("hint.select", "Select"));
        add(buttonGlyph(nxui::Button::X), i18n.tr("hint.search", "Search"));
        add(buttonGlyph(nxui::Button::B), i18n.tr("hint.back", "Back"));
        addVoiceControls();
        return hints;
    }

    if (m_platformPicker && m_platformPicker->isActive()) {
        add(dpadGlyph(), i18n.tr("hint.navigate", "Navigate"));
        add(buttonGlyph(nxui::Button::A), i18n.tr("hint.select", "Select"));
        add(buttonGlyph(nxui::Button::B), i18n.tr("hint.back", "Back"));
        addVoiceControls();
        return hints;
    }

    if (m_themeShop && m_themeShop->isActive()) {
        add(dpadGlyph(), i18n.tr("hint.navigate", "Navigate"));
        add(buttonGlyph(nxui::Button::A), i18n.tr("hint.select", "Select"));
        add(buttonGlyph(nxui::Button::B), i18n.tr("hint.back", "Back"));
        add(buttonGlyph(nxui::Button::X), i18n.tr("hint.search", "Search"));
        addVoiceControls();
        return hints;
    }

    if (m_gameGallery && m_gameGallery->isActive()) {
        add(dpadGlyph(), i18n.tr("hint.navigate", "Navigate"));
        add(buttonGlyph(nxui::Button::A), i18n.tr("hint.select", "Select"));
        if (!m_gameGallery->isFullscreen())
            add(buttonGlyph(nxui::Button::X), i18n.tr("dialog.gallery_dimension_filter", "Change dimensions"));
        if (!m_gameGallery->isFullscreen())
            add(buttonGlyph(nxui::Button::Plus), i18n.tr("dialog.gallery_apply", "Use image"));
        add(buttonGlyph(nxui::Button::Minus), i18n.tr("dialog.gallery_restore", "Restore default"));
        add(buttonGlyph(nxui::Button::B), i18n.tr("hint.back", "Back"));
        addVoiceControls();
        return hints;
    }

    if (m_artworkScreen && m_artworkScreen->isActive()) {
        add(dpadGlyph(), i18n.tr("hint.navigate", "Navigate"));
        add(buttonGlyph(nxui::Button::A), i18n.tr("hint.select", "Select"));
        add(buttonGlyph(nxui::Button::B), i18n.tr("hint.back", "Back"));
        addVoiceControls();
        return hints;
    }

    if (m_gameMods && m_gameMods->isActive()) {
        add(dpadGlyph(), i18n.tr("hint.navigate", "Navigate"));
        add(buttonGlyph(nxui::Button::A), i18n.tr("hint.select", "Select"));
        add(buttonGlyph(nxui::Button::X), i18n.tr("dialog.mods_remove", "Remove"));
        add(buttonGlyph(nxui::Button::B), i18n.tr("hint.back", "Back"));
        addVoiceControls();
        return hints;
    }

    if (m_gameCheats && m_gameCheats->isActive()) {
        add(dpadGlyph(), i18n.tr("hint.navigate", "Navigate"));
        if (m_gameCheats->buildCount() > 1) {
            add(buttonGlyph(nxui::Button::L) + buttonGlyph(nxui::Button::R),
                i18n.tr("dialog.cheats_build_id", "Build"));
        }
        add(buttonGlyph(nxui::Button::A), i18n.tr("hint.select", "Select"));
        add(buttonGlyph(nxui::Button::X), i18n.tr("dialog.cheats_toggle_all", "Toggle all"));
        add(buttonGlyph(nxui::Button::B), i18n.tr("hint.back", "Back"));
        addVoiceControls();
        return hints;
    }

    if (m_gameDetails && m_gameDetails->isActive()) {
        add(dpadGlyph(), i18n.tr("hint.navigate", "Navigate"));
        const auto kind = m_gameDetails->hintKind();
        switch (kind) {
        case dossier::HintKind::ActionFocused:
            add(buttonGlyph(nxui::Button::A), i18n.tr("hint.select", "Select"));
            break;
        case dossier::HintKind::SummaryRetry:
            add(buttonGlyph(nxui::Button::A), i18n.tr("dialog.details_retry", "Retry"));
            break;
        case dossier::HintKind::SummaryReadMore:
            if (m_gameDetails->summaryCanExpand())
                add(buttonGlyph(nxui::Button::A), i18n.tr("dialog.details_read_more", "Read more"));
            break;
        case dossier::HintKind::SummaryCollapse:
            add(buttonGlyph(nxui::Button::A), i18n.tr("hint.close", "Close"));
            break;
        case dossier::HintKind::ScreenshotFocused:
            add(buttonGlyph(nxui::Button::A), i18n.tr("dialog.details_expand", "Expand image"));
            break;
        case dossier::HintKind::ImageExpanded:
            break;
        }
        const bool dossierCloses = kind == dossier::HintKind::ImageExpanded ||
                                   kind == dossier::HintKind::SummaryCollapse;
        add(buttonGlyph(nxui::Button::B), i18n.tr(dossierCloses ? "hint.close" : "hint.back", dossierCloses ? "Close" : "Back"));
        addVoiceControls();
        return hints;
    }

    if (m_launcherScreen && m_launcherScreen->isActive()) {
        // Homebrew / System lists (F4): same glyph capsules as every overlay.
        add(dpadGlyph(), i18n.tr("hint.navigate", "Navigate"));
        if (m_launcherScreen->selectedHasAction())
            add(buttonGlyph(nxui::Button::A), i18n.tr("hint.open", "Open"));
        if (m_launcherScreen->selectedHasOptions())
            add(buttonGlyph(nxui::Button::X), i18n.tr("hint.options", "Options"));
        if (m_launcherScreen->previewScrolls())
            add(buttonGlyph(nxui::Button::ZL) + buttonGlyph(nxui::Button::ZR), i18n.tr("hint.scroll", "Scroll"));
        add(buttonGlyph(nxui::Button::B), i18n.tr("hint.back", "Back"));
        addVoiceControls();
        return hints;
    }

    if ((m_controllerTest && m_controllerTest->isActive()) ||
        (m_textEntry && m_textEntry->isActive()) ||
        (m_gameOptions && m_gameOptions->isActive()) ||
        (m_folderOptions && m_folderOptions->isActive()))
        return hints;

    if (m_activityLog && m_activityLog->isActive()) {
        add(dpadGlyph(), i18n.tr("hint.navigate", "Navigate"));
        if (m_activityLog->activeTabIndex() == 2 || m_activityLog->focusArea() == TabbedOverlayScreen::FocusArea::Content) {
            add(buttonGlyph(nxui::Button::A), i18n.tr("hint.select", "Select"));
        }
        if (m_activityLog->activeTabIndex() != 2) {
            add(buttonGlyph(nxui::Button::ZL) + buttonGlyph(nxui::Button::ZR),
                i18n.tr("activity_log.hint_step", "Change Date"));
            add(buttonGlyph(nxui::Button::Y), i18n.tr("activity_log.hint_today", "Today"));
        }
        add(buttonGlyph(nxui::Button::B), i18n.tr("hint.back", "Back"));
        addVoiceControls();
        return hints;
    }

    if (m_settings && m_settings->isActive()) {
        add(dpadGlyph(), i18n.tr("hint.navigate", "Navigate"));
        add(buttonGlyph(nxui::Button::A), i18n.tr("hint.select", "Select"));
        add(buttonGlyph(nxui::Button::B), i18n.tr("hint.back", "Back"));
        addVoiceControls();
        return hints;
    }

    if (m_editMode) {
        add(dpadGlyph(), i18n.tr("hint.move", "Move"));
        add(buttonGlyph(nxui::Button::A), i18n.tr("hint.place", "Place"));
        add(buttonGlyph(nxui::Button::B), m_openFolderId != 0
            ? i18n.tr("folder.leave_while_moving", "Leave folder")
            : i18n.tr("hint.cancel", "Cancel"));
        addVoiceControls();
        return hints;
    }

    if (m_openFolderId != 0)
        add(buttonGlyph(nxui::Button::B), i18n.tr("hint.back", "Back"));

    const bool viewOnMinus = (m_config.viewSwitchButton == "Minus" || m_config.viewSwitchButton == "-");
    const auto viewBtn = viewOnMinus ? nxui::Button::Minus : nxui::Button::R;
    const auto sortBtn = viewOnMinus ? nxui::Button::R : nxui::Button::Minus;

    if (m_appLayoutMode == AppLayoutMode::Metro && focusRoot() == &rootBox() && m_openFolderId == 0) {
        nxui::Widget* cur = focusManager().current();
        if (cur && cur->tag() == "glossy_icon") {
            auto* icon = static_cast<GlossyIcon*>(cur);
            if (icon->titleId() >= 0xF000000000000000ULL || icon->entryKind() == GridEntryKind::Folder) {
                add(buttonGlyph(nxui::Button::A), i18n.tr("hint.open", "Open"));
            } else if (gridTitleSuspended(icon->titleId())) {
                add(buttonGlyph(nxui::Button::A), i18n.tr("hint.resume", "Resume"));
            } else {
                add(buttonGlyph(nxui::Button::A), i18n.tr("hint.launch", "Launch"));
            }
            add(buttonGlyph(nxui::Button::Y), i18n.tr("hint.tile_size", "Tile Size"));
            add(buttonGlyph(nxui::Button::Plus), i18n.tr("hint.options", "Options"));
            add(buttonGlyph(viewBtn), i18n.tr("hint.switch_layout", "Switch view"));
            return hints;
        }
    }

    nxui::Widget* cur = focusManager().current();
    if (cur && cur->tag() == "glossy_icon") {
        auto* icon = static_cast<GlossyIcon*>(cur);
        if (icon->titleId() != 0) {
            const int index = findTitleIndex(icon->titleId());
            const AppEntry* entry = index >= 0 ? &m_model.at(index) : nullptr;
            if (entry && entry->isFolder()) {
                add(buttonGlyph(nxui::Button::A), i18n.tr("folder.open", "Open"));
                add(buttonGlyph(nxui::Button::Plus), i18n.tr("hint.options", "Options"));
                if (m_openFolderId == 0)
                    add(buttonGlyph(nxui::Button::Y), i18n.tr("hint.move", "Move"));
            } else if (entry && entry->isWidget()) {
                if (switchu::widgets::isLauncherWidget(entry->widgetType))
                    add(buttonGlyph(nxui::Button::A), i18n.tr("hint.open", "Open"));
#ifdef SWITCHU_MENU
                if (gridTitleSuspended(icon->titleId()))
                    add(buttonGlyph(nxui::Button::X), i18n.tr("hint.close", "Close"));
#endif
                add(buttonGlyph(nxui::Button::Plus), i18n.tr("hint.options", "Options"));
                if (m_openFolderId == 0)
                    add(buttonGlyph(nxui::Button::Y), i18n.tr("hint.move", "Move"));
            } else {
#ifdef SWITCHU_MENU
            add(buttonGlyph(nxui::Button::A),
                gridTitleSuspended(icon->titleId())
                    ? i18n.tr("hint.resume", "Resume")
                    : i18n.tr("hint.launch", "Launch"));
            if (gridTitleSuspended(icon->titleId()))
                add(buttonGlyph(nxui::Button::X), i18n.tr("hint.close", "Close"));
            else if (m_openFolderId != 0)
                add(buttonGlyph(nxui::Button::X), i18n.tr("folder.remove_game", "Remove from folder"));
#else
            add(buttonGlyph(nxui::Button::A), i18n.tr("hint.open", "Open"));
#endif
            // The hint carries the current mode, not the word "Sort": a hint
            // that only names the button leaves someone pressing it to find
            // out what it does and what it just did.
            // Not in the dynamic line. Sorting projects a different order onto
            // the same slots, and the line renders slot order as a ring, so the
            // row rearranged itself around the cursor for no gain. Advertising
            // a button that now does nothing there would be worse than not
            // having it.
            if (m_openFolderId == 0 && !isCarouselLayout())
                add(buttonGlyph(sortBtn), sortModeLabel());
#ifdef SWITCHU_MENU
            if (entry && entry->isApplication())
                add(buttonGlyph(nxui::Button::RStick), i18n.tr("hint.favorite", "Favorite"));
            add(buttonGlyph(nxui::Button::LStick), i18n.tr("quicksettings.hint_shortcut", "Quick Settings"));
            // The options menu was reachable and unannounced: every other
            // button on this icon is listed here, so somebody who never pressed
            // + had no way to learn that software information and delete exist.
            add(buttonGlyph(nxui::Button::Plus), i18n.tr("hint.options", "Options"));
#endif
            if (m_openFolderId == 0)
                add(buttonGlyph(nxui::Button::Y), i18n.tr("hint.move", "Move"));
            else
                add(buttonGlyph(nxui::Button::Y), i18n.tr("folder.move", "Move"));
            }
        } else if (m_openFolderId == 0) {
#ifdef SWITCHU_MENU
            add(buttonGlyph(nxui::Button::Plus), i18n.tr("add.title", "Add"));
#endif
            if (deletePageAvailable()) {
                add(buttonGlyph(nxui::Button::ZL), i18n.tr("folder.delete_page", "Delete page"));
            }
            if (!isCarouselLayout()) {
                add(buttonGlyph(sortBtn), sortModeLabel());
            }
            add(buttonGlyph(viewBtn), i18n.tr("hint.switch_layout", "Switch view"));
        } else if (m_openFolderId != 0 && deletePageAvailable()) {
            add(buttonGlyph(nxui::Button::ZL), i18n.tr("folder.delete_page", "Delete page"));
        }
    } else if (cur) {
        for (const auto& btn : m_sidebar.leftButtons()) {
            if (btn.get() == cur) {
                add(buttonGlyph(nxui::Button::A), btn->label());
                break;
            }
        }
        for (const auto& btn : m_sidebar.rightButtons()) {
            if (btn.get() == cur) {
                add(buttonGlyph(nxui::Button::A), btn->label());
                break;
            }
        }
        for (const auto& avatar : m_userAvatarButtons) {
            if (avatar.get() == cur) {
                add(buttonGlyph(nxui::Button::A), i18n.tr("hint.profile", "Profile"));
                break;
            }
        }
    }

    if (m_navigator.route() == switchu::navigation::Route::Home && !m_editMode) {
        if (m_openFolderId == 0 && !hasIcon(buttonGlyph(sortBtn)) && !isCarouselLayout()) {
            add(buttonGlyph(sortBtn), sortModeLabel());
        }
        if (m_openFolderId == 0 && !hasIcon(buttonGlyph(viewBtn))) {
            add(buttonGlyph(viewBtn),
                i18n.tr("hint.switch_layout", "Switch view"));
        }
        if (!hasIcon(buttonGlyph(nxui::Button::LStick))) {
            add(buttonGlyph(nxui::Button::LStick),
                i18n.tr("quicksettings.hint_shortcut", "Quick Settings"));
        }
        // The icon font holds only button glyphs: "(hold)" belongs in the
        // label, or it renders as a row of missing-glyph boxes.
        if (m_openFolderId == 0)
            add(buttonGlyph(nxui::Button::Minus),
                i18n.tr("hint.hold", "(hold)") + " " + i18n.tr("hint.switch_to_cards", "Cards"));
    }
    addVoiceControls();

    return hints;
}

float WiiUMenuApp::hintCapsuleWidth(const std::string& icon, const std::string& label) {
    return kHintCapPadX * 2.f
         + m_fontIcons.measure(icon).x * kHintIconScale
         + kHintIconGap
         + m_fontSmall.measure(label).x * kHintTextScale;
}

void WiiUMenuApp::syncHintCapsules(float dt) {
    std::vector<ActionHint> hints = buildActionHints();
    if ((int)hints.size() > kHintMaxItems)
        hints.resize((size_t)kHintMaxItems);

    bool sameBindings = hints.size() == m_hintCapsules.size();
    for (size_t i = 0; sameBindings && i < hints.size(); ++i)
        sameBindings = hints[i].icon == m_hintCapsules[i].icon;

    if (!sameBindings) {
        m_hintCapsules.clear();
        m_hintCapsules.reserve(hints.size());
        for (const auto& h : hints) {
            HintCapsule capsule;
            capsule.icon = h.icon;
            capsule.label = h.label;
            capsule.width = capsule.widthFrom = capsule.widthTo =
                hintCapsuleWidth(h.icon, h.label);
            m_hintCapsules.push_back(std::move(capsule));
        }
        if (!hints.empty()) {
            if (!m_hintCapsulesInitialized) {
                m_hintCapsulesInitialized = true;
                m_hintContentReveal.setImmediate(1.f);
            } else {
                m_hintContentReveal.setImmediate(0.45f);
                m_hintContentReveal.set(1.f, 0.18f, nxui::Easing::outCubic);
            }
        }
    } else {
        for (size_t i = 0; i < hints.size(); ++i) {
            HintCapsule& capsule = m_hintCapsules[i];
            if (capsule.label == hints[i].label)
                continue;
            capsule.outgoing = capsule.label;
            capsule.label = hints[i].label;
            capsule.swapT = 0.f;
            capsule.widthFrom = capsule.width;
            capsule.widthTo = hintCapsuleWidth(capsule.icon, capsule.label);
            capsule.widthT = 0.f;
        }
    }

    for (HintCapsule& capsule : m_hintCapsules) {
        if (capsule.widthT < 1.f) {
            capsule.widthT = std::min(1.f, capsule.widthT + dt / kHintWidthDur);
            capsule.width = capsule.widthFrom +
                (capsule.widthTo - capsule.widthFrom) *
                nxui::Easing::outCubic(capsule.widthT);
        }
        if (capsule.swapT < 1.f) {
            capsule.swapT = std::min(1.f, capsule.swapT + dt / kHintSwapDur);
            if (capsule.swapT >= 1.f)
                capsule.outgoing.clear();
        }
    }
}

void WiiUMenuApp::renderActionHintBar(nxui::Renderer& ren) {
    const int count = (int)m_hintCapsules.size();
    if (count <= 0)
        return;

    // The row is right-aligned and the title pill is centred, so a long title
    // ran straight into the first capsule. Wrapping is already how this bar
    // handles not fitting; it just never knew what else was on the line. Giving
    // it the space the pill leaves free turns the overlap into a second row,
    // which grows upward and away from the pill. Overlays do not show the pill,
    // so they keep the full width available to stay on a single row.
    float rowMaxW = (focusRoot() != &rootBox() || m_appLayoutMode == AppLayoutMode::Metro) ? 1200.f : kHintRowMaxW;
    if (focusRoot() == &rootBox() && m_appLayoutMode != AppLayoutMode::Metro && m_titlePill && m_titlePill->isVisible()) {
        const nxui::Rect pill = m_titlePill->rect();
        if (pill.width > 1.f) {
            const float free = 1280.f - kHintEdgeX - pill.right() - kHintPillGap;
            rowMaxW = std::clamp(free, kHintRowMinW, kHintRowMaxW);
        }
    }

    std::vector<std::pair<int, int>> rows;
    for (int i = 0; i < count;) {
        float width = 0.f;
        int end = i;
        while (end < count) {
            const float add = m_hintCapsules[(size_t)end].width +
                              (end > i ? kHintCapGap : 0.f);
            if (end > i && width + add > rowMaxW)
                break;
            width += add;
            ++end;
        }
        rows.emplace_back(i, end);
        i = end;
    }

    const float reveal = std::clamp(m_hintContentReveal.value(), 0.f, 1.f);
    const float blockH = rows.size() * kHintCapH +
                         (rows.size() - 1) * kHintRowGap;
    float y = 720.f - kHintEdgeY - blockH + (1.f - reveal) * 4.f;
    // The capsules draw their own frosted fill rather than going through the
    // glass paths, so the player's solid window colour has to be applied here
    // (Theme Shop > OmniLaunch); the corner setting already reaches them.
    const auto& look = nxui::Appearance::get();
    const nxui::Color tint = look.solidPanels
        ? look.panelColor
        : m_theme.panelBase.withAlpha(m_theme.mode == nxui::ThemeMode::Dark ? 0.30f : 0.24f);

    for (const auto& row : rows) {
        const int first = row.first;
        const int last = row.second;
        float rowW = 0.f;
        for (int i = first; i < last; ++i)
            rowW += m_hintCapsules[(size_t)i].width +
                    (i > first ? kHintCapGap : 0.f);

        float x = 1280.f - kHintEdgeX - rowW;
        for (int i = first; i < last; ++i) {
            const HintCapsule& capsule = m_hintCapsules[(size_t)i];
            const nxui::Rect cap = {x, y, capsule.width, kHintCapH};
            const float radius = kHintCapH * 0.5f;
            ren.drawRoundedRect({cap.x, cap.y + 3.f, cap.width, cap.height},
                                nxui::Color(0.f, 0.f, 0.f, 0.14f * reveal), radius);
            ren.drawFrostedInset(cap, tint.withAlpha(tint.a * reveal),
                                 m_theme.panelBorder.withAlpha(0.24f * reveal),
                                 m_theme.panelHighlight.withAlpha(0.08f * reveal),
                                 radius, 0.86f);

            const nxui::Vec2 iconSize = m_fontIcons.measure(capsule.icon);
            const float iconW = iconSize.x * kHintIconScale;
            ren.drawText(capsule.icon,
                         {cap.x + kHintCapPadX,
                          cap.y + (kHintCapH - iconSize.y * kHintIconScale) * 0.5f},
                         &m_fontIcons,
                         m_theme.textPrimary.withAlpha(0.94f * reveal),
                         kHintIconScale);

            const float textX = cap.x + kHintCapPadX + iconW + kHintIconGap;
            const float swap = nxui::Easing::outCubic(
                std::clamp(capsule.swapT, 0.f, 1.f));
            ren.pushClipRect(cap);
            if (!capsule.outgoing.empty()) {
                const nxui::Vec2 outgoingSize = m_fontSmall.measure(capsule.outgoing);
                ren.drawText(capsule.outgoing,
                             {textX - 7.f * swap,
                              cap.y + (kHintCapH - outgoingSize.y * kHintTextScale) * 0.5f},
                             &m_fontSmall,
                             m_theme.textSecondary.withAlpha(
                                 0.90f * reveal * (1.f - swap)),
                             kHintTextScale);
            }
            const nxui::Vec2 labelSize = m_fontSmall.measure(capsule.label);
            ren.drawText(capsule.label,
                         {textX + 7.f * (1.f - swap),
                          cap.y + (kHintCapH - labelSize.y * kHintTextScale) * 0.5f},
                         &m_fontSmall,
                         m_theme.textSecondary.withAlpha(0.90f * reveal * swap),
                         kHintTextScale);
            ren.popClipRect();
            x += capsule.width + kHintCapGap;
        }
        y += kHintCapH + kHintRowGap;
    }
}

void WiiUMenuApp::renderActionHintPanel(nxui::Renderer& ren) {
    std::vector<ActionHint> hints = buildActionHints();
    if (hints.empty())
        return;

    constexpr float kIconScale = 0.66f;
    constexpr float kTextScale = 0.54f;
    constexpr float kRowH = 22.f;
    constexpr float kRowGap = 3.f;
    constexpr float kPadX = 10.f;
    constexpr float kPadY = 8.f;
    constexpr float kIconTextGap = 6.f;
    constexpr float kScreenMargin = 18.f;
    int count = std::min((int)hints.size(), kHintMaxItems);
    if (count <= 0)
        return;

    float contentW = 0.f;
    for (int i = 0; i < count; ++i) {
        nxui::Vec2 iconSize = m_fontIcons.measure(hints[(size_t)i].icon);
        nxui::Vec2 labelSize = m_fontSmall.measure(hints[(size_t)i].label);
        contentW = std::max(contentW,
                            iconSize.x * kIconScale + kIconTextGap + labelSize.x * kTextScale);
    }

    float panelW = std::clamp(contentW + kPadX * 2.f, 104.f, 210.f);
    float panelH = kPadY * 2.f + count * kRowH + (count - 1) * kRowGap;
    std::string signature;
    for (int i = 0; i < count; ++i) {
        signature += hints[(size_t)i].icon;
        signature += '\n';
        signature += hints[(size_t)i].label;
        signature += '\n';
    }

    if (!m_hintPanelInitialized) {
        m_hintPanelInitialized = true;
        m_hintPanelW.setImmediate(panelW);
        m_hintPanelH.setImmediate(panelH);
        m_hintContentReveal.setImmediate(1.f);
        m_hintSignature = signature;
    } else {
        if (std::abs(m_hintPanelW.target() - panelW) > 0.5f)
            m_hintPanelW.set(panelW, 0.20f, nxui::Easing::outCubic);
        if (std::abs(m_hintPanelH.target() - panelH) > 0.5f)
            m_hintPanelH.set(panelH, 0.20f, nxui::Easing::outCubic);
        if (m_hintSignature != signature) {
            m_hintSignature = signature;
            m_hintContentReveal.setImmediate(0.45f);
            m_hintContentReveal.set(1.f, 0.18f, nxui::Easing::outCubic);
        }
    }

    panelW = std::max(1.f, m_hintPanelW.value());
    panelH = std::max(1.f, m_hintPanelH.value());

    nxui::Rect panel = {
        1280.f - kScreenMargin - panelW,
        720.f - kScreenMargin - panelH,
        panelW,
        panelH
    };
    float radius = 16.f;

    ren.drawRoundedRect({panel.x + 0.f, panel.y + 4.f, panel.width, panel.height},
                        nxui::Color(0.f, 0.f, 0.f, 0.12f),
                        radius);

    nxui::LiquidGlassSettings savedGlass = ren.liquidGlassSettings();
    auto& glass = ren.liquidGlassSettings();
    glass.refractionIntensity = 0.018f;
    glass.blurIntensity = 0.10f;
    glass.noiseIntensity = 0.0f;
    glass.glowIntensity = 0.035f;
    glass.saturation = 0.96f;
    glass.opacityMultiplier = 1.0f;
    glass.roughness = 0.004f;
    glass.powerFactor = 18.0f;

    nxui::Color tint = m_theme.panelBase.withAlpha(m_theme.mode == nxui::ThemeMode::Dark ? 0.22f : 0.18f);
    ren.drawLiquidGlass(0, panel, radius, tint, 0.86f, m_theme.mode == nxui::ThemeMode::Dark ? 0.08f : 0.04f);
    ren.liquidGlassSettings() = savedGlass;

    ren.drawRoundedRect(panel, m_theme.panelBase.withAlpha(m_theme.mode == nxui::ThemeMode::Dark ? 0.10f : 0.08f), radius);

    ren.pushClipRect(panel.shrunk(3.f));

    float reveal = std::clamp(m_hintContentReveal.value(), 0.f, 1.f);
    float y = panel.y + kPadY + (1.f - reveal) * 4.f;
    for (int i = 0; i < count; ++i) {
        const auto& hint = hints[(size_t)i];
        nxui::Vec2 iconSize = m_fontIcons.measure(hint.icon);
        nxui::Vec2 labelSize = m_fontSmall.measure(hint.label);
        float iconX = panel.x + kPadX;
        float iconY = y + (kRowH - iconSize.y * kIconScale) * 0.5f;
        float labelX = iconX + iconSize.x * kIconScale + 7.f;
        float labelY = y + (kRowH - labelSize.y * kTextScale) * 0.5f;

        ren.drawText(hint.icon, {iconX, iconY}, &m_fontIcons,
                     m_theme.textPrimary.withAlpha(0.88f * reveal), kIconScale);
        ren.drawText(hint.label, {labelX, labelY}, &m_fontSmall,
                     m_theme.textSecondary.withAlpha(0.82f * reveal), kTextScale);
        y += kRowH + kRowGap;
    }

    ren.popClipRect();
}

bool WiiUMenuApp::pagingAvailable() {
    if (m_navigator.route() != switchu::navigation::Route::Home
        || focusRoot() != &rootBox() || !m_grid)
        return false;
    if (isXmbLayout() || isListLayout() || isMetroLayout())
        return false;
    // Neither carousel view has pages; ZL/ZR step them one icon at a time, so
    // the arrows are offered whenever there is a neighbour to step to.
    if (isCarouselLayout())
        return dynamicLineNeighbour(-1) >= 0 || dynamicLineNeighbour(+1) >= 0;
    return m_grid->totalPages() > 1;
}

// Next focusable icon on one side of the focused one, wrapping around the end
// of the line, or -1 when there is no other one to move to. ZL/ZR and the d-pad
// share this, so both cycle the carousel the same way.
int WiiUMenuApp::dynamicLineNeighbour(int dir) const {
    if (!m_grid || dir == 0)
        return -1;
    const auto& icons = m_grid->allIcons();
    const int count = static_cast<int>(icons.size());
    const int focused = m_grid->focusedGlobalIndex();
    if (focused < 0 || count <= 0)
        return -1;
    const int step = dir > 0 ? 1 : -1;
    for (int offset = 1; offset <= count; ++offset) {
        const int candidate = ((focused + step * offset) % count + count) % count;
        if (candidate == focused)
            break;
        const auto& icon = icons[static_cast<std::size_t>(candidate)];
        if (icon && icon->isFocusable())
            return candidate;
    }
    return -1;
}

bool WiiUMenuApp::stepDynamicLine(int dir) {
    const int target = dynamicLineNeighbour(dir);
    if (target < 0 || !m_grid->focusGlobalIndex(target))
        return false;
    if (auto* focused = m_grid->focusManager().current())
        focusManager().setFocus(focused);
    m_audio.playSfx(Sfx::PageChange);
    kickPageArrow(dir);
    return true;
}

int WiiUMenuApp::listNeighbour(int dir) const {
    if (!m_grid || dir == 0)
        return -1;
    const auto& icons = m_grid->allIcons();
    const int count = static_cast<int>(icons.size());
    const int focused = m_grid->focusedGlobalIndex();
    if (focused < 0 || count <= 0)
        return -1;
    const int step = dir > 0 ? 1 : -1;
    for (int offset = 1; offset <= count; ++offset) {
        const int candidate = focused + step * offset;
        if (candidate < 0 || candidate >= count)
            break;
        const auto& icon = icons[static_cast<std::size_t>(candidate)];
        if (icon && icon->isFocusable())
            return candidate;
    }
    return -1;
}

bool WiiUMenuApp::stepList(int dir) {
    const int target = listNeighbour(dir);
    if (target < 0 || !m_grid->focusGlobalIndex(target))
        return false;
    if (auto* focused = m_grid->focusManager().current())
        focusManager().setFocus(focused);
    m_audio.playSfx(Sfx::PageChange);
    return true;
}

bool WiiUMenuApp::jumpList(int dir) {
    if (!m_grid || dir == 0)
        return false;
    const auto& icons = m_grid->allIcons();
    const int count = static_cast<int>(icons.size());
    const int focused = m_grid->focusedGlobalIndex();
    if (focused < 0 || count <= 0)
        return false;
    int target = std::clamp(focused + dir * 5, 0, count - 1);
    while (target >= 0 && target < count) {
        const auto& icon = icons[static_cast<std::size_t>(target)];
        if (icon && icon->isFocusable()) {
            if (m_grid->focusGlobalIndex(target)) {
                if (auto* f = m_grid->focusManager().current())
                    focusManager().setFocus(f);
                m_audio.playSfx(Sfx::PageChange);
                return true;
            }
        }
        target += (dir > 0 ? 1 : -1);
    }
    return false;
}

nxui::Rect WiiUMenuApp::pageArrowRect(bool left) {
    const float inset = isCarouselLayout() ? kLineArrowInset : kPageArrowInset;
    const float cx = left ? inset : 1280.f - inset;
    const float cy = m_arrowCenterY.value();
    return {cx - kPageArrowW * 0.5f, cy - kPageArrowH * 0.5f,
            kPageArrowW, kPageArrowH};
}

void WiiUMenuApp::kickPageArrow(int dir) {
    (dir < 0 ? m_arrowAnimLeft : m_arrowAnimRight).press = 1.f;
}

bool WiiUMenuApp::addPageAvailable() {
    if (isCarouselLayout() || isXmbLayout() || isListLayout() || isMetroLayout())
        return false;
    if (!m_grid || m_editMode)
        return false;
    if (m_navigator.route() != switchu::navigation::Route::Home ||
        focusRoot() != &rootBox())
        return false;

    if (m_openFolderId != 0) {
        const auto* folder = m_folderStore.find(m_openFolderId);
        if (!folder || folder->pageCount >= switchu::folders::kMaxFolderPages)
            return false;
        return m_grid->currentPage() >= m_grid->totalPages() - 1;
    }

    if (m_config.dynamicPages) {
        if (m_grid->totalPages() >= switchu::folders::kMaxFolderPages)
            return false;
        return m_grid->currentPage() >= m_grid->totalPages() - 1;
    }

    return false;
}

void WiiUMenuApp::createFolderPage() {
    if (m_openFolderId == 0 || !m_grid)
        return;
    const auto* folder = m_folderStore.find(m_openFolderId);
    if (!folder)
        return;

    const auto dimensions = folderGridDimensions(m_openFolderId);
    const int perPage = std::max(1, dimensions.first * dimensions.second);
    const int pages = std::max(folder->pageCount, m_grid->totalPages());
    if (pages >= switchu::folders::kMaxFolderPages)
        return;
    if (!m_folderStore.setPageCount(m_openFolderId, pages + 1))
        return;
    if (!saveFoldersOrReport("add_folder_page"))
        return;

    applyDisplayModel(buildOpenFolderModel(m_openFolderId), 0, false);
    syncPageIndicator();
    const int target = pages;
    m_grid->setPage(target - 1);
    m_grid->startPageTransition(target);
    if (m_grid->focusGlobalIndex(target * perPage)) {
        if (auto* current = m_grid->focusManager().current())
            focusManager().setFocus(current);
    }
    m_addPageHold = 0.f;
    m_addPageTouchHold = false;
    kickPageArrow(+1);
    m_audio.playSfx(Sfx::ConfirmPositive);
    m_accessibility.announce(nxui::I18n::instance().tr(
        "folder.page_added", "Page added"), true, true);
    updateCursor();
}

void WiiUMenuApp::createHomePage() {
    if (m_openFolderId != 0 || !m_grid)
        return;
    const int cols = std::clamp(m_config.gridColumns, 3, 8);
    const int rows = std::clamp(m_config.gridRows, 2, 5);
    const int perPage = std::max(1, cols * rows);
    const int pages = m_grid->totalPages();
    if (pages >= switchu::folders::kMaxFolderPages)
        return;

    m_layoutSlots.resize(static_cast<size_t>((pages + 1) * perPage), 0);
    m_layoutDirty = true;
    saveMenuLayout();

    applyDisplayModel(buildRootFolderModel(), 0, false);
    syncPageIndicator();
    const int target = pages;
    m_grid->setPage(target - 1);
    m_grid->startPageTransition(target);
    if (m_grid->focusGlobalIndex(target * perPage)) {
        if (auto* current = m_grid->focusManager().current())
            focusManager().setFocus(current);
    }
    m_addPageHold = 0.f;
    m_addPageTouchHold = false;
    kickPageArrow(+1);
    m_audio.playSfx(Sfx::ConfirmPositive);
    m_accessibility.announce(nxui::I18n::instance().tr(
        "home.page_added", "Page added"), true, true);
    updateCursor();
}

bool WiiUMenuApp::deletePageAvailable() {
    if (isCarouselLayout() || isXmbLayout() || isListLayout() || isMetroLayout())
        return false;
    if (!m_grid || m_editMode)
        return false;
    if (m_navigator.route() != switchu::navigation::Route::Home ||
        focusRoot() != &rootBox())
        return false;

    const int page = m_grid->currentPage();
    const int perPage = std::max(1, m_grid->iconsPerPage());
    const int start = page * perPage;
    const int end = std::min(m_model.count(), start + perPage);

    // Check if the current page has any occupied items
    for (int i = start; i < end; ++i) {
        const auto& entry = m_model.at(i);
        if (entry.titleId != 0 && entry.kind != GridEntryKind::Empty &&
            entry.kind != GridEntryKind::WidgetContinuation)
            return false;
    }

    if (m_openFolderId != 0) {
        const auto* folder = m_folderStore.find(m_openFolderId);
        if (!folder || folder->pageCount <= 1)
            return false;
        return true;
    }

    if (m_config.dynamicPages) {
        if (m_grid->totalPages() <= 1)
            return false;
        return true;
    }

    return false;
}

void WiiUMenuApp::deleteFolderPage() {
    if (m_openFolderId == 0 || !m_grid)
        return;
    auto* folder = m_folderStore.find(m_openFolderId);
    if (!folder || folder->pageCount <= 1)
        return;

    const int currentPage = m_grid->currentPage();
    const auto dimensions = folderGridDimensions(m_openFolderId);
    const int perPage = std::max(1, dimensions.first * dimensions.second);
    const int start = currentPage * perPage;
    if (start < static_cast<int>(folder->titleIds.size())) {
        const int count = std::min(perPage, static_cast<int>(folder->titleIds.size()) - start);
        folder->titleIds.erase(folder->titleIds.begin() + start, folder->titleIds.begin() + start + count);
    }
    const int newPages = std::max(1, folder->pageCount - 1);
    if (!m_folderStore.setPageCount(m_openFolderId, newPages))
        return;
    if (!saveFoldersOrReport("delete_folder_page"))
        return;

    applyDisplayModel(buildOpenFolderModel(m_openFolderId), 0, false);
    syncPageIndicator();

    const int target = std::min(currentPage, newPages - 1);
    m_grid->setPage(target);
    if (m_grid->focusGlobalIndex(target * perPage)) {
        if (auto* current = m_grid->focusManager().current())
            focusManager().setFocus(current);
    }
    m_audio.playSfx(Sfx::ToggleOff);
    m_accessibility.announce(nxui::I18n::instance().tr(
        "folder.page_deleted", "Page deleted"), true, true);
    updateCursor();
}

void WiiUMenuApp::deleteHomePage() {
    if (m_openFolderId != 0 || !m_grid)
        return;
    const int totalPages = m_grid->totalPages();
    if (totalPages <= 1)
        return;

    const int cols = std::clamp(m_config.gridColumns, 3, 8);
    const int rows = std::clamp(m_config.gridRows, 2, 5);
    const int perPage = std::max(1, cols * rows);

    const int currentPage = m_grid->currentPage();
    const int start = currentPage * perPage;
    if (start < static_cast<int>(m_layoutSlots.size())) {
        const int count = std::min(perPage, static_cast<int>(m_layoutSlots.size()) - start);
        m_layoutSlots.erase(m_layoutSlots.begin() + start, m_layoutSlots.begin() + start + count);
        m_layoutDirty = true;
        saveMenuLayout();
    }

    applyDisplayModel(buildRootFolderModel(), 0, false);
    syncPageIndicator();

    const int target = std::min(currentPage, totalPages - 2);
    m_grid->setPage(target);
    if (m_grid->focusGlobalIndex(target * perPage)) {
        if (auto* current = m_grid->focusManager().current())
            focusManager().setFocus(current);
    }
    m_audio.playSfx(Sfx::ToggleOff);
    m_accessibility.announce(nxui::I18n::instance().tr(
        "home.page_deleted", "Page deleted"), true, true);
    updateCursor();
}

bool WiiUMenuApp::flipPage(int dir) {
    if (!m_grid || m_grid->isTransitioning())
        return false;
    if (m_grid->isXmb()) {
        // The shoulder pair is "change page" everywhere else, and on the cross
        // media bar the category row is the page: ZL/ZR step categories. It used
        // to jump five rows inside the current column, which read on hardware as
        // the trigger scrambling the current list instead of paging it.
        m_grid->stepXmb(dir, 0);
        return true;
    }
    if (isListLayout())
        return jumpList(dir);
    if (isCarouselLayout())
        return stepDynamicLine(dir);
    const int page = m_grid->currentPage() + dir;
    if (page < 0 || page >= m_grid->totalPages())
        return false;
    if (m_editMode && m_editTargetIndex >= 0) {
        const int perPage = std::max(1, m_grid->iconsPerPage());
        m_editTargetIndex = page * perPage + (m_editTargetIndex % perPage);
        if (m_editTargetIndex >= m_model.count())
            m_editTargetIndex = std::max(0, m_model.count() - 1);
    }
    m_grid->startPageTransition(page);
    m_audio.playSfx(Sfx::PageChange);
    kickPageArrow(dir);
    return true;
}

void WiiUMenuApp::renderPageArrows(nxui::Renderer& ren) {
    if (m_navigator.route() != switchu::navigation::Route::Home) return;
    if (focusRoot() != &rootBox()) return;
    if (m_appLayoutMode == AppLayoutMode::Xmb || m_appLayoutMode == AppLayoutMode::List || m_appLayoutMode == AppLayoutMode::Metro || m_appLayoutMode == AppLayoutMode::Cards) return;

    constexpr float kGlyphScale = 0.70f;
    auto drawArrow = [&](bool left, const nxui::Texture& texture,
                         const PageArrowAnim& animation,
                         const std::string& glyph, bool plus, bool minus) {
        if (animation.show <= 0.002f || (!plus && !minus && !texture.valid()))
            return;

        const float eased = animation.show * animation.show *
                            (3.f - 2.f * animation.show);
        const float bump = animation.press * animation.press;
        const nxui::Rect base = pageArrowRect(left);
        const float outward = (left ? -1.f : 1.f) *
                              ((1.f - eased) * 16.f + bump * 9.f);
        const float holdVal = plus ? m_addPageHold : (minus ? m_deletePageHold : 0.f);
        const float grow = (plus || minus) ? 0.10f * holdVal : 0.f;
        const float scale = (0.86f + 0.14f * eased) *
                            (1.f + 0.18f * bump + grow);
        const float cx = base.x + base.width * 0.5f + outward;
        const float cy = base.y + base.height * 0.5f;
        const float width = base.width * scale;
        const float height = base.height * scale;

        if (plus || minus) {
            const float ring = std::min(width, height) * 0.40f;
            ren.drawCircle({cx, cy + 2.f}, ring,
                           nxui::Color(0.02f, 0.04f, 0.06f, 0.32f * eased), 28);
            ren.drawCircle({cx, cy}, ring,
                           m_theme.panelBase.withAlpha(0.88f * eased), 28);
            ren.drawCircle({cx, cy}, ring - 1.6f,
                           m_theme.panelHighlight.withAlpha(0.10f * eased), 28);
            const float bar = ring * 0.92f;
            const float thick = std::max(2.f, ring * 0.17f);
            const nxui::Color ink = m_theme.textPrimary.withAlpha(0.92f * eased);
            // Horizontal bar for both plus and minus
            ren.drawRoundedRect({cx - bar * 0.5f, cy - thick * 0.5f, bar, thick},
                                ink, thick * 0.5f);
            // Vertical bar only for plus
            if (plus) {
                ren.drawRoundedRect({cx - thick * 0.5f, cy - bar * 0.5f, thick, bar},
                                    ink, thick * 0.5f);
            }
            if (holdVal > 0.002f) {
                constexpr int kSegments = 44;
                const float radius = ring + 3.5f;
                const int lit = std::max(1,
                    (int)std::ceil(kSegments * holdVal));
                const nxui::Color arc = minus
                    ? nxui::Color(1.0f, 0.35f, 0.35f, 0.95f * eased)
                    : m_theme.cursorNormal.withAlpha(0.95f * eased);
                for (int i = 0; i < lit; ++i) {
                    const float a0 = -1.5707963f +
                        6.2831853f * (float)i / kSegments;
                    const float a1 = -1.5707963f +
                        6.2831853f * (float)(i + 1) / kSegments;
                    ren.drawLine({cx + std::cos(a0) * radius,
                                  cy + std::sin(a0) * radius},
                                 {cx + std::cos(a1) * radius,
                                  cy + std::sin(a1) * radius}, arc, 3.f);
                }
            }
        } else {
            ren.drawTexture(&texture,
                            {cx - width * 0.5f, cy - height * 0.5f,
                             width, height},
                            nxui::Color(1.f, 1.f, 1.f, eased));
        }

        const nxui::Vec2 glyphSize = m_fontIcons.measure(glyph);
        ren.drawText(glyph,
                     {cx - glyphSize.x * kGlyphScale * 0.5f,
                      cy + height * 0.5f + 6.f},
                     &m_fontIcons,
                     m_theme.textPrimary.withAlpha(0.9f * eased),
                     kGlyphScale);
    };

    drawArrow(true, m_arrowTexLeft, m_arrowAnimLeft,
              buttonGlyph(nxui::Button::ZL), false, m_deletePageMode);
    drawArrow(false, m_arrowTexRight, m_arrowAnimRight,
              buttonGlyph(nxui::Button::ZR), m_addPageMode, false);
}

void WiiUMenuApp::onRender(nxui::Renderer& ren) {
    if (m_folderCaptureRequested) {
        if (ren.gpu().offscreenReady()) {
            // Capture one complete HOME frame for the folder transition. Keep
            // the fork's compact blur kernel to avoid wide-tap lattice noise.
            // captureToOffscreen() writes OFF_SCENE, which is half resolution,
            // while applyBlur() works on the full-resolution OFF_SHARP_A/B pair
            // and leaves its result in OFF_SHARP_A. Copying target 0 into 2
            // therefore published the half-res scene capture, never the blurred
            // frame, and FolderBackdrop drew that quarter-sized image stretched
            // across the full 1280x720 -- the doubled, smeared frame seen when a
            // folder opened. Capture sharp, blur it, publish the blurred one.
            ren.captureToOffscreenSharp();
            ren.applyBlur(4.f, 2);
            ren.copyOffscreen(nxui::GpuDevice::OFF_SHARP_A,
                              nxui::GpuDevice::OFF_SETTINGS);
        }
        m_folderCaptureRequested = false;
        m_folderCaptureReady = true;
    }
    if (m_fastReturnStartupTick != 0) {
        const auto elapsedMs = static_cast<unsigned long>(
            armTicksToNs(armGetSystemTick() - m_fastReturnStartupTick) /
            1'000'000ULL);
        DebugLog::log("[first-frame] fast HOME return rendered in %lums", elapsedMs);
        m_fastReturnStartupTick = 0;
        m_fastReturnRequested = false;
    }
    if (leaveSplashActive() && m_leaveSplashTex.valid()) {
        const float alpha = (m_leaveSplashPhase == LeaveSplashPhase::Hold)
            ? 1.f
            : m_leaveSplashFade;
        ren.drawTexture(&m_leaveSplashTex, {0.f, 0.f, 1280.f, 720.f},
                        nxui::Color::white().withAlpha(alpha));
    }
    if (m_returnFadeTimer > 0.f) {
        float alpha = m_returnFadeTimer / kReturnFadeInDur;
        ren.drawRect({0, 0, 1280, 720}, nxui::Color(0, 0, 0, alpha));
    }
    if (m_tutorialStartupFadeTimer > 0.f &&
        (m_tutorialStartupFadeDeadlineTick == 0 ||
         armGetSystemTick() < m_tutorialStartupFadeDeadlineTick)) {
        float t = std::clamp(m_tutorialStartupFadeTimer / kTutorialStartupFadeDur, 0.f, 1.f);
        float alpha = nxui::Easing::outCubic(t);
        ren.drawRect({0, 0, 1280, 720}, nxui::Color(1.f, 1.f, 1.f, alpha));
    } else if (m_tutorialStartupFadeTimer > 0.f) {
        m_tutorialStartupFadeTimer = 0.f;
        m_tutorialStartupFadeDeadlineTick = 0;
    }

    if (m_touchHitIndex >= 0 && !m_touchOnFocused && app().input().isTouching()) {
        GlossyIcon* hitIcon = nullptr;
        if (m_grid && m_grid->isCarousel()) {
            const auto& all = m_grid->allIcons();
            if (m_touchHitIndex < (int)all.size())
                hitIcon = all[m_touchHitIndex].get();
        } else if (m_grid) {
            auto icons = m_grid->pageIcons();
            if (m_touchHitIndex < (int)icons.size())
                hitIcon = icons[m_touchHitIndex];
        }
        if (hitIcon) {
            nxui::Rect r = hitIcon->focusRect();
            float cr = hitIcon->cornerRadius();
            ren.drawRoundedRect(r, nxui::Color(1.f, 1.f, 1.f, 0.18f), cr);
        }
    }

    syncPageIndicator();

    if (m_themeRenderDebugFrames > 0) {
        nxui::Widget* focus = focusManager().current();
        nxui::Widget* focusParent = focus ? focus->parent() : nullptr;
        std::vector<GlossyIcon*> pageIcons = m_grid ? m_grid->pageIcons() : std::vector<GlossyIcon*>();
        GlossyIcon* firstPageIcon = pageIcons.empty() ? nullptr : pageIcons.front();
        const nxui::Texture* firstTexture = firstPageIcon ? firstPageIcon->texture() : nullptr;

        DebugLog::log("[theme-render] preset=%s focus=%s parent=%s rootChildren=%zu contentChildren=%zu overlayChildren=%zu grid(all=%zu page=%zu vis=%d op=%.2f firstTex=%d firstIconVis=%d firstIconOp=%.2f) settings(active=%d vis=%d op=%.2f) themeshop(active=%d vis=%d op=%.2f)",
                      m_activePresetName.c_str(),
                      safeTag(focus),
                      safeTag(focusParent),
                      rootBox().children().size(),
                      m_contentLayer ? m_contentLayer->children().size() : 0,
                      m_overlayLayer ? m_overlayLayer->children().size() : 0,
                      m_grid ? m_grid->allIcons().size() : 0,
                      pageIcons.size(),
                      m_grid && m_grid->isVisible() ? 1 : 0,
                      m_grid ? m_grid->opacity() : 0.f,
                      (firstTexture && firstTexture->valid()) ? 1 : 0,
                      (firstPageIcon && firstPageIcon->isVisible()) ? 1 : 0,
                      firstPageIcon ? firstPageIcon->opacity() : 0.f,
                      (m_settings && m_settings->isActive()) ? 1 : 0,
                      (m_settings && m_settings->isVisible()) ? 1 : 0,
                      m_settings ? m_settings->opacity() : 0.f,
                      (m_themeShop && m_themeShop->isActive()) ? 1 : 0,
                      (m_themeShop && m_themeShop->isVisible()) ? 1 : 0,
                      m_themeShop ? m_themeShop->opacity() : 0.f);
        --m_themeRenderDebugFrames;
    }

    // Final topmost pass for move-mode ghost.
    if (m_editMode && m_editGhostIcon) {
        const nxui::Rect gr = m_editGhostIcon->rect();
        ren.drawRoundedRect({gr.x + 2.f, gr.y + 12.f, gr.width, gr.height},
                            nxui::Color(0.02f, 0.04f, 0.06f, 0.32f),
                            m_editGhostIcon->cornerRadius() + 2.f);
        m_editGhostIcon->render(ren);
    }

    renderPageArrows(ren);
    if (m_appLayoutMode != AppLayoutMode::Cards || m_openFolderId != 0 || focusRoot() != &rootBox()) {
        if (m_config.actionHintStyle == "panel")
            renderActionHintPanel(ren);
        else
            renderActionHintBar(ren);
    }

    // HomeNX D2: fade to black before the frontend switch, from black after.
    float switchBlack = m_switchFadeIn;
    if (m_frontendSwitchFade >= 0.f)
        switchBlack = std::max(switchBlack, std::min(1.f, m_frontendSwitchFade / 0.18f));
    if (switchBlack > 0.f)
        ren.drawRect({0.f, 0.f, 1280.f, 720.f}, {0.f, 0.f, 0.f, switchBlack});

    // Over the hint bar as well: while the lock screen is up none of those
    // buttons do anything, so showing them would be a lie.
    m_lockScreen.render(ren);

#ifdef SWITCHU_DEBUG_UI
    if (m_debugOverlay) {
        m_debugOverlay->render(ren, app().input(), m_showDebugOverlay);
    }
#endif
}
