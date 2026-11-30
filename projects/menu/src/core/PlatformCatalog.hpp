#pragma once

#include <string>
#include <vector>
#include <array>
#include <algorithm>

namespace nxui {
class I18n;
}

namespace platform {

struct PlatformInfo {
    const char* slug;
    const char* label;
    const char* icon;
    const char* i18nKey;
    const char* providerName;
};

inline const std::array<PlatformInfo, 14>& portPlatforms() {
    static const std::array<PlatformInfo, 14> s_platforms{{
        // Row 1: PC, PlayStation, PlayStation 2, PlayStation 3, PSP
        {"pc",                 "PC",                "pc.png",              "platform_picker.name.pc",                 "PC"},
        {"playstation",        "PlayStation",       "psx.png",             "platform_picker.name.playstation",        "PlayStation"},
        {"playstation-2",      "PlayStation 2",     "ps2.png",             "platform_picker.name.playstation-2",      "PlayStation 2"},
        {"playstation-3",      "PlayStation 3",     "ps3.png",             "platform_picker.name.playstation-3",      "PlayStation 3"},
        {"psp",                "PSP",               "psp.png",             "platform_picker.name.psp",                "PlayStation Portable"},
        // Row 2: PS Vita, Xbox, Xbox 360, Dreamcast, Nintendo 64
        {"playstation-vita",   "PS Vita",           "psvita.png",          "platform_picker.name.playstation-vita",   "PlayStation Vita"},
        {"xbox",               "Xbox",              "xbox.png",            "platform_picker.name.xbox",               "Xbox"},
        {"xbox-360",           "Xbox 360",          "xbox_360.png",        "platform_picker.name.xbox-360",           "Xbox 360"},
        {"dreamcast",          "Dreamcast",         "dreamcast.png",       "platform_picker.name.dreamcast",          "Dreamcast"},
        {"nintendo-64",        "Nintendo 64",       "nintendo_64.png",     "platform_picker.name.nintendo-64",        "Nintendo 64"},
        // Row 3: GameCube, Wii, Nintendo DS, Game Boy Advance
        {"gamecube",           "GameCube",          "gamecube.png",        "platform_picker.name.gamecube",           "Nintendo GameCube"},
        {"wii",                "Wii",               "wii.png",             "platform_picker.name.wii",                "Wii"},
        {"nintendo-ds",        "Nintendo DS",       "nintendo_ds.png",     "platform_picker.name.nintendo-ds",        "Nintendo DS"},
        {"game-boy-advance",   "Game Boy Advance",  "gameboy_advance.png", "platform_picker.name.game-boy-advance",   "Game Boy Advance"},
    }};
    return s_platforms;
}

inline const PlatformInfo* findBySlug(const std::string& slug) {
    if (slug == "nintendo-switch") {
        static const PlatformInfo s_switch{
            "nintendo-switch", "Nintendo Switch", "switch.png", "platform_picker.name.nintendo-switch", "Nintendo Switch"
        };
        return &s_switch;
    }
    const auto& list = portPlatforms();
    for (const auto& p : list) {
        if (slug == p.slug) return &p;
    }
    return nullptr;
}

inline std::string label(const std::string& slug) {
    const auto* p = findBySlug(slug);
    if (p) return p->label;
    if (slug == "xbox") return "Xbox";
    if (slug == "xbox-360") return "Xbox 360";
    if (slug == "nintendo-switch") return "Nintendo Switch";
    return slug;
}

} // namespace platform
