#!/usr/bin/env python3
"""Deterministic content manifest of a trusted Xmake dependency store.

Used by tools/prepare-offline-deps.sh (writes store-manifest.json) and by build jobs that
recompute the manifest from the mounted store and compare it with the expected content hash.
"""
import hashlib
import json
import os
import stat
import sys

MANIFEST_NAME = "store-manifest.json"


def _sha256_file(path):
    h = hashlib.sha256()
    with open(path, "rb") as fh:
        for chunk in iter(lambda: fh.read(1 << 20), b""):
            h.update(chunk)
    return h.hexdigest()


def _walk_error(err):
    raise err


def compute_store_manifest(root):
    if not os.path.isdir(root) or os.path.islink(root):
        raise ValueError("dependency store root is missing or not a real directory: %s" % root)
    items = []
    for dirpath, dirnames, filenames in os.walk(root, onerror=_walk_error):
        keep = []
        for d in sorted(dirnames):
            p = os.path.join(dirpath, d)
            if os.path.islink(p):
                items.append({"path": os.path.relpath(p, root).replace(os.sep, "/"), "type": "symlink",
                              "target": os.readlink(p)})
            else:
                keep.append(d)
                items.append({"path": os.path.relpath(p, root).replace(os.sep, "/"), "type": "dir",
                              "mode": stat.S_IMODE(os.lstat(p).st_mode)})
        dirnames[:] = keep
        for f in sorted(filenames):
            p = os.path.join(dirpath, f)
            rel = os.path.relpath(p, root).replace(os.sep, "/")
            if rel == MANIFEST_NAME:
                continue
            st = os.lstat(p)
            if stat.S_ISLNK(st.st_mode):
                items.append({"path": rel, "type": "symlink", "target": os.readlink(p)})
            elif stat.S_ISREG(st.st_mode):
                items.append({"path": rel, "type": "file", "mode": stat.S_IMODE(st.st_mode), "size": st.st_size,
                              "sha256": _sha256_file(p)})
            else:
                raise ValueError("special file in dependency store: %s" % rel)
    items.sort(key=lambda i: i["path"])
    tree = hashlib.sha256(json.dumps(items, sort_keys=True, separators=(",", ":")).encode("utf-8")).hexdigest()
    return {"schema": "omnilaunch.xmake-store.v1", "file_count": len(items), "tree_sha256": tree, "files": items}


def main(argv):
    root = argv[1]
    doc = compute_store_manifest(root)
    if len(argv) > 2 and argv[2] == "--write":
        extra = json.loads(argv[3]) if len(argv) > 3 else {}
        doc.update(extra)
        with open(os.path.join(root, MANIFEST_NAME), "w", encoding="utf-8") as fh:
            json.dump(doc, fh, indent=1, sort_keys=True)
    print("store-manifest files=%d tree_sha256=%s" % (doc["file_count"], doc["tree_sha256"]))
    return 0


if __name__ == "__main__":
    sys.exit(main(sys.argv))
