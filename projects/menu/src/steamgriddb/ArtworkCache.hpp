#pragma once

#include <cstdint>
#include <functional>
#include <string>
#include <vector>

namespace steamgriddb::artwork {

struct DecodedImage {
    std::vector<std::uint8_t> rgba;
    int width = 0;
    int height = 0;
};

// The sidecar publication step. `publish` re-validates that the source still has
// the identity the pixels were read from and only then renames the staged file
// into place; it returns false and removes the staged file when the source
// changed. The caller-supplied section runs while the same per-title
// synchronization used for artwork replacement is held, so a replacement cannot
// interleave between the identity check and the rename, and returns false to
// drop the staged sidecar (cancelled job or superseded generation).
using PublishAction = std::function<bool()>;
using CommitSection = std::function<bool(const PublishAction& publish)>;

DecodedImage decode(const std::string& source, int outputWidth, int outputHeight,
                    bool fill, const CommitSection& commitSection = {});
bool prepare(const std::string& source, int outputWidth, int outputHeight, bool fill);
void remove(const std::string& source, int outputWidth, int outputHeight);
void clearRefused(const std::string& source = "");

} // namespace steamgriddb::artwork
