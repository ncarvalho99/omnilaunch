
#include "core/WiiUMenuApp.hpp"
#include "core/IconPack.hpp"
#include "sidebar/SidebarManager.hpp"
#include "core/DecodedAssetCache.hpp"
#include "widgets/WaraWaraBackground.hpp"
#include <string>
#include <vector>
#include "core/DebugLog.hpp"
#include "core/Config.hpp"
#include "core/NsService.hpp"
#include "tutorial/TutorialActivity.hpp"
#include "home/HomeCore.hpp"
#include "home/HomeFrontend.hpp"
#include "services/NtpClient.hpp"
#include "usb/Mtp.hpp"
#include <nxui/Application.hpp>
#include <nxui/core/Font.hpp>
#include <fmt/format.h>
#include <switchu/file_log.hpp>
#include <switchu/time_budget.hpp>
#include <switchu/legacy_migration.hpp>
#ifdef SWITCHU_MENU
#include <nxui/core/GpuDevice.hpp>
#include "settings/SystemPrefs.hpp"
#include <nxui/core/Renderer.hpp>
#include <switchu/smi_protocol.hpp>
#endif
#include <switch.h>
#include <SDL2/SDL.h>
#include <SDL2/SDL_ttf.h>
#include <cstdio>
#include <cstdlib>
#include <ctime>
#ifdef SWITCHU_MENU
#include <cstring>
#endif
#include <iterator>
#include <memory>
#include "core/FrameProbe.hpp"
#include "core/ThemeStartupDeferral.hpp"

namespace {
constexpr size_t kMenuAppletHeapSize = 224u * 1024u * 1024u;
}

extern "C" {
#ifdef SWITCHU_HOMEBREW
    u32 __nx_applet_type = AppletType_Application;

    size_t __nx_heap_size = 0xD000000;
#else
    u32 __nx_applet_type = AppletType_LibraryApplet;
    u32 __nx_fs_num_sessions = 1;

    // Ignorado enquanto __libnx_initheap existir logo abaixo; fica como o
    // ultimo degrau da escada de recuo, que e o valor que sempre funcionou.
    size_t __nx_heap_size = kMenuAppletHeapSize;

    TimeServiceType __nx_time_service_type = TimeServiceType_Menu;

    void __libnx_init_time(void);

    void __nx_win_init(void);
    void __nx_win_exit(void);

    // Weak in libnx (0): __nx_win_init opens this layer instead of creating one.
    extern u64 __nx_vi_layer_id;
#endif
}

#ifndef SWITCHU_HOMEBREW
// Quanto do que o console concede o menu de fato pede.
//
// Eram 224 MB fixos, e tudo sai dali: memoria de imagem, framebuffers, fontes,
// icones, espeak, o heap do C++. O kernel concede 458 MB a este processo -- o
// [mem] do arranque mede isso -- entao havia mais de 200 MB nunca pedidos, e o
// muro de ~108 MB de imagem que derrubou o menu era este teto, nao o hardware.
//
// Em degraus, e nao um valor unico, porque o menu e um applet: a memoria vem de
// um bolso compartilhado, e ele sobe com um jogo suspenso na memoria. Pedir
// demais numa hora ruim faz svcSetHeapSize falhar, e uma falha aqui e o menu
// nao abrir. Descendo degrau a degrau, o pior caso e exatamente o que se tinha
// antes.
namespace {
// O processo tem 457.9 MB no total concedido pelo sistema.
// Toda memoria solicitada aqui via svcSetHeapSize e reservada para o heap de malloc,
// reduzindo diretamente a memoria fisica livre para o nvMap (Deko3D, staging buffers,
// texturas de imagem e framebuffers). Com 384 MB de heap, sobravam apenas 14 MB para
// a GPU, provocando esgotamento de memoria e GPU MMU fault (0x367 / DkResult_Fail).
// Com 288 MB de heap, o malloc dispoe de 288 MB (a UI consome < 40 MB) e restam
// ~162 MB livres para a GPU e VRAM allocations.
constexpr size_t kHeapLadder[] = {
    288u * 1024u * 1024u,
    256u * 1024u * 1024u,
    kMenuAppletHeapSize,
};

}  // namespace

// Preenchido no arranque, lido depois: nao da para registrar daqui, porque isto
// roda antes de existir heap, log ou cartao montado.
extern "C" size_t g_switchuHeapSize = 0;

