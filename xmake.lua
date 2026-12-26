set_project("OmniLaunch")

add_repositories("switchu-repo local-repo")
add_repositories("switch-repo https://github.com/PoloNX/switch-repo.git")

includes("toolchain/*.lua")
add_rules("mode.debug", "mode.release")

-- Ensure the linker map directory exists for targets requesting map output
rule("ensure_maps_dir")
    before_link(function (target)
        local map_dir = vformat("$(buildir)/maps")
        if not os.isdir(map_dir) then
            os.mkdir(map_dir)
        end
    end)
rule_end()
add_rules("ensure_maps_dir")

local function resolve_lto_flag(cap_jobs)
    local lto_jobs = tonumber(os.getenv("OMNILAUNCH_LTO_JOBS"))
    if not lto_jobs or lto_jobs < 1 then
        lto_jobs = tonumber(os.getenv("OMNILAUNCH_ADMITTED_CPUS"))
    end
    if lto_jobs and lto_jobs >= 1 then
        local jobs = math.floor(lto_jobs)
        if cap_jobs and cap_jobs >= 1 and jobs > cap_jobs then
            jobs = math.floor(cap_jobs)
        end
        return "-flto=" .. tostring(jobs)
    end
    return "-flto=auto"
end

-- OmniLaunch versioning
local version = "1.4.0"
local upstream_version = "SwitchU + sLaunch"
local version_define = string.format('SWITCHU_VERSION="%s"', version)
local upstream_define = string.format('SWITCHU_UPSTREAM_VERSION="%s"', upstream_version)

local function resolve_build_profile()
    if is_mode("debug") and has_config("dev_fast") then
        raise("dev_fast cannot be combined with debug mode")
    end
    if is_mode("debug") then
        return "debug"
    end
    if has_config("dev_fast") then
        return "dev-fast"
    end
    return "release"
end
local profile_define = string.format('OMNILAUNCH_BUILD_PROFILE="%s"', resolve_build_profile())

set_version(version)

add_requires("libsdl", "libsdl_mixer", "libsdl_ttf", "zlib", "libwebp", "nlohmann_json", "fmt", "libcurl", "curlpp", {configs = {toolchains = "devkita64"}})
if get_config("backend") ~= "sdl2" then
    add_requires("deko3d", {configs = {toolchains = "devkita64"}})
    if is_mode("debug") then
        add_requires("imgui", {configs = {toolchains = "devkita64"}})
    end
end

option("homebrew")
    set_default(false)
    set_showmenu(true)
    set_description("Build a standalone .nro homebrew for testing")
option_end()

option("dev_fast")
    set_default(false)
    set_showmenu(true)
    set_description("Experimental non-LTO -O2 dev build for Menu/Manager (not for distribution)")
option_end()

option("disable_pkg_cache")
    set_default(false)
    set_showmenu(true)
    set_description("Disable persistent downloaded package cache (e.g., SDL2 audout)")
option_end()

option("allow_no_client_key")
    set_default(false)
    set_showmenu(true)
    set_description("Allow building without official client key (community / test builds)")
option_end()

option("backend")
    set_default("deko3d")
    set_showmenu(true)
    set_description("GPU rendering backend: deko3d or sdl2")
    set_values("deko3d", "sdl2")
option_end()

option("termination_queue_test")
    set_default(false)
    set_showmenu(true)
    set_description("Enable explicit application lifecycle diagnostics")
option_end()

option("preflight_matrix_test")
    set_default(false)
    set_showmenu(true)
    set_description("Enable the RAM-only launch-preflight rejection matrix")
option_end()

option("preflight_edge_test")
    set_default(false)
    set_showmenu(true)
    set_description("Enable sleep/wake and failed-launch preflight diagnostics")
option_end()

option("resume_failure_test")
    set_default(false)
    set_showmenu(true)
    set_description("Enable deterministic suspended-application resume failure diagnostics")
option_end()

option("boot_guard_test")
    set_default(false)
    set_showmenu(true)
    set_description("Force every menu start to look like a start-up crash (boot guard test)")
option_end()

