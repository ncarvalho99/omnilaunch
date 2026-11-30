#pragma once

// Portable dossier helpers, independent of GPU and Horizon. The screen calls
// focus traversal (step/normalize), TouchGesture, alphaBounds, fitTopLeft,
// curatedTags, isBackdropAspect, composeSynopsis, displayTitle, hintFor and
// statsCardHeight; the painter calls chipsThatFit, coverSource and fitInside.
// The tests exercise these same functions, not copies of them.

#include <algorithm>
#include <cmath>
#include <cctype>
#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

namespace dossier {

// ---------------------------------------------------------------- focus ----

// Top-to-bottom visual order of the page: toolbar, synopsis line, screenshots.
enum class Zone { Actions = 0, Summary = 1, Screenshots = 2 };

struct Availability {
    bool summary = false;      // something to read, or a failed lookup to retry
    bool screenshots = false;  // at least one screenshot is drawn
};

inline bool available(Zone zone, const Availability& a) {
    switch (zone) {
    case Zone::Actions: return true;
    case Zone::Summary: return a.summary;
    case Zone::Screenshots: return a.screenshots;
    }
    return false;
}

// One D-pad step in the visual order, skipping zones that are not drawn.
// dir > 0 moves down the page, dir < 0 up. Staying put is a valid answer.
inline Zone step(Zone current, const Availability& a, int dir) {
    int index = static_cast<int>(current);
    const int delta = dir > 0 ? 1 : -1;
    for (int next = index + delta; next >= 0 && next <= 2; next += delta) {
        if (available(static_cast<Zone>(next), a)) return static_cast<Zone>(next);
    }
    return available(current, a) ? current : Zone::Actions;
}

// When content disappears under the cursor (new snapshot, failed lookup) the
// focus must land on something that is drawn, never on an invisible zone.
inline Zone normalize(Zone current, const Availability& a) {
    return available(current, a) ? current : Zone::Actions;
}

// ---------------------------------------------------------------- touch ----

struct Target {
    int kind = 0;    // 0 = nothing
    int index = -1;
    bool operator==(const Target& o) const { return kind == o.kind && index == o.index; }
    bool operator!=(const Target& o) const { return !(*this == o); }
    bool valid() const { return kind != 0; }
};

// A tap activates a control only when the finger went down on it, never moved
// past the tap threshold, came up on the same control, and the screen did not
// change underneath the gesture.
class TouchGesture {
public:
    static constexpr float kTapThreshold = 20.f;

