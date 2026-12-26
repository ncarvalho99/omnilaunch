#!/usr/bin/env bash
# Runs inside switchu-build with the repository bind-mounted at /src.

set -o pipefail
exec 2>&1

MODE="${1:-release}"
VARIANT="${2:-sysmodule}"
TERMINATION_QUEUE_TEST="${3:-off}"
PREFLIGHT_MATRIX_TEST="${4:-off}"
PREFLIGHT_EDGE_TEST="${5:-off}"
RESUME_FAILURE_TEST="${6:-off}"
BOOT_GUARD_TEST="${7:-off}"
DISABLE_PKG_CACHE="${8:-off}"
ALLOW_NO_CLIENT_KEY="${9:-off}"
cd /src || exit 1

case "$MODE" in release|debug|dev-fast) ;; *) echo "modo invalido: $MODE"; exit 2;; esac
case "$VARIANT" in sysmodule|homebrew) ;; *) echo "variante invalida: $VARIANT"; exit 2;; esac
case "$TERMINATION_QUEUE_TEST" in on|off) ;; *) echo "teste de fila invalido: $TERMINATION_QUEUE_TEST"; exit 2;; esac
case "$PREFLIGHT_MATRIX_TEST" in on|off) ;; *) echo "teste de preflight invalido: $PREFLIGHT_MATRIX_TEST"; exit 2;; esac
case "$PREFLIGHT_EDGE_TEST" in on|off) ;; *) echo "teste de borda de preflight invalido: $PREFLIGHT_EDGE_TEST"; exit 2;; esac
case "$RESUME_FAILURE_TEST" in on|off) ;; *) echo "teste de falha de retomada invalido: $RESUME_FAILURE_TEST"; exit 2;; esac
if [ "$BOOT_GUARD_TEST" = on ] && [ "$MODE" != debug ]; then echo "teste do guard de boot so existe em build debug"; exit 2; fi
case "$BOOT_GUARD_TEST" in on|off) ;; *) echo "teste do guard de boot invalido: $BOOT_GUARD_TEST"; exit 2;; esac
case "$DISABLE_PKG_CACHE" in on|off) ;; *) echo "opcao de cache de pacotes invalida: $DISABLE_PKG_CACHE"; exit 2;; esac
case "$ALLOW_NO_CLIENT_KEY" in on|off) ;; *) echo "opcao allow_no_client_key invalida: $ALLOW_NO_CLIENT_KEY"; exit 2;; esac

DIAGNOSTIC_TEST_COUNT=0
for DIAGNOSTIC_TEST_MODE in "$TERMINATION_QUEUE_TEST" "$PREFLIGHT_MATRIX_TEST" "$PREFLIGHT_EDGE_TEST" "$RESUME_FAILURE_TEST" "$BOOT_GUARD_TEST"; do
    if [ "$DIAGNOSTIC_TEST_MODE" = on ]; then
        DIAGNOSTIC_TEST_COUNT=$((DIAGNOSTIC_TEST_COUNT + 1))
    fi
done
if [ "$DIAGNOSTIC_TEST_COUNT" -gt 1 ]; then
    echo "use apenas um modo de diagnostico por build"
    exit 2
fi
if [ "$VARIANT" != sysmodule ] && [ "$DIAGNOSTIC_TEST_COUNT" -gt 0 ]; then
    echo "modos de diagnostico sao validos apenas para sysmodule"
    exit 2
fi

if [ "$MODE" = dev-fast ]; then
    XMAKE_MODE=release
    DEV_FAST_ARG=--dev_fast=y
    BUILD_ROOT="build/dev-fast"
    ZIP_TAG="1.4.0-dev-fast"
else
    XMAKE_MODE="$MODE"
    DEV_FAST_ARG=--dev_fast=n
    BUILD_ROOT="build"
    ZIP_TAG="1.4.1"
fi