target("nxui")
    set_kind("static")
    set_default(false)
    if not is_plat("cross") then return end

    set_toolchains("devkita64")
    set_languages("c++20")

    add_files("lib/nxui/src/core/Application.cpp")
    add_files("lib/nxui/src/core/Animation.cpp")
    add_files("lib/nxui/src/core/I18n.cpp")
    add_files("lib/nxui/src/core/Input.cpp")
    add_files("lib/nxui/src/core/Theme.cpp")
    add_files("lib/nxui/src/widgets/*.cpp")
    add_files("lib/nxui/src/focus/*.cpp")
    add_files("lib/nxui/src/core/Font.cpp")
    -- Shared by both backends: the 3D quad primitive is pure geometry ending in
    -- addVertex, so a single copy keeps the deko3d and SDL2 paths identical.
    add_files("lib/nxui/src/core/Renderer_quad3d.cpp")

    if get_config("backend") == "sdl2" then
        add_defines("NXUI_BACKEND_SDL2", {public = true})
        add_files("lib/nxui/src/core/GpuDevice_sdl2.cpp")
        add_files("lib/nxui/src/core/Renderer_sdl2.cpp")
        add_files("lib/nxui/src/core/Texture_sdl2.cpp")
    else
        add_defines("NXUI_BACKEND_DEKO3D", {public = true})
        add_files("lib/nxui/src/core/GpuDevice.cpp")
        add_files("lib/nxui/src/core/Renderer.cpp")
        add_files("lib/nxui/src/core/Texture.cpp")
    end

    add_includedirs("lib/nxui/include", {public = true})
    add_includedirs("lib/nxui/include/nxui/third_party/stb")

    add_packages("libsdl", "libsdl_ttf", "libwebp")

    add_cxxflags("-frtti", "-fexceptions", {force = true})
    if get_config("backend") == "deko3d" then
        add_packages("deko3d", {links = is_mode("debug") and "deko3dd" or "deko3d"})
    end

    if is_mode("release") then
        if has_config("dev_fast") then
            add_cxflags("-O2", "-ffast-math", {force = true})
        else
            add_cxflags("-O3", resolve_lto_flag(), "-ffast-math", {force = true})
        end
    end
target_end()

target("espeak-ucd")
    set_kind("static")
    set_default(false)
    if not is_plat("cross") then return end

    set_toolchains("devkita64")
    set_languages("gnu11")

    add_files("lib/espeak-ng/src/ucd-tools/src/case.c")
    add_files("lib/espeak-ng/src/ucd-tools/src/categories.c")
    add_files("lib/espeak-ng/src/ucd-tools/src/ctype.c")
    add_files("lib/espeak-ng/src/ucd-tools/src/proplist.c")
    add_files("lib/espeak-ng/src/ucd-tools/src/scripts.c")
    add_files("lib/espeak-ng/src/ucd-tools/src/tostring.c")

    add_includedirs("lib/espeak-ng/src/ucd-tools/src/include", {public = true})
target_end()