extern "C" void __libnx_initheap(void) {
    extern char* fake_heap_start;
    extern char* fake_heap_end;

    // Leave 64 MiB of the applet pool free (HomeNX 0daa3cd, from
    // cristowo/SwitchU via PR #61): a service running in the background
    // (an audio sysmodule, a suspended title's helper) takes its memory from
    // the same pool. Taking the top rung regardless left it a few KiB, and the
    // menu then failed its first textures: black screen, missing covers. The
    // last rung is still tried, as before.
    constexpr size_t kPoolHeadroom = 64u * 1024u * 1024u;
    size_t ceiling = 0;
    {
        u64 total = 0, used = 0;
        if (R_SUCCEEDED(svcGetInfo(&total, InfoType_TotalMemorySize, CUR_PROCESS_HANDLE, 0)) &&
            R_SUCCEEDED(svcGetInfo(&used, InfoType_UsedMemorySize, CUR_PROCESS_HANDLE, 0)) &&
            total > used + kPoolHeadroom)
            ceiling = static_cast<size_t>(total - used - kPoolHeadroom);
    }

    void*  addr = nullptr;
    size_t size = 0;
    const size_t lastRung = kHeapLadder[std::size(kHeapLadder) - 1];
    for (size_t want : kHeapLadder) {
        if (ceiling != 0 && want > ceiling && want != lastRung)
            continue;
        if (R_SUCCEEDED(svcSetHeapSize(&addr, want))) {
            size = want;
            break;
        }
    }

    g_switchuHeapSize = size;
    fake_heap_start = static_cast<char*>(addr);
    fake_heap_end   = static_cast<char*>(addr) + size;
}
#endif

#ifdef SWITCHU_HOMEBREW
extern "C" void userAppInit(void) {
    timeInitialize();
    setInitialize();
    setsysInitialize();
    accountInitialize(AccountServiceType_Application);
    psmInitialize();
    lblInitialize();
    romfsInit();
}

extern "C" void userAppExit(void) {
    lblExit();
    psmExit();
    accountExit();
    setsysExit();
    setExit();
    timeExit();
    romfsExit();
}
#else
// HOME return time: the daemon measures holder start -> main() (~0.8-1.0 s).
// These split it into the process load before __appInit and __appInit itself.
static uint64_t g_appInitStartTick = 0;
static uint64_t g_appInitEndTick = 0;

