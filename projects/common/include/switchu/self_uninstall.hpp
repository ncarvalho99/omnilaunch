#pragma once
#include <string>

namespace switchu::self_uninstall {

inline constexpr const char* kDefaultRoot = "sdmc:";

inline std::string joinRoot(const std::string& root, const std::string& rel) {
    if (root.empty()) return rel;
    if (root.back() == '/' || (!rel.empty() && rel.front() == '/'))
        return root + rel;
    return root + "/" + rel;
}

// Relative path declarations
inline constexpr const char* kRelDirectory = "config/OmniLaunch/uninstall";
inline constexpr const char* kRelRequest = "config/OmniLaunch/uninstall/request";
inline constexpr const char* kRelRequestTemporary = "config/OmniLaunch/uninstall/request.tmp";
// Journal placed inside cleanup authority so it survives config purge across retries
inline constexpr const char* kRelJournal = "atmosphere/contents/0100000000001000/uninstall.journal";
inline constexpr const char* kRelResidualReport = "OmniLaunch-uninstall-residual.txt";
inline constexpr char kJournalMagic[] = "OmniLaunch uninstall journal v1\n";

inline constexpr char kRequestContents[] = "OmniLaunch self-uninstall request v1\n";

// Target relative paths for complete self-uninstall:
// 1. Atmosphère overrides
inline constexpr const char* kRelOverrideDirectory = "atmosphere/contents/0100000000001000";
inline constexpr const char* kRelNotifierDirectory = "atmosphere/contents/0100000000001E00";

// 2. Executables & packages
inline constexpr const char* kRelUltrahandPackageDirectory = "switch/.packages/OmniLaunch";
inline constexpr const char* kRelMenuDirectory = "switch/OmniLaunch";
inline constexpr const char* kRelMenuNro = "switch/OmniLaunch.nro";
inline constexpr const char* kRelLoaderDirectory = "switch/OmniLaunch-Loader";
inline constexpr const char* kRelLoaderStandaloneNro = "switch/OmniLaunch-Loader.nro";
inline constexpr const char* kRelManagerDirectory = "switch/OmniLaunch-Manager";
inline constexpr const char* kRelManagerNro = "switch/OmniLaunch-Manager.nro";
inline constexpr const char* kRelManagerBootLog = "manager_boot.txt";

// 3. Configurations & Backups
inline constexpr const char* kRelConfigDirectory = "config/OmniLaunch";
inline constexpr const char* kRelBackupDirectory = "backup/OmniLaunch";

// 4. Legacy SwitchU paths
inline constexpr const char* kRelLegacyMenuDirectory = "switch/SwitchU";
inline constexpr const char* kRelLegacyMenuNro = "switch/SwitchU.nro";
inline constexpr const char* kRelLegacyLoaderDirectory = "switch/SwitchU-Loader";
inline constexpr const char* kRelLegacyLoaderNro = "switch/SwitchU-Loader.nro";
inline constexpr const char* kRelLegacyManagerDirectory = "switch/SwitchU-Manager";
inline constexpr const char* kRelLegacyManagerNro = "switch/SwitchU-Manager.nro";
inline constexpr const char* kRelLegacyUltrahandPackageDirectory = "switch/.packages/SwitchU";
inline constexpr const char* kRelLegacyConfigDirectory = "config/SwitchU";
inline constexpr const char* kRelLegacyBackupDirectory = "backup/SwitchU";

// 5. Homebrew launcher restoration
inline constexpr const char* kRelHbmenu = "hbmenu.nro";
inline constexpr const char* kRelHbmenuBackup = "hbmenu.nro.omnilaunch-original";
inline constexpr const char* kRelHbmenuParked = "hbmenu.nro.omnilaunch-loader";
inline constexpr const char* kRelLoaderNro = "switch/OmniLaunch/bin/loader.nro";
inline constexpr const char* kRelStandaloneLoaderNro = "switch/OmniLaunch-Loader/OmniLaunch-Loader.nro";

// Standard canonical sdmc: absolute paths
inline constexpr const char* kDirectory = "sdmc:/config/OmniLaunch/uninstall";
inline constexpr const char* kRequest = "sdmc:/config/OmniLaunch/uninstall/request";
inline constexpr const char* kRequestTemporary = "sdmc:/config/OmniLaunch/uninstall/request.tmp";
inline constexpr const char* kJournal = "sdmc:/atmosphere/contents/0100000000001000/uninstall.journal";
inline constexpr const char* kResidualReport = "sdmc:/OmniLaunch-uninstall-residual.txt";

inline constexpr const char* kOverrideDirectory = "sdmc:/atmosphere/contents/0100000000001000";
inline constexpr const char* kNotifierDirectory = "sdmc:/atmosphere/contents/0100000000001E00";
inline constexpr const char* kUltrahandPackageDirectory = "sdmc:/switch/.packages/OmniLaunch";
inline constexpr const char* kLegacyUltrahandPackageDirectory = "sdmc:/switch/.packages/SwitchU";
inline constexpr const char* kMenuDirectory = "sdmc:/switch/OmniLaunch";
inline constexpr const char* kLegacyMenuDirectory = "sdmc:/switch/SwitchU";
inline constexpr const char* kMenuNro = "sdmc:/switch/OmniLaunch.nro";
inline constexpr const char* kLegacyMenuNro = "sdmc:/switch/SwitchU.nro";
inline constexpr const char* kLoaderDirectory = "sdmc:/switch/OmniLaunch-Loader";
inline constexpr const char* kLegacyLoaderDirectory = "sdmc:/switch/SwitchU-Loader";
inline constexpr const char* kLoaderStandaloneNro = "sdmc:/switch/OmniLaunch-Loader.nro";
inline constexpr const char* kLegacyLoaderNro = "sdmc:/switch/SwitchU-Loader.nro";
inline constexpr const char* kManagerDirectory = "sdmc:/switch/OmniLaunch-Manager";
inline constexpr const char* kLegacyManagerDirectory = "sdmc:/switch/SwitchU-Manager";
inline constexpr const char* kManagerNro = "sdmc:/switch/OmniLaunch-Manager.nro";
inline constexpr const char* kLegacyManagerNro = "sdmc:/switch/SwitchU-Manager.nro";
inline constexpr const char* kManagerBootLog = "sdmc:/manager_boot.txt";
inline constexpr const char* kConfigDirectory = "sdmc:/config/OmniLaunch";
inline constexpr const char* kLegacyConfigDirectory = "sdmc:/config/SwitchU";
inline constexpr const char* kBackupDirectory = "sdmc:/backup/OmniLaunch";
inline constexpr const char* kLegacyBackupDirectory = "sdmc:/backup/SwitchU";

inline constexpr const char* kHbmenu = "sdmc:/hbmenu.nro";
inline constexpr const char* kHbmenuBackup = "sdmc:/hbmenu.nro.omnilaunch-original";
inline constexpr const char* kHbmenuParked = "sdmc:/hbmenu.nro.omnilaunch-loader";
inline constexpr const char* kLoaderNro = "sdmc:/switch/OmniLaunch/bin/loader.nro";
inline constexpr const char* kStandaloneLoaderNro = "sdmc:/switch/OmniLaunch-Loader/OmniLaunch-Loader.nro";

} // namespace switchu::self_uninstall