if [ "$DISABLE_PKG_CACHE" = on ] || [ "${OMNILAUNCH_PKG_CACHE_DISABLE:-0}" = "1" ]; then
    export OMNILAUNCH_PKG_CACHE_DISABLE=1
    DISABLE_PKG_CACHE_ARG=--disable_pkg_cache=y
else
    DISABLE_PKG_CACHE_ARG=--disable_pkg_cache=n
fi

if [ "$ALLOW_NO_CLIENT_KEY" = on ] || [ "${OMNILAUNCH_ALLOW_NO_CLIENT_KEY:-0}" = "1" ]; then
    ALLOW_NO_KEY_ARG=--allow_no_client_key=y
    CREDENTIAL_FREE_VAL=true
else
    ALLOW_NO_KEY_ARG=--allow_no_client_key=n
    CREDENTIAL_FREE_VAL=false
fi

# CMake records the source directory. A cache produced outside Docker cannot
# safely be reused under /src, but an already-valid Docker cache is retained.
CACHE=build/espeak-ng-native/CMakeCache.txt
if [ -f "$CACHE" ] && ! grep -q '^CMAKE_HOME_DIRECTORY:INTERNAL=/src/' "$CACHE"; then
    echo "cache CMake gerado para outro diretorio de origem, descartando"
    rm -rf build/espeak-ng-native
fi

# Windows dependency files have paths such as C:/..., which GNU make parses as
# a target separator. Remove only the affected Atmosphere build state.
STRAT=lib/Atmosphere-libs/libstratosphere
if [ -d "$STRAT/build" ] && grep -rlsE '(^|[^A-Za-z])[A-Za-z]:[/\\]' --include='*.d' "$STRAT/build" | head -1 | grep -q .; then
    echo "descartando objetos libstratosphere com paths Windows"
    rm -rf "$STRAT/build" "$STRAT/lib"
fi

if [ "$VARIANT" = homebrew ]; then
    HOMEBREW=--homebrew=y
else
    HOMEBREW=--homebrew=n
fi

if [ "$TERMINATION_QUEUE_TEST" = on ]; then
    TERMINATION_QUEUE_TEST_ARG=--termination_queue_test=y
else
    TERMINATION_QUEUE_TEST_ARG=--termination_queue_test=n
fi

if [ "$PREFLIGHT_MATRIX_TEST" = on ]; then
    PREFLIGHT_MATRIX_TEST_ARG=--preflight_matrix_test=y
else
    PREFLIGHT_MATRIX_TEST_ARG=--preflight_matrix_test=n
fi

if [ "$PREFLIGHT_EDGE_TEST" = on ]; then
    PREFLIGHT_EDGE_TEST_ARG=--preflight_edge_test=y
else
    PREFLIGHT_EDGE_TEST_ARG=--preflight_edge_test=n
fi

if [ "$RESUME_FAILURE_TEST" = on ]; then
    RESUME_FAILURE_TEST_ARG=--resume_failure_test=y
else
    RESUME_FAILURE_TEST_ARG=--resume_failure_test=n
fi

if [ "$BOOT_GUARD_TEST" = on ]; then
    BOOT_GUARD_TEST_ARG=--boot_guard_test=y
else
    BOOT_GUARD_TEST_ARG=--boot_guard_test=n
fi

JOBS="${OMNILAUNCH_ADMITTED_CPUS:-$(nproc)}"
case "$JOBS" in
    ''|*[!0-9]*) JOBS="$(nproc)" ;;
esac
if [ "$JOBS" -lt 1 ]; then JOBS=1; fi

# Explicitly clear CCACHE_SLOPPINESS (overriding any ccache.conf setting): Atmosphere
# uses #include <stratosphere.hpp> without -fpch-preprocess, so pch_defines causes
# stale .gch preprocessed hits when a PCH header macro changes.
export CCACHE_SLOPPINESS=""
export CCACHE_COMPILERCHECK="${CCACHE_COMPILERCHECK:-content}"
export OMNILAUNCH_CCACHE_GENERATION="${OMNILAUNCH_CCACHE_GENERATION:-gen2-strict}"
export OMNILAUNCH_CCACHE_PROFILE="cross-aarch64-${XMAKE_MODE}"