extern "C" void __appInit(void) {
    g_appInitStartTick = armGetSystemTick();
    Result rc;

    svcOutputDebugString("[SwitchU-menu] __appInit start", 30);

    rc = smInitialize();
    if (R_FAILED(rc)) diagAbortWithResult(MAKERESULT(Module_Libnx, 500));

    rc = fsInitialize();
    if (R_FAILED(rc)) diagAbortWithResult(MAKERESULT(Module_Libnx, 501));

    rc = appletInitialize();
    if (R_FAILED(rc)) {
        svcOutputDebugString("[SwitchU-menu] appletInitialize FAIL", 37);
        diagAbortWithResult(MAKERESULT(Module_Libnx, 502));
    }
    svcOutputDebugString("[SwitchU-menu] appletInitialize OK", 34);

    rc = hidInitialize();
    if (R_FAILED(rc)) svcOutputDebugString("[SwitchU-menu] hidInitialize FAIL", 33);

    // Not timeInitialize(): it takes 6 of the time service's few sessions,
    // which a menu started after several sysmodules often cannot get. Only the
    // user clock and the time zone are opened; ClockService retries until they
    // are (switchu/time_budget.hpp).
    switchu::timebudget::poll();
    setsysInitialize();
    setInitialize();
    lblInitialize();
    splInitialize();
    accountInitialize(AccountServiceType_System);

    {
        SetSysFirmwareVersion fw = {};
        if (R_SUCCEEDED(setsysGetFirmwareVersion(&fw)))
            hosversionSet(MAKEHOSVERSION(fw.major, fw.minor, fw.micro) | BIT(31));
    }

    rc = fsdevMountSdmc();
    if (R_FAILED(rc)) {
        svcOutputDebugString("[SwitchU-menu] fsdevMountSdmc FAIL, retry", 42);
        svcSleepThread(100'000'000ULL);
        rc = fsdevMountSdmc();
    }

    // Seamless migration from legacy SwitchU to OmniLaunch directories (once only)
    {
        static constexpr const char* kMigratedMarker = "sdmc:/config/OmniLaunch/.migrated";
        std::error_code markerEc;
        if (!std::filesystem::exists(kMigratedMarker, markerEc)) {
            // Nothing that failed to move is deleted (switchu/legacy_migration.hpp):
            // a conflict keeps both files, a failure is retried next start.
            const auto cfg = switchu::legacy::migrateDirectory("sdmc:/config/SwitchU", "sdmc:/config/OmniLaunch");
            const auto app = switchu::legacy::migrateDirectory("sdmc:/switch/SwitchU", "sdmc:/switch/OmniLaunch");
            switchu::legacy::removeLegacyManager("sdmc:/switch/SwitchU-Manager", "SwitchU-Manager.nro",
                                                 "sdmc:/switch/OmniLaunch-Manager/OmniLaunch-Manager.nro");
            // Done once every file moved, or was kept on purpose as a conflict.
            // A failed move (locked file, full card) retries next start.
            if (cfg.failures == 0 && app.failures == 0) {
                std::error_code dirEc;
                std::filesystem::create_directories("sdmc:/config/OmniLaunch", dirEc);
                FILE* fp = std::fopen(kMigratedMarker, "wb");
                if (fp) std::fclose(fp);
            }
        }
    }

    // Appended to across menu restarts, not rotated on each one: the menu
    // starts again every time a game is closed, and rotating there threw away
    // the morning to keep the afternoon. The explicit "rotate logs" action
    // still rotates, which is what it is for.
    switchu::FileLog::open("menu", switchu::FileLog::MENU_ROTATE_BYTES);
    DebugLog::openFileLog();
#ifndef OMNILAUNCH_BUILD_PROFILE
#define OMNILAUNCH_BUILD_PROFILE "unknown"
#endif
    DebugLog::log("[menu] __appInit complete (profile: %s, sd mount: 0x%X)", OMNILAUNCH_BUILD_PROFILE, rc);

    // A library applet's managed layer is left at 1280x720 by libnx, so docked
    // the UI sat unscaled in the middle of the 1080p output. Open the layer
    // ourselves (its id is needed) and size it to the full output: the
    // 1280x720 framebuffer is then scaled to it (FitToLayer).
    u64 managedLayerId = 0;
#ifndef SWITCHU_HOMEBREW
    if (R_SUCCEEDED(appletCreateManagedDisplayLayer(&managedLayerId)))
        __nx_vi_layer_id = managedLayerId;
#endif

    __nx_win_init();
    DebugLog::log("[menu] __nx_win_init done");

#ifndef SWITCHU_HOMEBREW
    if (managedLayerId) {
        ViLayer layer{};
        layer.initialized = true;
        layer.layer_id = managedLayerId;
        const Result layerRc = viSetLayerSize(&layer, 1920, 1080);
        DebugLog::log("[menu] layer %llu size 1920x1080 rc=0x%X", (unsigned long long)managedLayerId, layerRc);
    }
#endif

    svcOutputDebugString("[SwitchU-menu] __appInit done", 29);
    g_appInitEndTick = armGetSystemTick();
}

extern "C" void __appExit(void) {
    switchu::menu::shutdownNsService();
    switchu::FileLog::stopBackgroundFlush(); // join before the sink closes
    DebugLog::closeFileLog();
    switchu::FileLog::close();

    __nx_win_exit();

    accountExit();
    splExit();
    lblExit();

    hidExit();
    appletExit();

    setExit();
    setsysExit();
    timeExit();

    fsdevUnmountAll();
    fsExit();
    smExit();
}

static switchu::smi::MenuStartMode readStartMode() {
    LibAppletArgs args{};
    AppletStorage stor{};
    if (R_SUCCEEDED(appletPopInData(&stor))) {
        s64 sz = 0;
        appletStorageGetSize(&stor, &sz);
        if (sz >= (s64)sizeof(LibAppletArgs)) {
            appletStorageRead(&stor, 0, &args, sizeof(args));
        }
        appletStorageClose(&stor);
    }
    return static_cast<switchu::smi::MenuStartMode>(args.LaVersion);
}