target("espeak-ng")
    set_kind("static")
    set_default(false)
    if not is_plat("cross") then return end

    set_toolchains("devkita64")
    set_languages("gnu11")

    add_deps("espeak-ucd")

    add_files("lib/espeak-ng/src/libespeak-ng/common.c")
    add_files("lib/espeak-ng/src/libespeak-ng/mnemonics.c")
    add_files("lib/espeak-ng/src/libespeak-ng/error.c")
    add_files("lib/espeak-ng/src/libespeak-ng/ieee80.c")
    add_files("lib/espeak-ng/src/libespeak-ng/compiledata.c")
    add_files("lib/espeak-ng/src/libespeak-ng/compiledict.c")
    add_files("lib/espeak-ng/src/libespeak-ng/dictionary.c")
    add_files("lib/espeak-ng/src/libespeak-ng/encoding.c")
    add_files("lib/espeak-ng/src/libespeak-ng/intonation.c")
    add_files("lib/espeak-ng/src/libespeak-ng/langopts.c")
    add_files("lib/espeak-ng/src/libespeak-ng/numbers.c")
    add_files("lib/espeak-ng/src/libespeak-ng/phoneme.c")
    add_files("lib/espeak-ng/src/libespeak-ng/phonemelist.c")
    add_files("lib/espeak-ng/src/libespeak-ng/readclause.c")
    add_files("lib/espeak-ng/src/libespeak-ng/setlengths.c")
    add_files("lib/espeak-ng/src/libespeak-ng/soundicon.c")
    add_files("lib/espeak-ng/src/libespeak-ng/spect.c")
    add_files("lib/espeak-ng/src/libespeak-ng/ssml.c")
    add_files("lib/espeak-ng/src/libespeak-ng/synthdata.c")
    add_files("lib/espeak-ng/src/libespeak-ng/synthesize.c")
    add_files("lib/espeak-ng/src/libespeak-ng/tr_languages.c")
    add_files("lib/espeak-ng/src/libespeak-ng/translate.c")
    add_files("lib/espeak-ng/src/libespeak-ng/translateword.c")
    add_files("lib/espeak-ng/src/libespeak-ng/voices.c")
    add_files("lib/espeak-ng/src/libespeak-ng/wavegen.c")
    add_files("lib/espeak-ng/src/libespeak-ng/speech.c")
    add_files("lib/espeak-ng/src/libespeak-ng/espeak_api.c")

    add_includedirs("projects/menu/src/core/espeak_config", {public = false})
    add_includedirs("lib/nxui/include", {public = false})
    add_includedirs("lib/espeak-ng/src/include", {public = true})
    add_includedirs("lib/espeak-ng/src/libespeak-ng", {public = false})
    add_includedirs("lib/espeak-ng/src/ucd-tools/src/include", {public = false})
    add_defines("LIBESPEAK_NG_EXPORT=1")
    add_defines("_GNU_SOURCE")
    add_defines('PATH_ESPEAK_DATA="romfs:/espeak-ng-data"')
    add_cflags("-fwrapv", "-fvisibility=hidden", {force = true})
target_end()

local function resolve_ceiling_jobs()
    local env_jobs = tonumber(os.getenv("OMNILAUNCH_ADMITTED_CPUS"))
    if env_jobs and env_jobs >= 1 then
        return math.floor(env_jobs)
    end
    local cpu_jobs = tonumber(os.cpuinfo("ncpu")) or 4
    return math.max(1, math.floor(cpu_jobs))
end

local function resolve_admitted_jobs(option_jobs)
    local ceiling = resolve_ceiling_jobs()
    local opt_jobs = tonumber(option_jobs)
    local jobs = opt_jobs or ceiling
    if jobs > ceiling then
        jobs = ceiling
    end
    if jobs < 1 then
        jobs = 1
    end
    return math.floor(jobs)
end

local function resolve_ccache_wrapper(tool_name)
    if os.getenv("CCACHE_DISABLE") == "1" then
        return nil
    end
    local ccache_dir = os.getenv("CCACHE_DIR")
    if not ccache_dir or ccache_dir == "" then
        return nil
    end
    local devkitpro = os.getenv("DEVKITPRO") or "/opt/devkitpro"
    local dka_bin = path.normalize(path.join(devkitpro, "devkitA64", "bin"))
    local path_env = os.getenv("PATH") or ""
    for _, dir in ipairs(path_env:split(":")) do
        if dir ~= "" and path.normalize(dir) ~= dka_bin then
            local cand = path.join(dir, tool_name)
            if os.isfile(cand) then
                return cand
            end
        end
    end
    return nil
end

