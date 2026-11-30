#!/usr/bin/env bash
# build-local.sh — Local Docker build helper for OmniLaunch on Linux/macOS
set -euo pipefail

MODE="release"
VARIANT="sysmodule"

for arg in "$@"; do
    case "$arg" in
        --mode=*) MODE="${arg#*=}" ;;
        --variant=*) VARIANT="${arg#*=}" ;;
        release|debug) MODE="$arg" ;;
        sysmodule|homebrew) VARIANT="$arg" ;;
        *) echo "Unknown argument: $arg"; exit 1 ;;
    esac
done

SCRIPT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
REPO_ROOT="$(cd "$SCRIPT_DIR/.." && pwd)"
BUILD_IMAGE="switchu-build:latest"

if ! docker image inspect "$BUILD_IMAGE" >/dev/null 2>&1; then
    echo "Docker image $BUILD_IMAGE not found. Image pulls/builds need explicit authorization." >&2
    exit 1
fi

if [ -z "${OMNILAUNCH_AUTH_SECRET:-}" ]; then
    if [ -f "$HOME/.omnilaunch/auth-secret" ]; then
        export OMNILAUNCH_AUTH_SECRET="$(tr -d '\r\n' < "$HOME/.omnilaunch/auth-secret")"
    elif [ -f "$HOME/.switchu/client-key" ]; then
        export OMNILAUNCH_AUTH_SECRET="$(tr -d '\r\n' < "$HOME/.switchu/client-key")"
    else
        echo "Error: OMNILAUNCH_AUTH_SECRET is missing! Set it in your environment or place it in ~/.switchu/client-key" >&2
        exit 1
    fi
fi

# Legacy static client key (ClientKey.hpp), independent of the request-signing secret.
if [ -z "${SWITCHU_CLIENT_KEY:-}" ]; then
    if [ -f "$HOME/.switchu/client-key" ]; then
        export SWITCHU_CLIENT_KEY="$(tr -d '\r\n' < "$HOME/.switchu/client-key")"
    else
        echo "Error: SWITCHU_CLIENT_KEY is missing! Set it or place it in ~/.switchu/client-key" >&2
        exit 1
    fi
fi

mkdir -p "$REPO_ROOT/.logs"
LOG_FILE="$REPO_ROOT/.logs/build-local.log"

echo "Building $MODE/$VARIANT in Docker container ($BUILD_IMAGE)..."
# safe_run.py adds the storage preflight and monitor, log limits, timeout, output
# breaker and cleanup. A non-zero exit is not a build.
export OMNILAUNCH_AUTH_KID="${OMNILAUNCH_AUTH_KID:-k1}"
python3 -B "$SCRIPT_DIR/safety/safe_run.py" run --class build --image "$BUILD_IMAGE" --network bridge \
    --mount "$REPO_ROOT:/src" --volume switchu-xmake:/root/.xmake \
    --env OMNILAUNCH_AUTH_SECRET --env SWITCHU_CLIENT_KEY --env OMNILAUNCH_AUTH_KID \
    --log-file "$LOG_FILE" --echo -- \
    bash /src/tools/build-inside.sh "$MODE" "$VARIANT" off off off off off

echo "Build complete. Artifacts placed under $REPO_ROOT/artifacts/"