# If /root/.xmake is mounted read-only (required for secret-bearing builds),
# copy it into a job-private writable directory so xmake can update its local repo
# metadata without touching a shared persistent cache volume.
if [ -d /root/.xmake ] && [ ! -w /root/.xmake ]; then
    rm -rf /tmp/job-xmake-global && mkdir -p /tmp/job-xmake-global
    XMAKE_STORE_SRC=/root/.xmake
    if [ "$CREDENTIAL_FREE_VAL" = false ]; then
        # Authenticated build: the promoted store is the ONLY acceptable dependency source and is
        # verified inside the job against the expected content hash (OMNILAUNCH_XMAKE_STORE_ID, a
        # non-secret id supplied by the trusted executor). No fallback to the whole mount.
        if ! printf '%s' "${OMNILAUNCH_XMAKE_STORE_ID:-}" | grep -Eq '^[0-9a-f]{64}$'; then
            echo "authenticated build requires OMNILAUNCH_XMAKE_STORE_ID (64 hex); refusing"; exit 1
        fi
        python3 /src/tools/xmake_store_manifest.py /root/.xmake > /tmp/store-check.txt || { echo "dependency store hashing failed"; exit 1; }
        if ! grep -q "tree_sha256=$OMNILAUNCH_XMAKE_STORE_ID" /tmp/store-check.txt; then
            echo "dependency store hash differs from the expected id; refusing"; cat /tmp/store-check.txt; exit 1
        fi
        echo "dependency store verified: $OMNILAUNCH_XMAKE_STORE_ID"
    elif [ -f /root/.xmake/_prepared/store-manifest.json ]; then
        # Credential-free offline reference build: prefer the prepared (hashed) store when present.
        XMAKE_STORE_SRC=/root/.xmake/_prepared
    fi
    echo "xmake store source: $XMAKE_STORE_SRC (read-only; job-private copy at /tmp/job-xmake-global/.xmake)"
    cp -a "$XMAKE_STORE_SRC" /tmp/job-xmake-global/.xmake || exit $?
    export XMAKE_GLOBALDIR=/tmp/job-xmake-global
    export OMNILAUNCH_PKG_CACHE_DIR="${OMNILAUNCH_PKG_CACHE_DIR:-/tmp/job-xmake-global/.xmake/omnilaunch-pkg-cache}"

    # Offline dependency store: xmake clones the project-scoped package repository (add_repositories
    # in xmake.lua) into /src/.xmake/<plat>/<arch>/repositories on first use. The store carries the
    # exact pinned checkout (written by tools/prepare-offline-deps.sh, never by a secret-bearing job).
    XMAKE_PLATARCH="$(uname -s | tr 'A-Z' 'a-z')/$(uname -m)"
    STORE_REPOS=/tmp/job-xmake-global/.xmake/project-repos
    if [ -d "$STORE_REPOS" ]; then
        for repo in "$STORE_REPOS"/*; do
            [ -d "$repo/.git" ] || continue
            dest="/src/.xmake/$XMAKE_PLATARCH/repositories/$(basename "$repo")"
            mkdir -p "$(dirname "$dest")" && rm -rf "$dest" && cp -a "$repo" "$dest" || exit $?
            echo "offline store: seeded project repository $(basename "$repo") at $(git -C "$dest" rev-parse HEAD)"
        done
    fi
fi

mkdir -p build/maps "$BUILD_ROOT/maps"
xmake f --yes -p cross -m "$XMAKE_MODE" -a aarch64 --toolchain=devkita64 -o "$BUILD_ROOT" "$HOMEBREW" "$DEV_FAST_ARG" "$DISABLE_PKG_CACHE_ARG" "$ALLOW_NO_KEY_ARG" "$TERMINATION_QUEUE_TEST_ARG" "$PREFLIGHT_MATRIX_TEST_ARG" "$PREFLIGHT_EDGE_TEST_ARG" "$RESUME_FAILURE_TEST_ARG" "$BOOT_GUARD_TEST_ARG" --ccache=n --root || exit $?
export OMNILAUNCH_ADMITTED_CPUS="$JOBS"
if [ "$VARIANT" = sysmodule ] && [ "$JOBS" -ge 4 ]; then
    MAKE_JOBS=$(( (JOBS * 8 + 7) / 14 ))
    if [ "$MAKE_JOBS" -ge "$JOBS" ]; then MAKE_JOBS=$((JOBS - 1)); fi
    if [ "$MAKE_JOBS" -lt 1 ]; then MAKE_JOBS=1; fi
    XMAKE_JOBS=$((JOBS - MAKE_JOBS + 1))
    LTO_JOBS="$JOBS"
    if [ "$LTO_JOBS" -gt 10 ]; then LTO_JOBS=10; fi
    if [ "$LTO_JOBS" -lt 1 ]; then LTO_JOBS=1; fi
    OMNILAUNCH_MAKE_JOBS="$MAKE_JOBS" OMNILAUNCH_LTO_JOBS="$LTO_JOBS" xmake --root -j"$XMAKE_JOBS" --linkjobs=1 || exit $?
elif [ "$VARIANT" = sysmodule ]; then
    OMNILAUNCH_MAKE_JOBS="$JOBS" OMNILAUNCH_LTO_JOBS="$JOBS" xmake --root -j"$JOBS" atmosphere-stratosphere || exit $?
    OMNILAUNCH_SKIP_STRATOSPHERE=1 OMNILAUNCH_LTO_JOBS="$JOBS" xmake --root -j"$JOBS" --linkjobs=1 || exit $?
else
    LTO_JOBS="$JOBS"
    if [ "$LTO_JOBS" -gt 10 ]; then LTO_JOBS=10; fi
    OMNILAUNCH_LTO_JOBS="$LTO_JOBS" xmake --root -j"$JOBS" --linkjobs=1 || exit $?
fi

DIST="dist/$VARIANT/$MODE"
rm -rf "$DIST"
xmake install -o "$DIST" --root || exit $?

if [ "$VARIANT" = sysmodule ]; then
    [ -d "$DIST/atmosphere" ] || { echo "faltou $DIST/atmosphere"; exit 1; }
    [ -d "$DIST/switch" ] || { echo "faltou $DIST/switch"; exit 1; }
    if [ -f "$DIST/bin/OmniLaunch-Loader.nro" ]; then
        cp -f "$DIST/bin/OmniLaunch-Loader.nro" "$DIST/switch/OmniLaunch/bin/loader.nro"
    elif [ -f "$BUILD_ROOT/cross/aarch64/$XMAKE_MODE/OmniLaunch-Loader.nro" ]; then
        cp -f "$BUILD_ROOT/cross/aarch64/$XMAKE_MODE/OmniLaunch-Loader.nro" "$DIST/switch/OmniLaunch/bin/loader.nro"
    fi
    # BrowseNX is not shipped: the Cards Browser tile downloads it from the
    # author's release on first use. Never leave a stale copy in the package.
    rm -rf "$DIST/switch/OmniLaunch/apps"
    # Proprietary Wii U audio recordings are legally excluded from all release distributions
    rm -rf "$DIST/switch/OmniLaunch/sounds/wiiu"
    if [ "$MODE" = dev-fast ]; then
        printf '{"product":"OmniLaunch","version":"1.4.0","profile":"dev-fast","distributable":false}\n' > "$DIST/switch/OmniLaunch/build-profile.json"
    fi
    mkdir -p artifacts
    ZIP="$PWD/artifacts/OmniLaunch-${ZIP_TAG}.zip"
    rm -f "$ZIP" "$PWD/artifacts/OmniLaunch-sysmodule-$MODE.zip"
    ( cd "$DIST" && zip -qr "$ZIP" atmosphere switch ) || exit $?
    cp -f "$ZIP" "$PWD/artifacts/OmniLaunch-sysmodule-$MODE.zip"
    echo "pronto: artifacts/OmniLaunch-${ZIP_TAG}.zip ($(du -h "$ZIP" | cut -f1))"
    echo "copie atmosphere/ e switch/ do zip para a raiz do cartao SD"
else
    mkdir -p artifacts
    if [ "$MODE" = dev-fast ]; then
        cp -f "$BUILD_ROOT/cross/aarch64/$XMAKE_MODE/SwitchU.nro" "$PWD/artifacts/OmniLaunch-homebrew-dev-fast.nro"
        echo "pronto: artifacts/OmniLaunch-homebrew-dev-fast.nro"
    else
        echo "pronto: $BUILD_ROOT/cross/aarch64/$XMAKE_MODE/SwitchU.nro"
    fi
    # Evidence for the romfs rule. A homebrew .nro embeds romfs at link time and
    # the runner only returns artifacts/*.json, binaries and maps, so the staged
    # tree the hook left (the exact bytes the link embedded) and every .nro it
    # produced are recorded here: that is what shows the Wii U recordings are
    # absent and the compiled shaders were kept.
    ROMFS_STAGE="$PWD/build/homebrew-romfs"
    ROMFS_EVIDENCE="artifacts/OmniLaunch-homebrew-romfs.json"
    {
        echo "{"
        echo "  \"variant\": \"homebrew\","
        echo "  \"mode\": \"$MODE\","
        echo "  \"romfs_stage\": \"$ROMFS_STAGE\","
        if [ -d "$ROMFS_STAGE" ]; then
            echo "  \"entries\": ["
            FIRST=1
            while IFS= read -r LINE; do
                [ -n "$LINE" ] || continue
                SIZE="${LINE##* }"
                NAME="${LINE% *}"
                if [ "$FIRST" = "1" ]; then FIRST=0; else echo ","; fi
                printf '    {"path": "%s", "bytes": %s}' "$NAME" "$SIZE"
            done <<EOF
$(cd "$ROMFS_STAGE" && find . -type f -printf '%P %s\n' | LC_ALL=C sort)
EOF
            echo ""
            echo "  ],"
        else
            echo "  \"entries\": null,"
        fi
        echo "  \"nro\": ["
        FIRST=1
        for NRO in $(find "$PWD/build" "$PWD/dist" -type f -name '*.nro' 2>/dev/null | LC_ALL=C sort); do
            if [ "$FIRST" = "1" ]; then FIRST=0; else echo ","; fi
            printf '    {"path": "%s", "bytes": %s, "sha256": "%s"}' \
                "${NRO#$PWD/}" "$(stat -c %s "$NRO")" "$(sha256sum "$NRO" | cut -d' ' -f1)"
        done
        echo ""
        echo "  ]"
        echo "}"
    } > "$ROMFS_EVIDENCE" || exit $?
    echo "romfs evidence: $ROMFS_EVIDENCE"
fi

MANIFEST_PATH="artifacts/OmniLaunch-${VARIANT}-${MODE}.manifest.json"
python3 /src/tools/build_manifest.py "$MANIFEST_PATH" "$MODE" "$VARIANT" "$BUILD_ROOT" "$XMAKE_MODE" "$CREDENTIAL_FREE_VAL" "${LTO_JOBS:-auto}" "${CCACHE_SLOPPINESS}" "${OMNILAUNCH_CCACHE_GENERATION:-}" "$ZIP_TAG" "$DISABLE_PKG_CACHE" || exit $?

echo "simbolos para ns_debug.sh: $BUILD_ROOT/cross/aarch64/$XMAKE_MODE/{SwitchU,switchu-daemon}"