target("atmosphere-stratosphere")
    set_kind("phony")
    set_default(false)
    if not is_plat("cross") then return end

    on_build(function (target)
        if os.getenv("OMNILAUNCH_SKIP_STRATOSPHERE") == "1" then
            return
        end
        import("core.base.option")
        local ceiling = resolve_ceiling_jobs()
        local admitted = resolve_admitted_jobs(option.get("jobs"))
        local make_jobs = tonumber(os.getenv("OMNILAUNCH_MAKE_JOBS"))
        if not make_jobs or make_jobs < 1 then
            local tgt = option.get("target")
            if tgt == "atmosphere-stratosphere" or tgt == "switchu-daemon" then
                make_jobs = admitted
            else
                make_jobs = math.max(1, math.floor((admitted * 8 + 7) / 14))
            end
        else
            if make_jobs > ceiling then
                make_jobs = ceiling
            end
            make_jobs = math.floor(make_jobs)
        end
        local make_args = {"-C", "lib/Atmosphere-libs/libstratosphere", "-j" .. tostring(make_jobs)}
        local cc_wrap = resolve_ccache_wrapper("aarch64-none-elf-gcc")
        local cxx_wrap = resolve_ccache_wrapper("aarch64-none-elf-g++")
        if cc_wrap and cxx_wrap then
            table.insert(make_args, "CC=" .. cc_wrap)
            table.insert(make_args, "CXX=" .. cxx_wrap)
        end
        table.insert(make_args, "nx_release")
        os.execv("make", make_args)
    end)
target_end()

target("haze")
    set_kind("static")
    set_default(false)
    if not is_plat("cross") then return end

    set_toolchains("devkita64")
    set_languages("c++23")

    add_includedirs("lib/haze/include", {public = true})
    add_includedirs("lib/Atmosphere-libs/libvapours/include", {public = true})

    add_files("lib/haze/source/*.cpp")
    add_cxxflags("-frtti", "-fexceptions", {force = true})
    if is_mode("release") then
        if has_config("dev_fast") then
            add_cxflags("-O2", {force = true})
        else
            add_cxflags("-O3", resolve_lto_flag(), {force = true})
        end
    end
target_end()

