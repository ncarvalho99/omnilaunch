#pragma once
// Package and release rules shared by the Menu and Cards updater surfaces. The Manager already refuses a non-distributable package
// (release/ReleaseUpdater.cpp); this is the same rule for the shared
// update::UpdateClient / update::stageRelease path, without changing the
// Manager or the build scripts.

#include <cstdint>
#include <string>

#include <nlohmann/json.hpp>

namespace update::rules {

// Case-insensitive "dev-fast" marker. A tag, release name, asset name or
// embedded profile carrying it describes a diagnostic package that must never
// be offered by an updater.
bool containsDevFastMarker(const std::string& text);

// The Manager's truth table (ReleaseArchivePolicy.hpp isNonDistributableProfileManifest):
// - path must be switch/OmniLaunch/build-profile.json or build-profile.json
//   (backslashes normalized, leading "./" removed); any other path is not a
//   profile entry and returns false;
// - not an object, a false `distributable`, a dev-fast `profile`, an unparsable
//   document or a non-boolean `distributable` all mean refuse;
// - an absent `distributable` means true, as in the Manager.
bool isNonDistributableProfileManifest(const std::string& path, const std::string& bytes);

// Reads the one profile location a Menu/Cards package may carry,
// switch/OmniLaunch/build-profile.json, from a staged archive without extracting
// it and applies the rule above. Returns true when the package must be refused
// and fills `reason` with a user-facing sentence. A profile entry that is present
// but cannot be read also refuses: an unverifiable package is not distributable.
//
// The Manager also accepts a root build-profile.json. The Menu stager policy
// (atmosphere/ and switch/ roots) refuses every root-level entry before this
// check, and no producer writes a root profile, so root profiles are refused
// by that policy rather than by this function.
bool stagedPackageRefused(const std::string& archivePath, std::string& reason);

// Release-level refusal, before any asset is considered. The Manager rejects the
// release when either the tag or the name carries the marker.
bool releaseRefused(const std::string& version, const std::string& title);

struct SelectedAsset {
    bool found = false;
    std::string url;
    std::uint64_t sizeBytes = 0;
    std::string sha256;   // lower-case hex
};

// First HTTPS .zip asset with a valid SHA-256 digest, skipping dev-fast asset
// names (the Manager does the same). Returns false with `error` set when an
// eligible asset is malformed; returns true with `found` false when the release
// carries no eligible asset.
bool selectReleaseAsset(const nlohmann::json& assets, SelectedAsset& out, std::string& error);

} // namespace update::rules
