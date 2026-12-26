#!/usr/bin/env bash
# Credential-free dependency preparation for offline builds.
#
# Runs inside the build container with a credential-free configuration, with the
# repository at /src and the shared dev volume mounted writable ONLY as a hand-off location at
# /root/.xmake. Dependencies are resolved into a CLEAN private global directory, never from the
# contents of the shared (untrusted, writable) dev cache, so nothing a previous dev job left behind
# can enter the result. The finished store is staged at /root/.xmake/_prepared, together with
# store-manifest.json (content hash of every file, pinned project repository revisions).
#
# The manifest is then verified against an independent recomputation and the store is moved to the trusted read-only location.
# Secret-bearing jobs mount only that promoted copy, read-only, with the network disabled.
set -euo pipefail
cd /src

export CCACHE_DISABLE=1
PREP=/tmp/prep-global
rm -rf "$PREP" && mkdir -p "$PREP"
export XMAKE_GLOBALDIR="$PREP"                       # xmake appends ".xmake"
export OMNILAUNCH_PKG_CACHE_DIR="$PREP/.xmake/omnilaunch-pkg-cache"
unset OMNILAUNCH_PKG_CACHE_DISABLE

mkdir -p build/generated
xmake f --yes -p cross -m release -a aarch64 --toolchain=devkita64 -o build/prep --homebrew=n \
    --dev_fast=n --disable_pkg_cache=n --allow_no_client_key=y --ccache=n --root

# The libsdl recipe stores its verified (sha256-checked) SDL2 audout package during configuration.
[ -d "$PREP/.xmake/omnilaunch-pkg-cache" ] || { echo "prepare: SDL2 package cache was not created"; exit 1; }

# Freeze the project package repository at its exact pinned revision.
mkdir -p "$PREP/.xmake/project-repos"
for repo in "/src/.xmake/$(uname -s | tr 'A-Z' 'a-z')/$(uname -m)/repositories"/*; do
    [ -d "$repo/.git" ] || continue
    cp -a "$repo" "$PREP/.xmake/project-repos/$(basename "$repo")"
done

REPOS_JSON="$(python3 - <<'PY'
import json, os, subprocess
pr = "/tmp/prep-global/.xmake/project-repos"
repos = {}
for name in sorted(os.listdir(pr)) if os.path.isdir(pr) else []:
    g = os.path.join(pr, name)
    head = subprocess.run(["git", "-C", g, "rev-parse", "HEAD"], capture_output=True, text=True).stdout.strip()
    url = subprocess.run(["git", "-C", g, "remote", "get-url", "origin"], capture_output=True, text=True).stdout.strip()
    repos[name] = {"head": head, "origin": url}
print(json.dumps({"project_repositories": repos}))
PY
)"
python3 /src/tools/xmake_store_manifest.py "$PREP/.xmake" --write "$REPOS_JSON"

rm -rf /root/.xmake/_prepared
cp -a "$PREP/.xmake" /root/.xmake/_prepared
echo "prepared store staged at /root/.xmake/_prepared"
