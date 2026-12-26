#pragma once

// Shared Manager ZIP extraction flow. The caller supplies a small archive
// adapter; production wraps minizip, while host tests use an in-memory one so
// the actual entry/profile/destination order is exercised.

#include "ReleaseArchivePolicy.hpp"

#include <array>
#include <atomic>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <stdexcept>
#include <string>
#include <system_error>
#include <vector>

namespace switchu::manager::archive_extract {

enum class ArchiveStep { Entry, End, Error };

template <typename Archive>
std::vector<std::string> extractReleaseArchive(Archive& archive,
                                               const std::filesystem::path& stagingRoot,
                                               std::uint64_t maxExtractedBytes,
                                               std::atomic<float>& progress,
                                               float progressBase, float progressSpan) {
    using namespace archive_policy;
    std::error_code ec;
    std::filesystem::remove_all(stagingRoot, ec);
    std::filesystem::create_directories(stagingRoot, ec);
    if (ec) throw std::runtime_error("Unable to create update staging directory");

    const bool hasEntryCount = archive.hasEntryCount();
    const std::uint64_t entryCount = archive.entryCount();
    std::vector<std::string> files;
    std::uint64_t extractedBytes = 0;
    bool hasDaemon = false;
    bool hasMenuMain = false;
    bool hasMenuNpdm = false;
    std::uint64_t processedEntries = 0;
    ArchiveStep step = archive.firstEntry();
    while (step == ArchiveStep::Entry) {
        std::string raw;
        std::uint64_t uncompressedSize = 0;
        if (!archive.currentEntry(raw, uncompressedSize))
            throw std::runtime_error("Unable to inspect ZIP entry");
        if (containsDevFastMarker(raw))
            throw std::runtime_error("Refusing non-distributable dev-fast archive entry");
        const bool directory = !raw.empty() && (raw.back() == '/' || raw.back() == '\\');
        // Recognized profile manifests are inspected BEFORE the installable
        // destination filter, so a root build-profile.json cannot bypass the
        // non-distributable check. It remains non-installable (relative empty).
        const bool profileManifest = !directory && isProfileManifestPath(raw);
        const std::string relative = safeRelativePath(raw);
        const bool extract = !relative.empty() && !directory;
        if (extract || profileManifest) {
            if (extract) {
                extractedBytes += uncompressedSize;
                if (extractedBytes > maxExtractedBytes)
                    throw std::runtime_error("Update archive expands beyond the safety limit");
            }
            if (!archive.openCurrentEntry())
                throw std::runtime_error("Unable to extract ZIP entry");
            std::filesystem::path destination;
            std::ofstream output;
            if (extract) {
                destination = stagingRoot / relative;
                std::filesystem::create_directories(destination.parent_path(), ec);
                if (ec) {
                    archive.closeCurrentEntry();
                    throw std::runtime_error("Unable to extract ZIP entry");
                }
                output.open(destination, std::ios::binary | std::ios::trunc);
                if (!output) {
                    archive.closeCurrentEntry();
                    throw std::runtime_error("Unable to extract ZIP entry");
                }
            }
            constexpr std::size_t kMaxProfileBytes = 1024 * 1024;
            std::string profileData;
            bool profileTooLarge = false;
            std::array<char, 64 * 1024> buffer{};
            int read = 0;
            while ((read = archive.readCurrentEntry(buffer.data(), static_cast<int>(buffer.size()))) > 0) {
                if (extract)
                    output.write(buffer.data(), read);
                if (profileManifest) {
                    if (profileData.size() + static_cast<std::size_t>(read) > kMaxProfileBytes) {
                        profileTooLarge = true;
                        break;
                    }
                    profileData.append(buffer.data(), static_cast<std::size_t>(read));
                }
            }
            const int closeRc = archive.closeCurrentEntry();
            if (profileManifest && profileTooLarge)
                throw std::runtime_error("Refusing non-distributable dev-fast build archive");
            if (read < 0 || closeRc != 0 || (extract && !output))
                throw std::runtime_error("ZIP entry extraction failed");
            if (profileManifest && isNonDistributableProfileManifest(raw, profileData))
                throw std::runtime_error("Refusing non-distributable dev-fast build archive");
            if (extract) {
                files.push_back(relative);
                hasDaemon |= relative == "atmosphere/contents/0100000000001000/exefs.nsp";
                hasMenuMain |= (relative == "switch/OmniLaunch/bin/menu/main" || relative == "switch/SwitchU/bin/menu/main");
                hasMenuNpdm |= (relative == "switch/OmniLaunch/bin/menu/main.npdm" || relative == "switch/SwitchU/bin/menu/main.npdm");
            }
        }
        step = archive.nextEntry();
        ++processedEntries;
        if (hasEntryCount) {
            const float fraction = std::clamp(
                static_cast<float>(processedEntries) / static_cast<float>(entryCount),
                0.f, 1.f);
            progress.store(progressBase + progressSpan * fraction);
        }
    }
    if (step == ArchiveStep::Error)
        throw std::runtime_error("ZIP directory is corrupted");
    if (!hasDaemon || !hasMenuMain || !hasMenuNpdm)
        throw std::runtime_error("Release archive does not contain a complete OmniLaunch installation");
    progress.store(progressBase + progressSpan);
    return files;
}

} // namespace switchu::manager::archive_extract