    void down(Target target, float x, float y, std::uint64_t revision) {
        m_target = target;
        m_startX = x;
        m_startY = y;
        m_revision = revision;
        m_dragged = false;
        m_armed = true;
    }
    void move(float x, float y) {
        if (!m_armed) return;
        if (std::fabs(x - m_startX) >= kTapThreshold || std::fabs(y - m_startY) >= kTapThreshold)
            m_dragged = true;
    }
    // Returns the target to activate, or an invalid target when this release
    // is not a tap on a still-valid control. Always disarms.
    Target up(Target released, float x, float y, std::uint64_t revision, bool ignoreRelease) {
        move(x, y);
        const bool armed = m_armed;
        const Target pressed = m_target;
        const bool dragged = m_dragged;
        const std::uint64_t downRevision = m_revision;
        cancel();
        if (!armed || ignoreRelease || dragged) return {};
        if (!pressed.valid() || pressed != released || downRevision != revision) return {};
        return pressed;
    }
    void cancel() {
        m_armed = false;
        m_dragged = false;
        m_target = {};
    }
    bool armed() const { return m_armed; }

private:
    Target m_target;
    float m_startX = 0.f, m_startY = 0.f;
    std::uint64_t m_revision = 0;
    bool m_dragged = false;
    bool m_armed = false;
};

// ---------------------------------------------------------------- chips ----

// How many chips fit on one row. A chip is placed only when its whole width
// (not just its starting x) stays inside the boundary, so the rest overflow
// into the details view instead of being drawn past the edge.
inline int chipsThatFit(const std::vector<float>& widths, float gap, float available,
                        int maxCount) {
    float used = 0.f;
    int count = 0;
    for (float width : widths) {
        if (count >= maxCount) break;
        const float next = used + (count > 0 ? gap : 0.f) + width;
        if (next > available) break;
        used = next;
        ++count;
    }
    return count;
}

// Genres first, then themes, case-insensitive duplicates removed, empty ones
// dropped. The caller decides how many to show; the rest stay in the details.
inline std::vector<std::string> curatedTags(const std::vector<std::string>& genres,
                                            const std::vector<std::string>& themes) {
    auto fold = [](std::string s) {
        std::transform(s.begin(), s.end(), s.begin(),
                       [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
        return s;
    };
    std::vector<std::string> out;
    std::vector<std::string> seen;
    auto add = [&](const std::string& value) {
        if (value.empty()) return;
        const std::string key = fold(value);
        if (std::find(seen.begin(), seen.end(), key) != seen.end()) return;
        seen.push_back(key);
        out.push_back(value);
    };
    for (const auto& v : genres) add(v);
    for (const auto& v : themes) add(v);
    return out;
}

// ---------------------------------------------------------------- images ---

struct Box {
    float x = 0.f, y = 0.f, w = 0.f, h = 0.f;
};

// Source rectangle that fills dest without distortion, anchored (0..1).
inline Box coverSource(float texW, float texH, float dstW, float dstH,
                       float anchorX = 0.5f, float anchorY = 0.5f) {
    if (texW <= 0.f || texH <= 0.f || dstW <= 0.f || dstH <= 0.f) return {0.f, 0.f, texW, texH};
    const float texAspect = texW / texH;
    const float dstAspect = dstW / dstH;
    if (texAspect > dstAspect) {
        const float w = texH * dstAspect;
        return {(texW - w) * anchorX, 0.f, w, texH};
    }
    const float h = texW / dstAspect;
    return {0.f, (texH - h) * anchorY, texW, h};
}

// Largest rectangle of the given source size that fits in the box, centred.
inline Box fitInside(float srcW, float srcH, const Box& box) {
    if (srcW <= 0.f || srcH <= 0.f) return {box.x, box.y, 0.f, 0.f};
    const float scale = std::min(box.w / srcW, box.h / srcH);
    const float w = srcW * scale, h = srcH * scale;
    return {box.x + (box.w - w) * 0.5f, box.y + (box.h - h) * 0.5f, w, h};
}

// Same, anchored to the box's top-left instead of centred.
inline Box fitTopLeft(float srcW, float srcH, const Box& box) {
    Box fitted = fitInside(srcW, srcH, box);
    fitted.x = box.x;
    fitted.y = box.y;
    return fitted;
}

// Wide enough to be a backdrop. A portrait or square cover is not: stretched
// to 1280x720 it is both cropped to a band and blown up past its resolution.
inline bool isBackdropAspect(int width, int height) {
    return width > 0 && height > 0 && static_cast<float>(width) / static_cast<float>(height) >= 1.45f;
}

// Visible (non-transparent) pixels of a logo. Computed once, on the worker
// that decodes it, never per frame.
struct AlphaBounds {
    int x = 0, y = 0, w = 0, h = 0;
    bool valid = false;
};

inline AlphaBounds alphaBounds(const std::uint8_t* rgba, int width, int height,
                               std::uint8_t threshold = 16) {
    AlphaBounds out;
    if (!rgba || width <= 0 || height <= 0) return out;
    int minX = width, minY = height, maxX = -1, maxY = -1;
    for (int y = 0; y < height; ++y) {
        const std::uint8_t* row = rgba + static_cast<std::size_t>(y) * width * 4;
        for (int x = 0; x < width; ++x) {
            if (row[x * 4 + 3] <= threshold) continue;
            minX = std::min(minX, x);
            maxX = std::max(maxX, x);
            minY = std::min(minY, y);
            maxY = std::max(maxY, y);
        }
    }
    if (maxX < minX || maxY < minY) return out;
    out.x = minX;
    out.y = minY;
    out.w = maxX - minX + 1;
    out.h = maxY - minY + 1;
    out.valid = true;
    return out;
}

// ---------------------------------------------------------------- text -----

// The heading must never be empty because the dossier was opened from a list
// that passes no title: fall back to the catalogue's name.
inline std::string displayTitle(const std::string& local, const std::string& online) {
    return local.empty() ? online : local;
}

struct SynopsisParts {
    std::string lead;    // what the collapsed page shows
    std::string story;   // separate storyline, when it is not the same text
    bool hasMoreText = false;
};

// Summary leads, the storyline follows; neither is dropped.
inline SynopsisParts composeSynopsis(const std::string& summary, const std::string& storyline) {
    SynopsisParts parts;
    if (!summary.empty()) {
        parts.lead = summary;
        if (!storyline.empty() && storyline != summary) parts.story = storyline;
    } else {
        parts.lead = storyline;
    }
    parts.hasMoreText = !parts.story.empty();
    return parts;
}

// ---------------------------------------------------------------- stats ----

// Geometry of the statistics card. The painter draws from these same numbers.
constexpr float kStatsTop = 18.f;       // above the first row
constexpr float kStatsTimeBlockH = 71.f; // "Time to beat" title + one row of cells
constexpr float kStatsLocalRowH = 46.f;  // one row of two local facts
constexpr float kStatsBottom = 10.f;

// Height of the statistics card from the rows that exist. 0 means the card is
// omitted: an empty slab is worse than no card (the fixed-height defect fixed
// in 1401ed28 must not return).
inline float statsCardHeight(int timeCells, int localFacts) {
    if (timeCells <= 0 && localFacts <= 0) return 0.f;
    const int localRows = (localFacts + 1) / 2;
    return kStatsTop + (timeCells > 0 ? kStatsTimeBlockH : 0.f) +
           kStatsLocalRowH * static_cast<float>(localRows) + kStatsBottom;
}

// ---------------------------------------------------------------- hints ----

enum class HintKind {
    ActionFocused,     // A runs the selected action
    SummaryReadMore,   // A opens the longer text
    SummaryRetry,      // A retries a failed lookup
    SummaryCollapse,   // reading view open: A or B closes it
    ScreenshotFocused, // A expands the image
    ImageExpanded      // B closes the viewer
};

inline HintKind hintFor(Zone zone, bool imageExpanded, bool synopsisExpanded, bool failed) {
    if (imageExpanded) return HintKind::ImageExpanded;
    if (failed && zone == Zone::Summary) return HintKind::SummaryRetry;
    if (synopsisExpanded) return HintKind::SummaryCollapse;
    switch (zone) {
    case Zone::Actions: return HintKind::ActionFocused;
    case Zone::Summary: return failed ? HintKind::SummaryRetry : HintKind::SummaryReadMore;
    case Zone::Screenshots: return HintKind::ScreenshotFocused;
    }
    return HintKind::ActionFocused;
}

} // namespace dossier