local function generate_client_key_header(os, io, path, raise_fn)
    -- 1.1.1 request-signing secret (web/common/client_auth.py). Never the 1.1.0
    -- static key: that one is public in the 1.1.0 release ZIP. Accepts either
    -- "<64 hex>" (key id defaults to OMNILAUNCH_AUTH_KID or "k1") or "<kid>:<64 hex>".
    local kid = os.getenv("OMNILAUNCH_AUTH_KID") or "k1"
    local key = os.getenv("OMNILAUNCH_AUTH_SECRET")
    if not key or key == "" then
        local user_home = os.getenv("USERPROFILE") or os.getenv("HOME") or ""
        local key_file = path.join(user_home, ".omnilaunch", "auth-secret")
        if os.isfile(key_file) then
            key = io.readfile(key_file)
        else
            local legacy_file = path.join(user_home, ".switchu", "client-key")
            if os.isfile(legacy_file) then
                key = io.readfile(legacy_file)
            end
        end
    end
    if key then
        key = key:trim()
        local parsed_kid, parsed_key = key:match("^([%w_%-]+):(%x+)$")
        if parsed_kid then
            kid = parsed_kid
            key = parsed_key
        end
    end

    local allow_no_key = has_config("allow_no_client_key")
    if not key or key == "" then
        if allow_no_key then
            key = ""
        else
            raise_fn("Request-signing secret is missing! Set OMNILAUNCH_AUTH_SECRET (64 hex, optionally 'kid:hex') or create ~/.omnilaunch/auth-secret.")
        end
    else
        if not key:match("^[0-9a-fA-F]+$") or #key ~= 64 then
            raise_fn("OMNILAUNCH_AUTH_SECRET is invalid! Must be a 64-character hex string (got " .. tostring(#key) .. " chars).")
        end
        key = key:lower()
    end

    local gen_dir = path.join(os.projectdir(), "build/generated")
    if not os.isdir(gen_dir) then
        os.mkdir(gen_dir)
    end
    if #kid > 32 or not kid:match("^[%w_%-]+$") then
        raise_fn("OMNILAUNCH_AUTH_KID is invalid! Use up to 32 letters, digits, '-' or '_'.")
    end
    local header_path = path.join(gen_dir, "AuthSecret.hpp")
    local content = string.format([[#pragma once

// Generated by xmake at build time. Do not commit or edit.
namespace switchu::auth {
inline constexpr const char* kAuthKeyId = "%s";
inline constexpr const char* kAuthSecret = "%s";
inline constexpr bool hasAuthSecret() { return kAuthSecret[0] != 0; }
}
]], kid, key)
    local existing = os.isfile(header_path) and io.readfile(header_path) or ""
    if existing ~= content then
        io.writefile(header_path, content)
    end
end

-- Legacy static client key (X-SwitchU-Key / X-OmniLaunch-Key), consumed by ThemeHttp.cpp
-- through "ClientKey.hpp". It is a DIFFERENT credential from the request-signing secret
-- above: it is read only from SWITCHU_CLIENT_KEY or ~/.switchu/client-key, never from
-- OMNILAUNCH_AUTH_SECRET / ~/.omnilaunch/auth-secret, and it never writes AuthSecret.hpp.
-- Security note: a static key compiled into a distributable binary can be extracted from
-- that binary, so it identifies an official build for the servers' monitor mode but is not
-- a private secret. The signing-secret migration is tracked separately.
local function generate_legacy_client_key_header(os, io, path, raise_fn)
    local key = os.getenv("SWITCHU_CLIENT_KEY")
    if not key or key == "" then
        local user_home = os.getenv("USERPROFILE") or os.getenv("HOME") or ""
        local key_file = path.join(user_home, ".switchu", "client-key")
        if os.isfile(key_file) then
            key = io.readfile(key_file)
        end
    end
    if key then
        key = key:trim()
    end

    if not key or key == "" then
        if has_config("allow_no_client_key") then
            key = ""
        else
            raise_fn("Official client key is missing! Set SWITCHU_CLIENT_KEY or create ~/.switchu/client-key (64-character hex).")
        end
    else
        if not key:match("^[0-9a-fA-F]+$") or #key ~= 64 then
            raise_fn("SWITCHU_CLIENT_KEY is invalid! Must be a 64-character hex string (got " .. tostring(#key) .. " chars).")
        end
        key = key:lower()
    end

    local gen_dir = path.join(os.projectdir(), "build/generated")
    if not os.isdir(gen_dir) then
        os.mkdir(gen_dir)
    end
    local header_path = path.join(gen_dir, "ClientKey.hpp")
    local content = string.format([[#pragma once

// Generated by xmake at build time. Do not commit or edit.
namespace switchu::auth {
inline constexpr const char* kClientKey = "%s";
}
]], key)
    local existing = os.isfile(header_path) and io.readfile(header_path) or ""
    if existing ~= content then
        io.writefile(header_path, content)
    end
end

target("SwitchU")
    set_kind("binary")
    -- Output-only: a linker map matching this exact ELF (does not change code).
    add_ldflags("-Wl,-Map=$(buildir)/maps/SwitchU.map", {force = true})
    if not is_plat("cross") then return end

    set_toolchains("devkita64")
    set_languages("c++20")
    add_rules("switch")

    add_deps("nxui", "haze")
    add_includedirs("projects/common/include", {public = false})
    add_includedirs("projects/menu/src", {public = false})
    add_includedirs("build/generated", {public = false})
    add_includedirs("lib/haze/include", {public = false})
    add_includedirs("lib/Atmosphere-libs/libvapours/include", {public = false})
    add_files("projects/menu/src/**.cpp")
    add_packages("nlohmann_json", "fmt", "libsdl", "libsdl_mixer", "libsdl_ttf", "zlib", "libwebp", "libcurl", "curlpp")
    add_linkgroups("SDL2_ttf", "harfbuzz-subset", "harfbuzz", "freetype", "png16", "bz2", "z", {group = true})
    add_linkgroups("SDL2_mixer", "FLAC++", "FLAC", "vorbisidec", "ogg", "modplug", "opusurl", "opusfile", "opus", {group = true})
    add_linkgroups("avformat", "avcodec", "swscale", "swresample", "avutil", "dav1d", "z", {group = true})
    add_defines("SWITCHU_HAS_VIDEO=1", "SWITCHU_HAS_NVTEGRA=1")

    if is_mode("debug") and get_config("backend") ~= "sdl2" then
        add_packages("imgui")
        add_defines("SWITCHU_DEBUG_UI")
    end

    add_cxxflags("-frtti", "-fexceptions", {force = true})
    if get_config("backend") == "deko3d" then
        add_packages("deko3d", {links = is_mode("debug") and "deko3dd" or "deko3d"})
        add_linkorders(is_mode("debug") and "deko3dd" or "deko3d", "nx")
    end
    add_syslinks("nx", "mbedtls", "mbedcrypto")

    if is_mode("release") then
        if has_config("dev_fast") then
            add_cxflags("-O2", "-ffast-math", {force = true})
        else
            add_cxflags("-O3", resolve_lto_flag(), "-ffast-math", {force = true})
            add_ldflags(resolve_lto_flag(), {force = true})
        end
        -- Keep the linked ELF symbolizable so ns_debug.sh can resolve
        -- addresses from atmosphere/crash_reports. mode.release would strip
        -- it, and it only applies its defaults when the target hasn't set
        -- them. The .nso the console runs is generated from this ELF and
        -- carries no symbol or DWARF sections, so this costs nothing at
        -- runtime.
        set_symbols("debug")
        set_strip("none")
    end

    add_defines(version_define)
    add_defines(upstream_define)
    add_defines(profile_define)
    add_deps("espeak-ng")
    add_includedirs("lib/espeak-ng/src/include")
    add_syslinks("m")

    before_build(function(target)
        generate_client_key_header(os, io, path, raise)
        generate_legacy_client_key_header(os, io, path, raise)
        local source_dir = path.join(os.projectdir(), "lib/espeak-ng")
        local build_dir = path.join(os.projectdir(), "build/espeak-ng-native")
        local data_dir = path.join(build_dir, "espeak-ng-data")

        if not os.isdir(source_dir) then
            raise("eSpeak NG submodule is missing: " .. source_dir)
        end

        cprint("${color.build.target}generating${clear} eSpeak NG data")
        os.vrunv("cmake", {
            "-S", source_dir,
            "-B", build_dir,
            "-DENABLE_TESTS=OFF",
            "-DBUILD_SHARED_LIBS=OFF",
            "-DUSE_LIBSONIC=OFF",
            "-DUSE_LIBPCAUDIO=OFF",
            "-DUSE_MBROLA=OFF",
            "-DSONIC_LIB=/usr/lib/libm.so",
            "-DSONIC_INC=/usr/include"
        })
        os.vrunv("cmake", {"--build", build_dir, "--target", "data", "--parallel", "1"})

        if not os.isfile(path.join(data_dir, "phondata")) or
           not os.isfile(path.join(data_dir, "fr_dict")) then
            raise("eSpeak NG data generation did not produce required runtime files")
        end
    end)

    if has_config("homebrew") then
        add_defines("SWITCHU_HOMEBREW")
        set_values("switch.name",    "OmniLaunch")
        set_values("switch.author",  "ncarvalho99")
        set_values("switch.version", version)
        set_values("switch.romfs",   "romfs")
        set_values("switch.tid",     "0100000000001000")
        set_values("switch.json",    "OmniLaunch.json")
        set_values("switch.format",  "nro")
    else
        add_defines("SWITCHU_MENU")
        if has_config("termination_queue_test") then
            add_defines("SWITCHU_TERMINATION_QUEUE_TEST")
        end
        if has_config("preflight_edge_test") then
            add_defines("SWITCHU_PREFLIGHT_EDGE_TEST")
        end
        if has_config("resume_failure_test") then
            add_defines("SWITCHU_RESUME_FAILURE_TEST")
        end
        set_values("switch.name",    "omnilaunch-menu")
        set_values("switch.author",  "ncarvalho99")
        set_values("switch.version", version)
        set_values("switch.romfs",   "romfs")
        set_values("switch.json",    "projects/menu/menu.json")
        set_values("switch.format",  "nsp")
        set_values("switch.install_contents", false)
        set_values("switch.assets_dir", "OmniLaunch")
        set_values("switch.raw_exefs_dir", "switch/OmniLaunch/bin/menu")
    end
target_end()

target("SwitchU-Manager")
    set_kind("binary")
    -- Output-only: a linker map matching this exact ELF (does not change code).
    add_ldflags("-Wl,-Map=$(buildir)/maps/SwitchU-Manager.map", {force = true})
    if not is_plat("cross") then return end

    set_toolchains("devkita64")
    set_languages("c++20")
    add_rules("switch")

    add_deps("nxui")
    add_includedirs("projects/common/include", {public = false})
    add_includedirs("projects/menu/src", {public = false})
    add_includedirs("projects/manager/src", {public = false})
    add_includedirs("build/generated", {public = false})
    add_files("projects/manager/src/**.cpp")
    add_files("projects/menu/src/widgets/ActionButton.cpp")
    add_files("projects/menu/src/widgets/OverlayDialog.cpp")
    add_files("projects/menu/src/widgets/SelectionCursor.cpp")
    add_packages("libsdl", "libsdl_ttf", "zlib", "libwebp", "libcurl", "nlohmann_json")
    add_links("minizip")
    add_linkgroups("SDL2_ttf", "harfbuzz-subset", "harfbuzz", "freetype", "png16", "bz2", "z", {group = true})

    add_cxxflags("-frtti", "-fexceptions", {force = true})
    if get_config("backend") == "deko3d" then
        add_packages("deko3d", {links = is_mode("debug") and "deko3dd" or "deko3d"})
        add_linkorders(is_mode("debug") and "deko3dd" or "deko3d", "nx")
    end
    add_syslinks("nx")
    add_defines(version_define)
    add_defines(profile_define)

    if is_mode("release") then
        if has_config("dev_fast") then
            add_cxflags("-O2", "-ffast-math", {force = true})
        else
            add_cxflags("-O3", resolve_lto_flag(2), "-ffast-math", {force = true})
            add_ldflags(resolve_lto_flag(2), {force = true})
        end
    end

    before_build(function(target)
        generate_client_key_header(os, io, path, raise)
        local romfs_dir = path.join(os.projectdir(), "build/manager-romfs")
        local font_dir = path.join(romfs_dir, "fonts")
        local i18n_dir = path.join(romfs_dir, "i18n")
        os.mkdir(font_dir)
        os.mkdir(i18n_dir)
        os.cp(path.join(os.projectdir(), "romfs/fonts/DejaVuSans.ttf"), font_dir)
        os.cp(path.join(os.projectdir(), "projects/manager/romfs/i18n/*.json"), i18n_dir)
    end)

    set_values("switch.name",    "OmniLaunch-Manager")
    set_values("switch.author",  "ncarvalho99")
    set_values("switch.version", version)
    set_values("switch.romfs",   "build/manager-romfs")
    set_values("switch.icon",    "projects/manager/icon.jpg")
    set_values("switch.format",  "nro")
target_end()

-- OmniLaunch Loader: installed as sdmc:/hbmenu.nro so Atmosphere's homebrew
-- loader chains directly into the picked .nro in full application mode (HomeNX F0/F2).
target("OmniLaunch-Loader")
    set_kind("binary")
    -- Output-only: a linker map matching this exact ELF (does not change code).
    add_ldflags("-Wl,-Map=$(buildir)/maps/OmniLaunch-Loader.map", {force = true})
    add_defines(profile_define)
    if not is_plat("cross") then return end

    set_toolchains("devkita64")
    set_languages("c++20")
    add_rules("switch")
    add_files("projects/loader/src/*.cpp")
    add_syslinks("nx")

    set_values("switch.name",    "OmniLaunch-Loader")
    set_values("switch.author",  "OmniLaunch")
    set_values("switch.version", version)
    set_values("switch.icon",    "projects/manager/icon.jpg")
    set_values("switch.format",  "nro")
target_end()

-- In-game Discord toasts (homenx_todo J1). A separate system module the daemon
-- starts only while a game runs and the option is on; network code never goes
-- into the daemon itself.
target("omnilaunch-notifier")
    set_kind("binary")
    -- Output-only: a linker map matching this exact ELF (does not change code).
    add_ldflags("-Wl,-Map=$(buildir)/maps/omnilaunch-notifier.map", {force = true})
    add_defines(version_define)
    add_defines(profile_define)
    if not is_plat("cross") then return end
    set_default(not has_config("homebrew"))

    set_toolchains("devkita64")
    set_languages("c++20")
    add_rules("switch")
    add_files("projects/notifier/src/*.cpp")
    add_packages("nlohmann_json", "libcurl")
    add_syslinks("curl", "z", "nx")
    add_cxxflags("-fno-rtti", {force = true})
    if is_mode("release") then
        add_cxflags("-Os", {force = true})
    end

    set_values("switch.name",    "omnilaunch-notifier")
    set_values("switch.author",  "ncarvalho99")
    set_values("switch.version", version)
    set_values("switch.tid",     "0100000000001E00")
    set_values("switch.json",    "projects/notifier/notifier.json")
    set_values("switch.format",  "nsp")
target_end()

target("switchu-daemon")
    set_kind("binary")
    -- Output-only: a linker map matching this exact ELF (does not change code).
    add_ldflags("-Wl,-Map=$(buildir)/maps/switchu-daemon.map", {force = true})
    add_defines(version_define)
    add_defines(profile_define)
    if not is_plat("cross") then return end
    set_default(not has_config("homebrew"))

    set_toolchains("devkita64")
    set_languages("c++20")
    add_rules("switch")

    add_deps("atmosphere-stratosphere")

    add_files("projects/daemon/src/**.cpp")
    -- The daemon applies launcher updates at boot, which needs the same audited
    -- extractor the menu uses. Shared rather than copied: two implementations of
    -- unpacking an archive onto the card is one too many.
    add_files("projects/menu/src/themeshop/ZipReader.cpp")
    add_includedirs("projects/menu/src", {public = false})

    add_includedirs("projects/common/include", {public = false})
    add_includedirs("lib/Atmosphere-libs/libstratosphere/include")
    add_includedirs("lib/Atmosphere-libs/libvapours/include")

    add_defines(
        "ATMOSPHERE",
        "ATMOSPHERE_IS_STRATOSPHERE",
        "ATMOSPHERE_OS_HORIZON",
        "ATMOSPHERE_BOARD_NINTENDO_NX",
        "ATMOSPHERE_ARCH_ARM64",
        "ATMOSPHERE_ARCH_ARM_V8A",
        "_GNU_SOURCE"
    )
    if has_config("boot_guard_test") then
        -- A crash injector that can drive the console into stock qlaunch must never
        -- be linkable into something that could be distributed.
        if is_mode("release") then
            raise("boot_guard_test is a debug-only diagnostic; refusing a release build")
        end
        add_defines("SWITCHU_BOOT_GUARD_TEST")
    end
    if has_config("termination_queue_test") then
        add_defines("SWITCHU_TERMINATION_QUEUE_TEST")
    end
    if has_config("preflight_matrix_test") then
        add_defines("SWITCHU_PREFLIGHT_MATRIX_TEST")
    end
    if has_config("preflight_edge_test") then
        add_defines("SWITCHU_PREFLIGHT_EDGE_TEST")
    end
    if has_config("resume_failure_test") then
        add_defines("SWITCHU_RESUME_FAILURE_TEST")
    end
    add_cxxflags("-fno-rtti", "-fexceptions", "-std=gnu++23", {force = true})
    add_packages("zlib")
    add_linkdirs("lib/Atmosphere-libs/libstratosphere/lib/nintendo_nx_arm64_armv8a/release")
    add_links("stratosphere")
    add_syslinks("nx")

    if is_mode("release") then
        add_cxflags("-O3", resolve_lto_flag(), "-ffast-math", {force = true})
        add_ldflags(resolve_lto_flag(), {force = true})
        -- See the note on the SwitchU target: keep the ELF symbolizable for
        -- crash report resolution without affecting the generated .nso.
        set_symbols("debug")
        set_strip("none")
    end

    set_values("switch.name",    "omnilaunch-daemon")
    set_values("switch.author",  "ncarvalho99")
    set_values("switch.version", version)
    set_values("switch.tid",     "0100000000001000")
    set_values("switch.json",    "projects/daemon/daemon.json")
    set_values("switch.format",  "nsp")
target_end()
