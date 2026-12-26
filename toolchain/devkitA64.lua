toolchain("devkita64")
    set_kind("standalone")
    on_check("check")

    on_load(function(toolchain)
        local DEVKITPRO = os.getenv("DEVKITPRO") or "/opt/devkitpro"
        local DKA64    = path.join(DEVKITPRO, "devkitA64")
        local LIBNX    = path.join(DEVKITPRO, "libnx")
        local bin      = path.join(DKA64, "bin")
        local pre      = "aarch64-none-elf-"

        local function resolve_compiler(tool_name, fallback_path)
            if os.getenv("CCACHE_DISABLE") ~= "1" then
                local ccache_dir = os.getenv("CCACHE_DIR")
                if ccache_dir and ccache_dir ~= "" then
                    local path_env = os.getenv("PATH") or ""
                    for _, dir in ipairs(path_env:split(":")) do
                        if dir ~= "" and path.normalize(dir) ~= path.normalize(bin) then
                            local cand = path.join(dir, tool_name)
                            if os.isfile(cand) then
                                return cand
                            end
                        end
                    end
                end
            end
            return fallback_path
        end

        -- Compiler tools
        toolchain:set("toolset", "cc",     resolve_compiler(pre .. "gcc", path.join(bin, pre .. "gcc")))
        toolchain:set("toolset", "cxx",    resolve_compiler(pre .. "g++", path.join(bin, pre .. "g++")))
        toolchain:set("toolset", "ld",     path.join(bin, pre .. "g++"))
        toolchain:set("toolset", "sh",     path.join(bin, pre .. "g++"))
        toolchain:set("toolset", "ar",     path.join(bin, pre .. "gcc-ar"))
        toolchain:set("toolset", "ranlib", path.join(bin, pre .. "gcc-ranlib"))
        toolchain:set("toolset", "strip",  path.join(bin, pre .. "strip"))
        toolchain:set("toolset", "as",     path.join(bin, pre .. "gcc"))

        -- Architecture flags
        toolchain:add("cxflags",
            "-march=armv8-a+crc+crypto", "-mtune=cortex-a57",
            "-mtp=soft", "-fPIE",
            "-ffunction-sections", "-fdata-sections",
            {force = true})

        toolchain:add("asflags",
            "-g",
            "-march=armv8-a+crc+crypto", "-mtune=cortex-a57",
            "-mtp=soft", "-fPIE",
            {force = true})

        toolchain:add("ldflags",
            "-specs=" .. path.join(LIBNX, "switch.specs"),
            "-march=armv8-a+crc+crypto", "-mtune=cortex-a57",
            "-mtp=soft", "-fPIE",
            "-Wl,--gc-sections",
            {force = true})

        -- Defines
        toolchain:add("defines", "__SWITCH__")

        -- libnx (always needed for switch.specs / <switch.h>)
        toolchain:add("includedirs", path.join(LIBNX, "include"))
        toolchain:add("linkdirs", path.join(LIBNX, "lib"))

        -- portlibs, exactly as devkitPro's own switch_rules exposes them.
        -- Packages xmake builds from source (curlpp, fmt) reach their
        -- pacman-installed dependencies no other way: switch-repo hands those
        -- back through on_fetch, and that result does not propagate into a
        -- source build, so curlpp failed on <curl/curl.h> and then on -lcurl.
        local PORTLIBS = path.join(DEVKITPRO, "portlibs", "switch")
        toolchain:add("includedirs", path.join(PORTLIBS, "include"))
        toolchain:add("linkdirs", path.join(PORTLIBS, "lib"))
    end)
toolchain_end()
