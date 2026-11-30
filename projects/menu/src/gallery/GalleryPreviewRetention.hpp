#pragma once
#include <algorithm>
#include <string>
#include <vector>

namespace gallery {
// Retain visible thumbnails and the selected original (also used by apply).
inline bool retainPreview(const std::string& url, const std::vector<std::string>& visible,
                          const std::string& selectedOriginal, bool loading = false) {
    return loading || (!url.empty() && (url == selectedOriginal ||
        std::find(visible.begin(), visible.end(), url) != visible.end()));
}
}
