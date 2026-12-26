package("libsdl")
    set_homepage("https://github.com/devkitPro/SDL")
    set_description("SDL2 for Nintendo Switch using the audout audio backend")
    set_license("Zlib")

    add_deps("mesa", "libnx")

    on_fetch(function(package)
        local package_name = "switch-sdl2-2.28.5-3-any.pkg.tar.zst"
        local package_urls = {
            "https://wii.leseratte10.de/devkitPro/switch/sdl2/" .. package_name,
            -- The Wayback Machine's copy of the same file, for when the mirror
            -- is down: it answered 502 for the whole site and stopped every
            -- build at configure. The checksum below is what makes a second
            -- source acceptable; it is verified whichever one answered.
            "https://web.archive.org/web/2025id_/https://wii.leseratte10.de/devkitPro/switch/sdl2/" .. package_name
        }
        local package_sha256 = "b554bde32201f32f93a5be1a6561cf2abb9fd7755e00ebbce8a692b89cf0646e"
        local root = path.join(os.projectdir(), "build", "sdl2-audout")
        local package_path = path.join(root, package_name)
        local archive = path.join(root, "lib", "libSDL2.a")
        local devkitpro = os.getenv("DEVKITPRO") or "/opt/devkitpro"
        local nm = path.join(devkitpro, "devkitA64", "bin", "aarch64-none-elf-nm")

        local cache_disabled = (os.getenv("OMNILAUNCH_PKG_CACHE_DISABLE") == "1") or (get_config and get_config("disable_pkg_cache") == true)
        local cached_pkg = nil
        -- "Disabled" forbids WRITING a persistent package cache. A cache directory that was given EXPLICITLY
        -- (OMNILAUNCH_PKG_CACHE_DIR, e.g. the job-private copy of a verified read-only dependency store) is still
        -- read, and its content is sha256-verified below, so a secret-bearing offline build needs no download.
        local explicit_cache = os.getenv("OMNILAUNCH_PKG_CACHE_DIR")
        local read_cache = (not cache_disabled) or (explicit_cache ~= nil and explicit_cache ~= "")
        if read_cache then
            local cache_base = os.getenv("OMNILAUNCH_PKG_CACHE_DIR")
            if not cache_base or cache_base == "" then
                -- xmake treats XMAKE_GLOBALDIR as the PARENT of its ".xmake" global directory
                -- (packages/, cache/, repositories/ live in $XMAKE_GLOBALDIR/.xmake), so the package
                -- cache belongs under $XMAKE_GLOBALDIR/.xmake, matching the unset default ~/.xmake.
                local xg = os.getenv("XMAKE_GLOBALDIR")
                if xg and xg ~= "" then
                    xg = path.join(xg, ".xmake")
                else
                    local home = os.getenv("HOME") or os.getenv("USERPROFILE") or ""
                    if home ~= "" then
                        xg = path.join(home, ".xmake")
                    end
                end
                if xg and xg ~= "" then
                    cache_base = path.join(xg, "omnilaunch-pkg-cache")
                end
            end
            if cache_base and cache_base ~= "" then
                cached_pkg = path.join(cache_base, package_sha256, package_name)
            end
        end

        -- Read-only use of an explicit cache: the build output directory must not be, or live inside, that cache
        -- (otherwise the "copy out of the cache" and download steps below would write into it).
        if cache_disabled and cached_pkg then
            local function norm(q)
                local s = path.absolute(q):gsub("\\", "/")
                s = s:gsub("(.)/+$", "%1")   -- keep a lone "/" (filesystem root) intact
                return s
            end
            local cache_root = norm(os.getenv("OMNILAUNCH_PKG_CACHE_DIR") or "")
            local out_root = norm(root)
            local prefix = (cache_root == "/") and "/" or (cache_root .. "/")
            if cache_root ~= "" and (out_root == cache_root or out_root:sub(1, #prefix) == prefix) then
                raise("OMNILAUNCH_PKG_CACHE_DIR must not contain the build output directory when package-cache writing is disabled")
            end
        end

        os.mkdir(root)
        if not os.isfile(package_path) and cached_pkg and os.isfile(cached_pkg) then
            if hash.sha256(cached_pkg) == package_sha256 then
                cprint("${color.build.target}using cached${clear} SDL2 audout (sha256 verified)")
                os.cp(cached_pkg, package_path)
            else
                if cache_disabled then
                    -- Read-only use of an explicit store: never modify it, just ignore the bad entry and fall back.
                    cprint("${color.warning}ignoring corrupt cached SDL2 audout (%s); cache is read-only", cached_pkg)
                else
                    cprint("${color.warning}discarding corrupt cached SDL2 audout (%s)", cached_pkg)
                    try { function () os.tryrm(cached_pkg) end }
                end
            end
        end

        if not os.isfile(package_path) then
            cprint("${color.build.target}downloading${clear} SDL2 audout")
            local downloaded = false
            for _, package_url in ipairs(package_urls) do
                downloaded = try { function ()
                    os.execv("curl", {"-fL", "--retry", "2", package_url, "-o", package_path})
                    return true
                end }
                if downloaded then break end
                os.tryrm(package_path)
                cprint("${color.warning}SDL2 audout unavailable from %s", package_url)
            end
            if not downloaded then
                raise("could not download " .. package_name)
            end
        end
        if hash.sha256(package_path) ~= package_sha256 then
            os.tryrm(package_path)
            raise("unexpected checksum for " .. package_name)
        end
        if (not cache_disabled) and cached_pkg and not os.isfile(cached_pkg) then
            try { function ()
                local cdir = path.directory(cached_pkg)
                os.mkdir(cdir)
                local tmp_cache = cached_pkg .. ".tmp." .. tostring(math.floor(os.mclock and os.mclock() or 0))
                os.cp(package_path, tmp_cache)
                if hash.sha256(tmp_cache) == package_sha256 then
                    os.mv(tmp_cache, cached_pkg)
                else
                    os.tryrm(tmp_cache)
                end
            end }
        end
        if not os.isfile(archive) then
            cprint("${color.build.target}extracting${clear} SDL2 audout")
            os.execv("tar", {"--zstd", "-xf", package_path, "--strip-components=4", "-C", root})
        end
        os.execv("sh", {
            "-c",
            'symbols="$($1 -g "$2")" && printf "%s" "$symbols" | grep -q audout && ! printf "%s" "$symbols" | grep -q audren',
            "verify-sdl2-audout",
            nm,
            archive
        })

        return {
            version = "2.28.5-3",
            includedirs = path.join(root, "include"),
            linkdirs = path.join(root, "lib"),
            links = {"SDL2"},
            syslinks = {"pthread"}
        }
    end)
package_end()
