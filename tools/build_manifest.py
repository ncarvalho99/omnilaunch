#!/usr/bin/env python3
"""Build manifest writer. Runs inside the build container; stdlib only.

Two properties hold:
  * git_head / git_tree were "" when the source was a snapshot (it has no .git by
    design). An empty string reads like a value. Now: null plus an explicit reason;
    a snapshot is never given a fabricated repository.
  * ccache_disabled:false was derived from CCACHE_DISABLE alone, so "no wrapper was
    even reachable" and "cache enabled" both printed false. The effective compiler
    cache state is now computed the way xmake.lua's resolve_ccache_wrapper does, and
    the dependency (package) cache is reported separately: disabling one says
    nothing about the other.
Usage: build_manifest.py MANIFEST MODE VARIANT BUILD_ROOT XMAKE_MODE CRED_FREE LTO SLOP CC_GEN ZIP_TAG PKG_CACHE_DISABLED
"""
import hashlib, json, os, re, subprocess, sys
from pathlib import Path

HEX40 = re.compile(r"^[0-9a-f]{40}$")


def file_meta(p):
    fp = Path(p)
    if not fp.is_file():
        return None
    data = fp.read_bytes()
    return {"sha256": hashlib.sha256(data).hexdigest(), "bytes": len(data)}


def _git(*args, cwd="."):
    p = subprocess.run(["git", *args], capture_output=True, text=True, cwd=cwd)
    return p.returncode, p.stdout.strip()


def source_provenance(root="."):
    """Return (head, tree, reason). head/tree are 40-hex strings or None."""
    if not (Path(root) / ".git").exists():
        return None, None, "unavailable: source is a snapshot without .git (no repository is fabricated)"
    rc1, head = _git("rev-parse", "HEAD", cwd=root)
    rc2, tree = _git("rev-parse", "HEAD^{tree}", cwd=root)
    if rc1 == 0 and rc2 == 0 and HEX40.match(head) and HEX40.match(tree):
        return head, tree, "git worktree"
    return None, None, "unavailable: .git present but unusable inside the build sandbox (rc=%d/%d)" % (rc1, rc2)


def find_cache_wrapper(env, tool="aarch64-none-elf-gcc"):
    """Mirror of resolve_ccache_wrapper() in xmake.lua."""
    if env.get("CCACHE_DISABLE") == "1":
        return None
    if not env.get("CCACHE_DIR"):
        return None
    devkitpro = env.get("DEVKITPRO") or "/opt/devkitpro"
    dka_bin = os.path.normpath(os.path.join(devkitpro, "devkitA64", "bin"))
    for d in (env.get("PATH") or "").split(":"):
        if d and os.path.normpath(d) != dka_bin:
            cand = os.path.join(d, tool)
            if os.path.isfile(cand):
                return cand
    return None


def compiler_cache_state(env):
    requested = env.get("CCACHE_DISABLE") == "1"
    dir_set = bool(env.get("CCACHE_DIR"))
    wrapper = find_cache_wrapper(env)
    if requested:
        effective = "disabled"          # explicitly turned off
    elif wrapper:
        effective = "enabled"           # a wrapper is reachable and would be used
    else:
        effective = "inactive"          # not requested off, but nothing would use it
    return {
        "effective": effective,
        "used": effective == "enabled",
        "disable_requested": requested,
        "ccache_dir_set": dir_set,
        "wrapper_resolved": wrapper is not None,
        "xmake_builtin_ccache": False,  # build-inside.sh passes --ccache=n
    }


def _probe_dir(path):
    """True/False when it can be determined; None when the sandbox forbids looking.
    Informational only, so it must never fail the build or be reported as a guess."""
    try:
        return Path(path).is_dir()
    except OSError:
        return None


def dependency_cache_state(pkg_disabled, env):
    xg = env.get("XMAKE_GLOBALDIR")
    xmake_dir = os.path.join(xg, ".xmake") if xg else "/root/.xmake"
    return {
        "package_cache_disabled": bool(pkg_disabled),
        "package_cache_env_disable": env.get("OMNILAUNCH_PKG_CACHE_DISABLE") == "1",
        "xmake_global_dir_present": _probe_dir(xmake_dir),
    }


def build_doc(mode, variant, build_root, xmake_mode, cred_free, lto_jobs, slop, cc_gen, zip_tag,
              pkg_disabled, env=None, root="."):
    env = os.environ if env is None else env
    head, tree, reason = source_provenance(root)
    cc = compiler_cache_state(env)
    if variant == "sysmodule":
        art_paths = [f"artifacts/OmniLaunch-{zip_tag}.zip", f"artifacts/OmniLaunch-sysmodule-{mode}.zip"]
    elif mode == "dev-fast":
        art_paths = ["artifacts/OmniLaunch-homebrew-dev-fast.nro"]
    else:
        art_paths = [f"{build_root}/cross/aarch64/{xmake_mode}/SwitchU.nro"]
    bin_paths = [
        f"{build_root}/cross/aarch64/{xmake_mode}/SwitchU",
        f"{build_root}/cross/aarch64/{xmake_mode}/SwitchU-Manager",
        f"{build_root}/cross/aarch64/{xmake_mode}/SwitchU-Manager.nro",
        f"{build_root}/cross/aarch64/{xmake_mode}/OmniLaunch-Loader",
        f"{build_root}/cross/aarch64/{xmake_mode}/OmniLaunch-Loader.nro",
        f"{build_root}/cross/aarch64/{xmake_mode}/omnilaunch-notifier",
        f"{build_root}/cross/aarch64/{xmake_mode}/omnilaunch-notifier.nsp",
        f"{build_root}/cross/aarch64/{xmake_mode}/switchu-daemon",
        f"dist/{variant}/{mode}/switch/OmniLaunch/bin/menu/main",
        f"dist/{variant}/{mode}/atmosphere/contents/0100000000001000/exefs.nsp",
    ]
    return {
        "schema": "omnilaunch.build-manifest.v2",
        "product": "OmniLaunch",
        "version": "1.4.0",
        "profile": mode,
        "variant": variant,
        "distributable": (mode == "release" and variant == "sysmodule" and not cred_free),
        "dev_fast": (mode == "dev-fast"),
        "credential_free": cred_free,
        "build_root": build_root,
        "xmake_mode": xmake_mode,
        "toolchain": "devkita64",
        "lto_jobs": lto_jobs,
        # Legacy key kept, now truthful: true only when the cache was explicitly disabled.
        "ccache_disabled": cc["effective"] == "disabled",
        "compiler_cache": cc,
        "dependency_cache": dependency_cache_state(pkg_disabled, env),
        "ccache_sloppiness": slop,
        "ccache_generation": cc_gen,
        "git_head": head,
        "git_tree": tree,
        "git_provenance": reason,
        "artifacts": {p: m for p in art_paths if (m := file_meta(p)) is not None},
        "binaries": {p: m for p in bin_paths if (m := file_meta(p)) is not None},
    }


def main(argv):
    (manifest_p, mode, variant, build_root, xmake_mode, cred_free_s, lto_jobs, slop,
     cc_gen, zip_tag, pkg_disabled_s) = argv[1:12]
    doc = build_doc(mode, variant, build_root, xmake_mode, cred_free_s == "true", lto_jobs,
                    slop, cc_gen, zip_tag, pkg_disabled_s in ("on", "true", "y", "1"))
    Path(manifest_p).write_text(json.dumps(doc, indent=2) + "\n", encoding="utf-8")
    print(f"manifest: {manifest_p}")
    return 0


if __name__ == "__main__":
    sys.exit(main(sys.argv))