static switchu::smi::SystemStatus readSystemStatus() {
    switchu::smi::SystemStatus status{};
    AppletStorage stor{};
    if (R_SUCCEEDED(appletPopInData(&stor))) {
        s64 sz = 0;
        appletStorageGetSize(&stor, &sz);
        if (sz >= (s64)sizeof(switchu::smi::SystemStatus)) {
            appletStorageRead(&stor, 0, &status, sizeof(status));
        }
        appletStorageClose(&stor);
    }
    return status;
}
#endif

int main(int argc, char* argv[]) {
    (void)argc; (void)argv;

#ifdef SWITCHU_MENU
    const uint64_t menuMainTick = armGetSystemTick();
    const uint32_t menuMainCore = svcGetCurrentProcessorNumber();
#endif

    std::srand(static_cast<unsigned>(std::time(nullptr)));

#ifdef SWITCHU_HOMEBREW
    DebugLog::openFileLog();
    DebugLog::log("[hb] main() entry");
    DebugLog::log("[main] applet config...");
#else
    DebugLog::log("[menu] main() entry");
    // holder_to_main (daemon) minus these two is the process load itself.
    DebugLog::log("[trace-menu-start] appinit_us=%llu appinit_to_main_us=%llu",
                  static_cast<unsigned long long>(armTicksToNs(g_appInitEndTick - g_appInitStartTick) / 1000ULL),
                  static_cast<unsigned long long>(armTicksToNs(menuMainTick - g_appInitEndTick) / 1000ULL));

    auto startMode = readStartMode();
    auto sysStatus = readSystemStatus();

    DebugLog::log("[menu] start mode=%d  suspended=0x%016lX running=%d",
                  (int)startMode, sysStatus.suspended_app_id, sysStatus.app_running);
    // Read the NSO header from the installed path for correlation with an
    // Atmosphere Module Id. This is an on-disk observation, not proof that the
    // file was unchanged after the running process was loaded.
    unsigned char header[0x60] = {};
    FILE* binary = std::fopen("sdmc:/switch/OmniLaunch/bin/menu/main", "rb");
    if (!binary)
        binary = std::fopen("sdmc:/switch/SwitchU/bin/menu/main", "rb");
    if (binary) {
        const size_t readBytes = std::fread(header, 1, sizeof(header), binary);
        std::fclose(binary);
        if (readBytes == sizeof(header) && std::memcmp(header, "NSO0", 4) == 0) {
            char id[65] = {};
            for (size_t i = 0; i < 32; ++i)
                std::snprintf(id + i * 2, 3, "%02X", static_cast<unsigned>(header[0x40 + i]));
            DebugLog::log("[diag-build] installed_menu_nso_id=%s (on-disk, not runtime-verified)", id);
        } else {
            DebugLog::log("[diag-build] installed_menu_nso_id=unavailable reason=bad_header bytes=%zu", readBytes);
        }
    } else {
        DebugLog::log("[diag-build] installed_menu_nso_id=unavailable reason=open_failed errno=%d", errno);
    }
    DebugLog::log("[diag-start] hos=0x%08X operation_mode=%u start_mode=%u transition=%u boot_flags=0x%X origin_tick=%llu main_tick=%llu tick_freq=%llu",
                  hosversionGet(), static_cast<unsigned>(appletGetOperationMode()),
                  static_cast<unsigned>(startMode), static_cast<unsigned>(sysStatus.transition_reason),
                  static_cast<unsigned>(sysStatus.boot_flags),
                  static_cast<unsigned long long>(sysStatus.transition_origin_tick),
                  static_cast<unsigned long long>(menuMainTick),
                  static_cast<unsigned long long>(armGetSystemTickFreq()));

    {
        std::string sdPath = fmt::format("{}/shaders/", SD_ASSETS);
        nxui::Renderer::setShaderBasePath(sdPath);
        DebugLog::log("[menu] shader path: %s", sdPath.c_str());
    }
#endif

    DebugLog::log("[main] SDL_Init");
    if (SDL_Init(SDL_INIT_AUDIO) < 0)
        DebugLog::log("[main] SDL_Init FAILED: %s", SDL_GetError());

    DebugLog::log("[main] TTF_Init");
    if (TTF_Init() < 0)
        DebugLog::log("[main] TTF_Init FAILED: %s", TTF_GetError());

    // Letters the theme font has no glyph for (song and video titles, Discord
    // names, homebrew titles) fall back to the console's own fonts: Japanese,
    // Chinese, Korean and the Nintendo symbols, mapped in shared memory by
    // pl:u (nothing is copied), then the bundled monochrome emoji font.
    {
        int faces = 0;
        if (R_SUCCEEDED(plInitialize(PlServiceType_User))) {
            static const PlSharedFontType kTypes[] = {
                PlSharedFontType_Standard, PlSharedFontType_ChineseSimplified,
                PlSharedFontType_ExtChineseSimplified, PlSharedFontType_ChineseTraditional,
                PlSharedFontType_KO, PlSharedFontType_NintendoExt,
            };
            for (PlSharedFontType type : kTypes) {
                PlFontData data{};
                if (R_SUCCEEDED(plGetSharedFontByType(&data, type)) && data.address && data.size) {
                    nxui::Font::addFallbackFace(data.address, data.size, "shared");
                    ++faces;
                }
            }
            // pl:u stays open: the faces read that shared memory for the
            // whole process.
        } else {
            DebugLog::log("[main] pl:u unavailable; no system font fallback");
        }
        if (nxui::Font::addFallbackFile(std::string(SD_ASSETS) + "/fonts/NotoEmoji.ttf"))
            ++faces;
        DebugLog::log("[main] font fallback faces: %d", faces);
    }

    DebugLog::log("[main] creating app...");
    {
        // Declared before the Application so it is destroyed after it.
        home::HomeCore homeCore;
        nxui::Application app;
        homeCore.setRequestExit([&app] { app.requestExit(); });
        homeCore.config().load();
#ifdef SWITCHU_MENU
        // The launcher's suspended-homebrew identity feeds the startup still
        // prefetch decision below; initialise it before any frontend work.
        homeCore.setStartMode(startMode);
        homeCore.setStartupStatus(sysStatus);
        homeCore.setMenuMainTrace(menuMainTick, menuMainCore);
#endif
        // Frontends apply the safe-mode configuration during onCreate. Use
        // the incoming flag here without mutating their shared configuration.
        bool recoveryRequested = false;
#ifdef SWITCHU_MENU
        recoveryRequested = (sysStatus.boot_flags & switchu::smi::kStatusFlagSafeMode) != 0;
#endif
        // The language query and the language files' parse run in the
        // background while the GPU and the frontend start; the frontend's
        // I18n::initialize() then mostly finds them done.
        nxui::I18n::instance().prefetch(std::string(SD_ASSETS) + "/i18n",
                                        homeCore.config().uiLanguageOverride);
        // Classic's wallpaper still (the poster of a video theme): its 1080p
        // decode ran on the render thread inside onCreate on every HOME return.
        if (!recoveryRequested && homeCore.config().tutorialCompleted
            && homeCore.config().homeStyle == home::HomeStyle::Classic) {
            // Same rule WiiUMenuApp uses for m_fastReturnRequested: a return with a
            // suspended title is the only context the bounded decode is meant for.
            bool fastReturn = false;
            bool suspendedHomebrewApplication = false;
#ifdef SWITCHU_MENU
            const bool coldBoot =
                sysStatus.transition_reason == switchu::smi::MenuTransitionReason::StartupBoot ||
                sysStatus.transition_reason == switchu::smi::MenuTransitionReason::Unknown ||
                startMode == switchu::smi::MenuStartMode::StartupBoot;
            fastReturn = !coldBoot || sysStatus.suspended_app_id != 0;
            suspendedHomebrewApplication =
                homeCore.launcher().suspendedTitleId() != 0 &&
                !homeCore.launcher().runningHomebrew().empty();
#endif
            // The same production deferral predicate: an optional still that
            // will be released only after first-frame confirmation must not be
            // prefetched (read and decoded) before that boundary either.
            const bool deferPrefetch = switchu::startup::ThemeStartupGate::shouldDefer(
                fastReturn, suspendedHomebrewApplication, recoveryRequested);
            if (!deferPrefetch) {
                WaraWaraBackground::prefetchStill(
                    WaraWaraBackground::stillHint(),
                    fastReturn ? switchu::wallpaper::StillContext::PressuredStart
                               : switchu::wallpaper::StillContext::Ordinary);
            } else {
                DebugLog::log("[background] still prefetch deferred until first-frame confirmation (suspended homebrew return)");
            }
        }
        iconpack::setActive(recoveryRequested ? std::string() : homeCore.config().iconPack);
        // Classic's sidebar icons, decoded while either frontend starts, so
        // the first switch to Classic does not wait on the card for them.
        if (!recoveryRequested) {
            SidebarManager::prewarmIcons(homeCore.threadPool(), SD_ASSETS);
            // The rest of Classic's small icons (WiiUMenuApp::loadStaticTextures
            // and ensureXmbTextures), resolved exactly as they will be.
            const std::string iconDir = std::string(SD_ASSETS) + "/icons/";
            std::vector<std::string> paths;
            for (const char* file : {"gamecard.png", "page_arrow_left.png", "page_arrow_right.png",
                                     "widget_battery_switch.png", "widget_battery_joycon_left.png",
                                     "widget_battery_joycon_right.png", "widget_battery_controller.png",
                                     "album.png", "settings.png", "controller.png", "power.png",
                                     "themes.png", "mii_editor.png", "media_center.png", "network.png",
                                     "browser.png", "homebrew.png"})
                paths.push_back(iconpack::resolve(file, iconDir + file));
            decoded_assets::prewarm(homeCore.threadPool(), paths);
        }
        app.setBeforeGpuShutdown([&homeCore] {
            homeCore.runShutdownPhase(home::ShutdownPhase::GpuResources);
        });
#ifdef SWITCHU_HOMEBREW
        // C7: every frontend comes from home::makeFrontend, reading the style
        // from config at the moment it is built (the tutorial hands off later).
        auto makeMenuActivity = [&homeCore](bool fromTutorial = false) -> std::unique_ptr<nxui::Activity> {
            return home::makeFrontend(homeCore, homeCore.config().homeStyle, fromTutorial);
        };
        if (homeCore.config().tutorialCompleted)
            app.setActivity(makeMenuActivity(false));
        else {
            auto tutorial = std::make_unique<TutorialActivity>(homeCore, makeMenuActivity);
            app.setActivity(std::move(tutorial));
        }
        // D2: a live switch whose frontend fails to start falls back to Classic.
        home::installFrontendRecovery(app, homeCore);
        DebugLog::log("[hb] app.initialize...");
        app.setLogSink([](const char* msg) { DebugLog::log("%s", msg); });
        nxui::GpuDevice::setDebugSink([](const char* msg) {
            DebugLog::log("%s", msg);
        });
        nxui::GpuDevice::setFlushSink([]() {
            switchu::FileLog::flush();
        });
        if (app.initialize()) {
            DebugLog::log("[hb] app.run...");
            app.run();
        } else {
            DebugLog::log("[hb] app.initialize FAILED");
        }
        DebugLog::log("[hb] app.shutdown...");
        app.shutdown();
        homeCore.runShutdownPhase(home::ShutdownPhase::Services);
        homeCore.runShutdownPhase(home::ShutdownPhase::Audio);
        homeCore.runShutdownPhase(home::ShutdownPhase::ProcessExit);
#else
        // C7: every frontend comes from home::makeFrontend, reading the style
        // from config at the moment it is built (the tutorial hands off later).
        auto makeMenuActivity = [&homeCore](bool fromTutorial = false) -> std::unique_ptr<nxui::Activity> {
            return home::makeFrontend(homeCore, homeCore.config().homeStyle, fromTutorial);
        };
        if (homeCore.config().tutorialCompleted)
            app.setActivity(makeMenuActivity(false));
        else {
            auto tutorial = std::make_unique<TutorialActivity>(homeCore, makeMenuActivity);
            app.setActivity(std::move(tutorial));
        }
        // D2: a live switch whose frontend fails to start falls back to Classic.
        home::installFrontendRecovery(app, homeCore);
        DebugLog::log("[menu] app.initialize...");
        {
            u64 total = 0;
            u64 used = 0;
            const Result totalRc = svcGetInfo(
                &total, InfoType_TotalMemorySize, CUR_PROCESS_HANDLE, 0);
            const Result usedRc = svcGetInfo(
                &used, InfoType_UsedMemorySize, CUR_PROCESS_HANDLE, 0);
            DebugLog::log(
                "[mem-startup] heap_mib=%.1f process_mib=%.1f used_mib=%.1f "
                "free_mib=%.1f total_rc=0x%X used_rc=0x%X",
                g_switchuHeapSize / 1048576.0, total / 1048576.0,
                used / 1048576.0,
                total >= used ? (total - used) / 1048576.0 : 0.0,
                totalRc, usedRc);
        }
        app.setLogSink([](const char* msg) { DebugLog::log("%s", msg); });
        // Every render-thread iteration of 50 ms or more says where its time
        // went: the loop phases, the time the thread actually ran (cpu), and
        // the Classic onUpdate steps that took 5 ms or more. A frame whose
        // cpu is far below its total was waiting, not working.
        app.setSlowFrameHook([](const nxui::Application::FrameTrace& t) {
            const auto ms = [](std::uint64_t from, std::uint64_t to) {
                return from != 0 && to >= from ? armTicksToNs(to - from) / 1'000'000.0 : 0.0;
            };
            char steps[256];
            switchu::menu::frame_probe::formatSlowSteps(steps, sizeof(steps), 5.0, t.start);
            DebugLog::log("[slow-frame] total=%.1f cpu=%.1f applet=%.1f input=%.1f update=%.1f "
                          "widgets=%.1f acquire=%.1f render=%.1f present=%.1f after=%.1f steps: %s",
                          ms(t.start, t.end), armTicksToNs(t.cpuTicks) / 1'000'000.0,
                          ms(t.start, t.appletEnd), ms(t.appletEnd, t.inputEnd),
                          ms(t.inputEnd, t.updateEnd), ms(t.updateEnd, t.widgetsEnd),
                          ms(t.widgetsEnd, t.beginFrameEnd), ms(t.beginFrameEnd, t.renderEnd),
                          ms(t.renderEnd, t.endFrameEnd), ms(t.endFrameEnd, t.end), steps);
        }, 0.05f);
        nxui::GpuDevice::setDebugSink([](const char* msg) {
            DebugLog::log("%s", msg);
        });
        nxui::GpuDevice::setFlushSink([]() {
            switchu::FileLog::flush();
        });
        // J2: native 1080p on a TV when the owner turned it on. The layer is
        // already 1920x1080 (__appInit); handheld keeps the 720p frame.
        if (settings::system_prefs::dockedNativeRender() &&
            appletGetOperationMode() == AppletOperationMode_Console)
            nxui::GpuDevice::setRenderScale(1.5f);
        DebugLog::log("[menu] render %dx%d (scale %.2f, image budget %.1f MB)",
                      nxui::GpuDevice::physicalWidth(), nxui::GpuDevice::physicalHeight(),
                      nxui::GpuDevice::renderScale(), nxui::GpuDevice::imageBudget() / 1048576.0);
        if (app.initialize()) {
            if (homeCore.config().mtpEnabled) {
                DebugLog::log("[menu] starting USB MTP server...");
                switchu::usb::mtpStart();
            } else {
                DebugLog::log("[menu] USB MTP server off by setting");
            }
            DebugLog::log("[menu] app.run...");
            app.run();
        } else {
            DebugLog::log("[menu] app.initialize FAILED");
        }
        DebugLog::log("[menu] stopping USB MTP server...");
        switchu::usb::mtpStop();
        DebugLog::log("[menu] app.shutdown...%s",
                      app.gpuFaulted() ? " (after a GPU queue fault)" : "");
        app.shutdown();
        if (app.gpuFaulted())
            homeCore.disarmClosing();
        switchu::services::NtpClient::cleanup();
        homeCore.runShutdownPhase(home::ShutdownPhase::Services);
        homeCore.runShutdownPhase(home::ShutdownPhase::Audio);
        homeCore.runShutdownPhase(home::ShutdownPhase::ProcessExit);
#endif
    }

#ifdef SWITCHU_HOMEBREW
    DebugLog::log("[hb] exit");
    switchu::FileLog::stopBackgroundFlush();
    DebugLog::closeFileLog();
    switchu::FileLog::close();
#endif
#ifdef SWITCHU_MENU
    DebugLog::log("[menu] exit");
    switchu::FileLog::stopBackgroundFlush();
    DebugLog::closeFileLog();
    switchu::FileLog::close();
#endif
    TTF_Quit();
    SDL_Quit();
    return 0;
}
